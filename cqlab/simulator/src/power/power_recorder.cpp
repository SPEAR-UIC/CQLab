#include "power_recorder.h"

#include <algorithm>
#include <iomanip>

namespace {
const double kJoulesPerKwh = 3.6e6;
}

PowerRecorder::PowerRecorder(std::shared_ptr<const SystemModel> system, PowerConfig config)
    : system_(std::move(system)), config_(config), facility_(config, system_->max_watts_total) {}

void PowerRecorder::open(const std::string& power_csv, const std::string& job_energy_csv,
                         const std::string& facility_csv) {
    facility_.open(facility_csv);
    if (!power_csv.empty()) {
        power_file_.open(power_csv, std::ios::trunc);
        power_file_ << "time,power_w,facility_power_w,busy_nodes,idle_nodes,off_nodes\n";
    }
    if (!job_energy_csv.empty()) {
        job_file_.open(job_energy_csv, std::ios::trunc);
        job_file_ << "job_id,held_from,held_until,nodes,power_w,energy_kwh\n";
    }
}

void PowerRecorder::set_telemetry(std::shared_ptr<const TelemetryConfig> config,
                                  SimTime sim_time_of_trace_zero, const std::string& telemetry_csv) {
    if (!config || config->series.empty()) return;
    telemetry_ = std::make_unique<TelemetryMeter>(std::move(config), sim_time_of_trace_zero);
    telemetry_csv_ = telemetry_csv;
    // The facility meter cuts time wherever a signal changes; within one of
    // its pieces the whole machine state is constant.
    facility_.on_piece([this](SimTime from, SimTime to, double it_watts, const FacilityPower& p) {
        TelemetrySample s;
        s.it_w       = it_watts;
        s.busy_w     = it_watts - sample_.idle - sample_.off;
        s.facility_w = p.total(it_watts);
        s.cooling_w  = p.cooling;
        s.loss_w     = p.loss;
        s.busy_nodes = sample_.busy_nodes;
        s.idle_nodes = sample_.idle_nodes;
        s.off_nodes  = sample_.off_nodes;
        telemetry_->add(from, to, s);
    });
}

// Integrate the current sample up to `time`.
void PowerRecorder::advance_to(SimTime time) {
    if (!started_) {
        started_ = true;
        first_time_ = last_time_ = time;
        // Measurements that begin before the run's first event: the machine sat idle.
        if (telemetry_) facility_.scan(telemetry_->first_time(), time, sample_.watts);
        return;
    }
    if (time <= last_time_) return;
    write_row();
    const double dt = time - last_time_;
    watt_seconds_      += sample_.watts * dt;
    idle_watt_seconds_ += sample_.idle * dt;
    off_watt_seconds_  += sample_.off * dt;
    off_node_seconds_  += sample_.off_nodes * dt;
    facility_.add(last_time_, time, sample_.watts);
    last_time_ = time;
}

// One row per instant: the state the machine settled in at last_time_.
void PowerRecorder::write_row() {
    if (!row_dirty_) return;
    row_dirty_ = false;
    peak_watts_ = std::max(peak_watts_, sample_.watts);
    if (!power_file_.is_open()) return;
    power_file_ << std::setprecision(17) << last_time_ << ","
                << std::setprecision(10) << sample_.watts << ","
                << sample_.watts * config_.pue << ","
                << sample_.busy_nodes << "," << sample_.idle_nodes << ","
                << sample_.off_nodes << "\n";
}

void PowerRecorder::on_power(SimTime time, const PowerState& state) {
    if (!started_) {
        // Until its first change the machine sat fully on and idle.
        sample_.watts = sample_.idle = system_->idle_watts_total;
        sample_.idle_nodes = system_->node_count();
    }
    advance_to(time);
    sample_.watts      = state.watts();
    sample_.idle       = state.idle_watts();
    sample_.off        = state.off_watts();
    sample_.busy_nodes = state.busy_nodes();
    sample_.idle_nodes = state.idle_nodes();
    sample_.off_nodes  = state.off_nodes();
    boots_             = state.boots();
    row_dirty_ = true;
}

double PowerRecorder::job_watts(const Allocation& allocation, double intensity) const {
    double watts = 0.0;
    for (const NodeShare& share : allocation) {
        const SystemModel::Node& n = system_->nodes[static_cast<std::size_t>(share.node)];
        if (n.total.procs <= 0) continue;
        const double full = intensity == 1.0
                                ? n.max_watts
                                : n.idle_watts + intensity * (n.max_watts - n.idle_watts);
        watts += full * share.res.procs / n.total.procs;
    }
    return watts;
}

void PowerRecorder::on_change(int job_id, SimTime time, const Allocation& allocation, bool started,
                              double intensity) {
    if (started) {
        held_[job_id] = Held{time, job_watts(allocation, intensity), static_cast<int>(allocation.size())};
        return;
    }
    auto it = held_.find(job_id);
    if (it == held_.end()) return;
    const Held h = it->second;
    held_.erase(it);

    const double joules = h.watts * (time - h.since);
    job_watt_seconds_ += joules;
    ++jobs_;
    if (job_file_.is_open()) {
        job_file_ << job_id << "," << std::setprecision(17) << h.since << "," << time << ","
                  << h.nodes << "," << std::setprecision(10) << h.watts << ","
                  << joules / kJoulesPerKwh << "\n";
    }
}

void PowerRecorder::finish(SimTime end_time) {
    advance_to(end_time);
    write_row();
    facility_.finish();
    if (telemetry_) {
        // ... and those that run on after its last: the machine stays as it ended,
        // so every driver is compared over the whole measured span.
        facility_.scan(last_time_, telemetry_->last_time(), sample_.watts);
        telemetry_->write(telemetry_csv_);
    }
    if (power_file_.is_open()) power_file_.flush();
    if (job_file_.is_open())   job_file_.flush();
}

PowerSummary PowerRecorder::summary() const {
    PowerSummary s;
    s.span_seconds        = started_ ? last_time_ - first_time_ : 0.0;
    s.energy_kwh          = watt_seconds_ / kJoulesPerKwh;
    s.facility_energy_kwh = s.energy_kwh * config_.pue;
    s.cost                = s.facility_energy_kwh * config_.price_per_kwh;
    s.avg_power_kw        = s.span_seconds > 0 ? watt_seconds_ / s.span_seconds / 1000.0 : 0.0;
    s.peak_power_kw       = peak_watts_ / 1000.0;
    s.idle_energy_kwh     = idle_watt_seconds_ / kJoulesPerKwh;
    s.off_energy_kwh      = off_watt_seconds_ / kJoulesPerKwh;
    s.busy_energy_kwh     = s.energy_kwh - s.idle_energy_kwh - s.off_energy_kwh;
    s.job_energy_kwh      = job_watt_seconds_ / kJoulesPerKwh;
    s.off_node_hours      = off_node_seconds_ / 3600.0;
    s.boots               = boots_;
    s.jobs                = jobs_;

    const FacilitySummary f = facility_.summary();
    s.cooling_energy_kwh = s.facility_energy_kwh - s.energy_kwh;
    s.peak_facility_kw   = s.peak_power_kw * config_.pue;
    s.over_cap_hours     = f.over_cap_seconds / 3600.0;
    if (f.modelled) {
        s.facility_energy_kwh = f.energy_kwh;
        s.cost                = f.cost;
        s.loss_energy_kwh     = f.loss_energy_kwh;
        s.cooling_energy_kwh  = f.cooling_energy_kwh;
        s.co2_kg              = f.co2_kg;
        s.peak_facility_kw    = f.peak_kw;
    }
    return s;
}
