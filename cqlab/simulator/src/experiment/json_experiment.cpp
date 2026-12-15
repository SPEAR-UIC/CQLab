#include "json_experiment.h"
#include "../io/swf_reader.h"
#include "../io/maintenance_reader.h"
#include "../io/system_reader.h"
#include "../io/job_power_reader.h"
#include "../adapters/simulation/legacy_dispatch.h"
#include "../policies/policy_factory.h"
#include "../policies/weighted.h"
#include "../policies/replay.h"
#include "metrics.h"
#include "objectives.h"
#include <cmath>
#include <filesystem>
#include <map>
#include <sstream>
#include <unordered_map>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <limits>

using json = nlohmann::json;

// ── Helpers ───────────────────────────────────────────────────────────────────
static std::vector<NodeInfo> make_nodes_for_procs(int total_procs) {
    return { NodeInfo(0, "cluster", Resources{total_procs, 0, 0}) };
}

static int infer_total_procs_from_jobs(const std::vector<SimJob>& jobs) {
    int max_seen = 1;
    for (const auto& job : jobs)
        max_seen = std::max(max_seen, job.requested.procs);
    return max_seen;
}

// "telemetry": [{ "name", "file", "column", "quantity", "time_column", "scale",
// "offset_seconds", "bin_seconds" }, ...] — measured series to set each run against.
static std::shared_ptr<const TelemetryConfig> load_telemetry(const json& cfg, const std::string& config_path) {
    if (!cfg.contains("telemetry") || cfg["telemetry"].is_null()) return nullptr;
    const json& list = cfg["telemetry"];
    if (!list.is_array()) throw std::runtime_error("'telemetry' must be a list of series");
    auto out = std::make_shared<TelemetryConfig>();
    for (const json& entry : list) {
        if (!entry.is_object() || !entry.contains("file") || !entry.contains("column") ||
            !entry.contains("quantity"))
            throw std::runtime_error("telemetry: each series needs 'file', 'column' and 'quantity'");
        std::string path = entry["file"].get<std::string>();
        if (!std::filesystem::exists(path) && !config_path.empty()) {
            const auto beside = std::filesystem::path(config_path).parent_path() / path;
            if (std::filesystem::exists(beside)) path = beside.string();
        }
        const TelemetryQuantity quantity = parse_telemetry_quantity(entry["quantity"].get<std::string>());
        TelemetrySeries s = read_telemetry_series(
            path, entry.value("time_column", std::string("time")), entry["column"].get<std::string>(),
            entry.value("scale", 1.0), entry.value("offset_seconds", 0.0), entry.value("bin_seconds", 0.0));
        s.quantity = quantity;
        s.name     = entry.value("name", entry["quantity"].get<std::string>());
        std::replace(s.name.begin(), s.name.end(), ',', ' ');
        for (const TelemetrySeries& other : out->series)
            if (other.name == s.name)
                throw std::runtime_error("telemetry: two series are named '" + s.name + "'");
        out->series.push_back(std::move(s));
    }
    return out->series.empty() ? nullptr : out;
}

// ── JsonExperiment ────────────────────────────────────────────────────────────

JsonExperiment::JsonExperiment(const std::string& json_path)
    : Experiment("JSON experiment: " + json_path),
      json_path_(json_path)
{
    // Read output_dir eagerly so it's available before run()
    std::ifstream f(json_path_);
    if (f.is_open()) {
        auto cfg = json::parse(f);
        if (cfg.contains("output_dir"))
            output_dir_ = cfg["output_dir"].get<std::string>();
    }
}

void JsonExperiment::input_initialization() {
    std::ifstream f(json_path_);
    if (!f.is_open())
        throw std::runtime_error("Cannot open config: " + json_path_);
    auto cfg = json::parse(f);

    std::string swf_path = cfg.at("swf_path").get<std::string>();

    if (cfg.contains("output_dir"))
        output_dir_ = cfg["output_dir"].get<std::string>();
    if (cfg.contains("max_submits"))
        max_submits_ = cfg["max_submits"].get<int>();
    if (cfg.contains("start_job_index"))
        start_job_index_ = cfg["start_job_index"].get<int>();
    if (cfg.contains("legacy_start_time"))
        legacy_start_time_ = cfg["legacy_start_time"].get<SimTime>();
    if (cfg.contains("legacy_cluster_fraction"))
        legacy_cluster_fraction_ = cfg["legacy_cluster_fraction"].get<double>();
    if (cfg.contains("legacy_monitor_interval"))
        legacy_monitor_interval_ = cfg["legacy_monitor_interval"].get<int>();
    if (cfg.contains("total_procs"))
        total_procs_ = cfg["total_procs"].get<int>();
    else if (cfg.contains("node_count") && cfg.contains("procs_per_node"))
        total_procs_ = cfg["node_count"].get<int>() * cfg["procs_per_node"].get<int>();
    if (cfg.contains("mode"))
        mode_ = parse_sim_mode(cfg["mode"].get<std::string>());
    if (cfg.contains("size_bins"))
        for (const auto& v : cfg["size_bins"])
            size_bins_.push_back(v.get<double>());
    if (cfg.contains("walltime_bins"))
        for (const auto& v : cfg["walltime_bins"])
            walltime_bins_.push_back(v.get<double>());

    // A described system replaces the single pool, and its size wins over any
    // total_procs / node_count shorthand.
    system_ = load_configured_system(cfg, json_path_);
    if (system_)
        total_procs_ = system_->total_procs();
    node_events_ = load_configured_node_events(cfg, json_path_, system_.get());

    SwfReader reader(swf_path);
    jobs_        = reader.read();
    check_submission_times(jobs_);
    if (!system_) drop_node_requirements(jobs_);
    if (total_procs_ <= 0)
        total_procs_ = reader.max_procs();
    if (total_procs_ <= 0)
        total_procs_ = infer_total_procs_from_jobs(jobs_);

    // Extended SWF: columns the trace carries beyond the 18 standard ones.
    if (const SwfExtension& ext = reader.extension(); !ext.fields.empty()) {
        // Printed as well: the log file is not open yet while inputs load.
        auto note = [this](const std::string& msg) {
            log(msg);
            std::cout << msg << "\n";
        };
        auto joined = [](const std::vector<std::string>& names) {
            std::string out;
            for (const std::string& n : names) out += (out.empty() ? "" : " ") + n;
            return out.empty() ? std::string("none") : out;
        };
        note("trace extension: read " + joined(ext.used) + "; not read: " + joined(ext.ignored));
        if (ext.jobs_with_power > 0)
            note("trace power: " + std::to_string(ext.jobs_with_power) + " of " + std::to_string(jobs_.size())
                + " jobs" + (system_ && system_->has_power ? "" : " (unused: no system whose nodes declare watts)"));
        if (!reader.recorded_nodes().empty()) {
            if (!system_) {
                note("trace node lists: unused (no system)");
            } else {
                std::size_t unresolved = 0;
                recorded_placement_ = std::make_shared<const RecordedPlacement>(
                    resolve_recorded_nodes(*system_, reader.recorded_nodes(), &unresolved));
                note("trace node lists: " + std::to_string(recorded_placement_->size()) + " jobs matched to "
                    + system_->name + "; " + std::to_string(unresolved) + " jobs name a node it does not have");
            }
        }
    }

    if (const std::string power_path = configured_job_power_path(cfg, json_path_); !power_path.empty()) {
        if (!system_ || !system_->has_power)
            throw std::runtime_error("job_power_path needs a system whose nodes declare watts");
        const std::size_t matched = apply_job_power(power_path, jobs_);
        log("job power: " + power_path + "  matched " + std::to_string(matched)
            + " of " + std::to_string(jobs_.size()) + " jobs");
    }

    telemetry_ = load_telemetry(cfg, json_path_);
    if (telemetry_) {
        if (!system_ || !system_->has_power)
            throw std::runtime_error("telemetry needs a system whose nodes declare watts");
        for (const TelemetrySeries& s : telemetry_->series)
            log("telemetry: " + s.name + "  " + std::to_string(s.measured.size()) + " bins of "
                + std::to_string(static_cast<long>(s.bin_seconds)) + " s");
    }

    if (cfg.contains("maintenance_csv")) {
        std::string mcsv     = cfg["maintenance_csv"].get<std::string>();
        double notice_hours  = cfg.value("maintenance_notice_hours", 48.0);
        MaintenanceReader mr(mcsv, notice_hours);
        maintenance_ = mr.read();
        log("loaded " + std::to_string(maintenance_.size())
            + " maintenance windows from " + mcsv);
    }

    log("swf: " + swf_path + "  jobs=" + std::to_string(jobs_.size())
        + "  total_procs=" + std::to_string(total_procs_));
    if (system_)
        log("system: " + system_->name + "  nodes=" + std::to_string(system_->node_count())
            + "  racks=" + std::to_string(system_->rack_count())
            + "  allocation=" + allocation_mode_name(system_->allocation)
            + "  allocator=" + system_->allocator);
    if (system_ && !system_->queues.empty())
        log("queues: " + std::to_string(system_->queues.size()));
    if (!node_events_.empty())
        log("node events: " + std::to_string(node_events_.windows.size()) + " window(s)"
            + (node_events_.failures.enabled()
                   ? ", random failures (node MTBF " + std::to_string(node_events_.failures.mtbf_hours) + " h)"
                   : ""));
}

void JsonExperiment::driver_initialization() {
    // Keep the config with the results, so every result can be traced to what produced it.
    {
        std::error_code ec;
        const auto saved = std::filesystem::path(output_dir_) / "config.json";
        if (!std::filesystem::equivalent(json_path_, saved, ec))
            std::filesystem::copy_file(json_path_, saved,
                                       std::filesystem::copy_options::overwrite_existing, ec);
    }

    std::ifstream f(json_path_);
    auto cfg = json::parse(f);

    int max_sub = std::min(max_submits_, static_cast<int>(jobs_.size()));
    const std::string base_dir = std::filesystem::path(json_path_).parent_path().string();
    if (cfg.contains("objectives")) {
        objectives_ = cfg["objectives"];
        parse_objectives(objectives_);     // a bad list fails now, not after the runs
    }
    if (cfg.contains("workers")) set_workers(cfg["workers"].get<int>());

    for (const auto& d : expand_driver_sweeps(cfg.at("drivers"))) {
        std::string type    = d.at("type").get<std::string>();
        std::transform(type.begin(), type.end(), type.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::string tag     = d.value("tag", type);
        bool backfill       = d.value("backfilling", false);
        int backfill_mode   = d.value("legacy_backfill_mode", backfill ? 1 : 0);
        int window          = d.value("window_size", std::numeric_limits<int>::max());
        if (window <= 0)
            window = 1;

        DriverConfig dc;
        dc.tag         = tag;
        dc.output_dir  = output_dir_;
        dc.max_jobs    = max_sub;
        dc.start_job   = start_job_index_;
        dc.mode        = mode_;
        dc.backfill    = backfill;
        dc.backfill_mode = backfill_mode;
        dc.backfill_depth = d.value("backfill_depth", 0);
        dc.requested_backfill_times =
            requested_backfill_times(d.value("backfill_times", cfg.value("backfill_times", std::string("actual"))));
        dc.submit_scale = legacy_cluster_fraction_;
        dc.submit_shift = legacy_start_time_;
        dc.monitor_interval = legacy_monitor_interval_;
        dc.maintenance = maintenance_;

        dc.system    = system_;
        dc.node_events = node_events_;
        dc.live_pace = live_pace_ >= 0 ? live_pace_ : cfg.value("live_pace", -1.0);
        if (dc.live_pace >= 0 && !system_)
            throw std::runtime_error("a live run (\"live_pace\" or --live) needs a 'system' or 'system_path'");
        dc.allocator = d.value("allocator", std::string());
        dc.telemetry = telemetry_;
        dc.performance = d.value("performance", cfg.value("performance", true));
        dc.feedback = d.value("feedback", cfg.value("feedback", false));
        dc.replay    = type == "replay";
        if (dc.replay) dc.recorded_placement = recorded_placement_;
        // Power settings: the system's, then the experiment's, then this driver's.
        bool power_keys = false;
        for (const char* key : {"power_cap_watts", "power_cap_schedule", "idle_shutdown_seconds", "facility"})
            power_keys = power_keys || cfg.contains(key) || d.contains(key);
        if (system_ && (system_->has_power || power_keys))
            dc.power = apply_power_overrides(
                apply_power_overrides(system_->power, *system_, cfg, base_dir), *system_, d, base_dir);
        else if (power_keys)
            throw std::runtime_error("power settings need a 'system' or 'system_path' with node watts");

        auto nodes = system_ ? system_->make_nodes() : make_nodes_for_procs(total_procs_);

        std::unique_ptr<SchedulerPolicy> policy;
        if (type == "replay") {
            policy = std::make_unique<ReplayPolicy>();
        } else if (type == "weighted") {
            const json w = d.value("weights", json::object());
            if (!w.is_object()) throw std::runtime_error("weighted: 'weights' must be an object");
            WeightedPolicy::Weights weights;
            const std::map<std::string, double*> known = {
                {"wait", &weights.wait}, {"slowdown", &weights.slowdown}, {"short", &weights.short_job},
                {"small", &weights.small_job}, {"area", &weights.area},
                {"low_power", &weights.low_power}, {"low_energy", &weights.low_energy}};
            for (auto it = w.begin(); it != w.end(); ++it) {
                auto slot = known.find(it.key());
                if (slot == known.end())
                    throw std::runtime_error("weighted: unknown weight '" + it.key() +
                        "' (wait, slowdown, short, small, area, low_power, low_energy)");
                *slot->second = it.value().get<double>();
            }
            policy = std::make_unique<WeightedPolicy>(
                weights, window, total_procs_,
                system_ && system_->has_power ? system_->max_watts_total : 0.0);
        } else {
            policy = make_heuristic_policy(type, window);
        }
        if (!policy) {
            std::cerr << "Warning: unknown driver type '" << type << "', skipping\n";
            continue;
        }

        policies_.push_back(std::move(policy));
        auto driver = std::make_unique<Driver>(jobs_, nodes, policies_.back().get(), dc);
        log("created driver: " + tag + " (type=" + type + ")");
        register_driver(std::move(driver));
        driver_info_.push_back(DriverInfo{type, backfill, d.value("sweep_params", std::string())});
    }
}

void JsonExperiment::output_analytics() {
    write_metrics(total_procs_, jobs_);

    std::cout << "\n=== Experiment Results ===\n";
    std::cout << std::left;
    std::cout << "  " << std::setw(20) << "Driver"
              << std::setw(15) << "Completed"
              << std::setw(15) << "Makespan(s)"
              << std::setw(12) << "AvgWait(s)" << "\n";
    std::cout << "  " << std::string(62, '-') << "\n";
    for (const auto& dp : drivers()) {
        std::cout << "  " << std::setw(20) << dp->tag()
                  << std::setw(15) << dp->jobs_completed()
                  << std::setw(15) << dp->makespan()
                  << std::setw(12) << std::fixed << std::setprecision(1)
                  << dp->avg_wait_time() << "\n";
    }
    std::cout << "\nSummary written to " << output_dir_ << "/summary.csv\n";

    if (system_)
        write_placement_summary();
    if (system_ && system_->has_power)
        write_power_summary();
    if (std::any_of(drivers().begin(), drivers().end(), [](const auto& d) { return d->perf() != nullptr; }))
        write_perf_summary();
    if (system_ && (!system_->queues.empty() || !node_events_.empty()))
        write_system_summary();
    if (telemetry_ || std::any_of(drivers().begin(), drivers().end(),
                                  [](const auto& d) { return d->config().replay; }))
        write_telemetry_summary();
    write_objectives();
}

// telemetry_summary.csv: how each driver's simulated series compare with the
// measured ones. replay_summary.csv: how closely each replay driver kept to the
// recorded schedule.
void JsonExperiment::write_telemetry_summary() {
    const auto number = [](double v) {
        std::ostringstream s;
        if (!std::isnan(v)) s << std::setprecision(8) << v;
        return s.str();
    };
    if (telemetry_) {
        const std::string path = output_dir_ + "/telemetry_summary.csv";
        std::ofstream csv(path, std::ios::trunc);
        csv << "tag,series,quantity,bin_seconds,bins,measured_bins,measured_mean,simulated_mean,bias_pct,"
            << "mae_pct,rmse_pct,correlation,measured_peak,simulated_peak,peak_error_pct,"
            << "mae_pct_hourly,correlation_hourly,correlation_daily\n";
        std::cout << "\n=== Telemetry (simulated against measured; % of the measured mean) ===\n";
        std::cout << "  " << std::left << std::setw(22) << "Driver" << std::setw(22) << "Series"
                  << std::right << std::setw(9) << "Bins" << std::setw(10) << "Bias %" << std::setw(10) << "MAE %"
                  << std::setw(10) << "RMSE %" << std::setw(8) << "r" << std::setw(12) << "MAE % 1h"
                  << std::setw(9) << "r 1h" << "\n";
        std::cout << "  " << std::string(110, '-') << "\n";
        for (const auto& dp : drivers()) {
            if (!dp->power() || !dp->power()->telemetry()) continue;
            for (const TelemetryResult& r : dp->power()->telemetry()->results()) {
                csv << dp->tag() << "," << r.name << "," << r.quantity << "," << number(r.bin_seconds) << ","
                    << r.bins << "," << r.measured_bins << "," << number(r.measured_mean) << ","
                    << number(r.simulated_mean) << "," << number(r.bias_pct) << "," << number(r.mae_pct) << ","
                    << number(r.rmse_pct) << "," << number(r.correlation) << "," << number(r.measured_peak) << ","
                    << number(r.simulated_peak) << "," << number(r.peak_error_pct) << ","
                    << number(r.mae_pct_hourly) << "," << number(r.correlation_hourly) << ","
                    << number(r.correlation_daily) << "\n";
                std::cout << "  " << std::left << std::setw(22) << dp->tag() << std::setw(22) << r.name
                          << std::right << std::setw(9) << r.bins << std::fixed << std::setprecision(2)
                          << std::setw(10) << r.bias_pct << std::setw(10) << r.mae_pct << std::setw(10) << r.rmse_pct
                          << std::setprecision(3) << std::setw(8) << r.correlation
                          << std::setprecision(2) << std::setw(12) << r.mae_pct_hourly
                          << std::setprecision(3) << std::setw(9) << r.correlation_hourly << "\n";
                std::cout.unsetf(std::ios::floatfield);
            }
        }
        std::cout << std::left;
        log("wrote " + path);
        std::cout << "\nTelemetry comparison written to " << path << "\n";
    }

    bool any_replay = false;
    for (const auto& dp : drivers()) any_replay = any_replay || dp->config().replay;
    if (!any_replay) return;
    const std::string path = output_dir_ + "/replay_summary.csv";
    std::ofstream csv(path, std::ios::trunc);
    csv << "tag,jobs,recorded_starts,on_time,late,late_avg_s,late_max_s,recorded_nodes,starts_on_recorded_nodes\n";
    for (const auto& dp : drivers()) {
        if (!dp->config().replay) continue;
        const ReplayStats s = dp->replay_stats();
        csv << dp->tag() << "," << s.jobs << "," << s.recorded << "," << s.recorded - s.late << ","
            << s.late << "," << number(s.late > 0 ? s.late_total / s.late : 0.0) << ","
            << number(s.late_max) << "," << s.with_nodes << "," << s.on_nodes << "\n";
        std::cout << "\nReplay [" << dp->tag() << "]: " << s.recorded - s.late << " of " << s.recorded
                  << " jobs started at their recorded time";
        if (s.late > 0)
            std::cout << "; " << s.late << " could not (late by " << std::fixed << std::setprecision(0)
                      << s.late_total / s.late << " s on average, " << s.late_max << " s at most)";
        std::cout.unsetf(std::ios::floatfield);
        std::cout << "\n";
        if (s.recorded < s.jobs)
            std::cout << "  " << s.jobs - s.recorded << " job(s) have no recorded wait and started at submission\n";
        if (s.with_nodes > 0)
            std::cout << "  " << s.on_nodes << " start(s) on the recorded nodes; " << s.with_nodes
                      << " job(s) have a node list\n";
    }
    log("wrote " + path);
}

// objectives.csv: every driver on one line, with the numbers a scheduling
// study trades off against each other. pareto.csv: the same drivers ranked on
// the config's "objectives" (or a default pair), rank 1 being the Pareto front.
void JsonExperiment::write_objectives() {
    struct Row { std::vector<std::pair<std::string, double>> values; };
    std::vector<Row> rows;
    const bool with_power = system_ && system_->has_power;
    const bool with_perf = std::any_of(drivers().begin(), drivers().end(),
                                       [](const auto& d) { return d->perf() != nullptr; });
    bool priced = false, carbon = false;

    for (const auto& dp : drivers()) {
        const Simulator& sim = dp->simulator();
        std::vector<double> waits, bslds, bsld10s;
        std::unordered_map<long long, std::pair<double, long>> by_user;   // sum of bsld, jobs
        SimTime earliest = std::numeric_limits<SimTime>::max();
        double used = 0.0, turnaround = 0.0;
        for (int id : sim.completed_jobs()) {
            const SimJob& j = sim.get_job(id);
            const SimTime start = sim.job_start_time(id);
            const SimTime wait  = start >= 0 ? start - j.submit_time : 0;
            const SimTime wt    = j.walltime > 0 ? j.walltime : 1;
            const double  bsld  = static_cast<double>(wait + wt) / static_cast<double>(wt);
            waits.push_back(wait);
            bslds.push_back(bsld);
            const double ran = sim.job_run_seconds(id);
            bsld10s.push_back(std::max(1.0, (static_cast<double>(wait) + ran) / std::max(ran, 10.0)));
            auto& u = by_user[j.user_id];
            u.first += bsld;
            ++u.second;
            earliest    = std::min(earliest, j.submit_time);
            used       += sim.job_run_seconds(id) * j.requested.procs;
            turnaround += wait + sim.job_run_seconds(id);
        }
        const double n = static_cast<double>(waits.size());
        const SimTime makespan = waits.empty() ? 0 : sim.current_time() - earliest;
        const PercentileStats ws = compute_percentile_stats(waits);
        const PercentileStats bs = compute_percentile_stats(bslds);

        // Jain's index over each user's mean slowdown: 1 = all users treated alike.
        double sum = 0.0, squares = 0.0, worst = 0.0;
        for (const auto& u : by_user) {
            const double mean = u.second.first / u.second.second;
            sum += mean;
            squares += mean * mean;
            worst = std::max(worst, mean);
        }
        const double jain = squares > 0 ? sum * sum / (by_user.size() * squares) : 1.0;

        Row r;
        auto put = [&](const char* name, double v) { r.values.emplace_back(name, v); };
        put("jobs_completed", n);
        put("wait_avg", ws.avg);
        put("wait_p95", ws.p95);
        put("wait_max", ws.max);
        put("bsld_avg", bs.avg);
        put("bsld_p95", bs.p95);
        put("bsld_max", bs.max);
        put("bsld10_avg", compute_percentile_stats(bsld10s).avg);   // the usual definition (tau 10 s, actual run)
        put("turnaround_avg", n > 0 ? turnaround / n : 0.0);
        put("makespan_s", makespan);
        put("utilization", makespan > 0 && total_procs_ > 0 ? used / (makespan * total_procs_) : 0.0);
        put("fairness_jain", jain);
        put("worst_user_bsld", worst);
        if (system_) {
            const Simulator::SystemStats& st = sim.system_stats();
            put("rejected_jobs", static_cast<double>(sim.rejected_jobs().size()));
            put("requeues", static_cast<double>(st.requeues[0] + st.requeues[1] + st.requeues[2] + st.requeues[3]));
            put("lost_node_hours", st.lost_node_seconds / 3600.0);
        }
        if (with_perf) {   // every row has the same columns: a driver without the model shows no effect
            static const PerfSummary none;
            const PerfSummary& p = dp->perf() ? dp->perf()->summary() : none;
            put("run_stretch_avg", p.stretch_mean);
            put("run_stretch_p95", p.stretch_p95);
            put("slowed_to_timeout", static_cast<double>(p.timed_out));
            put("extra_node_hours", p.node_hours - p.node_hours_nominal);
        }
        if (with_power && dp->power()) {
            const PowerSummary s = dp->power()->summary();
            put("energy_kwh", s.energy_kwh);
            put("facility_energy_kwh", s.facility_energy_kwh);
            put("pue_avg", s.energy_kwh > 0 ? s.facility_energy_kwh / s.energy_kwh : 0.0);
            put("peak_power_kw", s.peak_power_kw);
            put("peak_facility_kw", s.peak_facility_kw);
            put("cost", s.cost);
            put("co2_kg", s.co2_kg);
            put("power_blocked", static_cast<double>(sim.power_blocked_count()));
            put("over_cap_hours", s.over_cap_hours);
            priced = priced || s.cost > 0;
            carbon = carbon || s.co2_kg > 0;
            // The first telemetry series' error, so a sweep can be ranked on how well it fits.
            if (dp->power()->telemetry()) {
                const std::vector<TelemetryResult> t = dp->power()->telemetry()->results();
                if (!t.empty()) {
                    put("telemetry_mae_pct", t.front().mae_pct);
                    put("telemetry_bias_pct", t.front().bias_pct);
                }
            }
        }
        rows.push_back(std::move(r));
    }
    if (rows.empty()) return;
    for (const Row& r : rows) {   // one header serves them all
        bool same = r.values.size() == rows.front().values.size();
        for (std::size_t i = 0; same && i < r.values.size(); ++i)
            same = r.values[i].first == rows.front().values[i].first;
        if (!same) throw std::logic_error("objectives.csv: drivers report different metrics");
    }

    // What to rank on: the config's list, else waiting time against what the run costs.
    std::vector<Objective> objectives;
    if (!objectives_.is_null()) {
        objectives = parse_objectives(objectives_);
    } else {
        objectives.push_back({"wait_avg", false});
        objectives.push_back({carbon ? "co2_kg" : priced ? "cost" : with_power ? "facility_energy_kwh"
                                                                               : "utilization",
                              !with_power});
    }
    const auto value_of = [](const Row& r, const std::string& metric, bool& found) {
        for (const auto& v : r.values)
            if (v.first == metric) { found = true; return v.second; }
        found = false;
        return 0.0;
    };
    std::vector<std::vector<double>> points(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        for (const Objective& o : objectives) {
            bool found = false;
            points[i].push_back(value_of(rows[i], o.metric, found));
            if (!found)
                throw std::runtime_error("objectives: this run has no metric '" + o.metric +
                                         "' (see the header of objectives.csv)");
        }
    }
    // A driver run without the performance model beside drivers with it is a
    // control: it escapes what the others pay for. It is listed with rank 0.
    std::vector<int> rank(rows.size(), 0);
    {
        std::vector<std::vector<double>> ranked;
        std::vector<std::size_t> who;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (!with_perf || drivers()[i]->perf()) {
                ranked.push_back(points[i]);
                who.push_back(i);
            }
        const std::vector<int> found = pareto_ranks(ranked, objectives);
        for (std::size_t k = 0; k < who.size(); ++k) rank[who[k]] = found[k];
    }

    const auto number = [](double v) {
        std::ostringstream s;
        s << std::setprecision(10) << v;
        return s.str();
    };
    const std::string path = output_dir_ + "/objectives.csv";
    {
        std::ofstream csv(path, std::ios::trunc);
        csv << "tag,policy,backfill,params,pareto_rank";
        for (const auto& v : rows.front().values) csv << "," << v.first;
        csv << "\n";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const DriverInfo& info = driver_info_[i];
            csv << drivers()[i]->tag() << "," << info.policy << "," << (info.backfill ? 1 : 0) << ","
                << info.params << "," << rank[i];
            for (const auto& v : rows[i].values) csv << "," << number(v.second);
            csv << "\n";
        }
    }
    {
        std::ofstream csv(output_dir_ + "/pareto.csv", std::ios::trunc);
        csv << "tag,rank";
        for (const Objective& o : objectives) csv << "," << o.metric;
        csv << "\n# goals:";
        for (const Objective& o : objectives) csv << " " << (o.maximize ? "max:" : "min:") << o.metric;
        csv << "\n";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            csv << drivers()[i]->tag() << "," << rank[i];
            for (double v : points[i]) csv << "," << number(v);
            csv << "\n";
        }
    }

    if (rows.size() > 1) {
        std::cout << "\n=== Objectives (* = on the Pareto front of";
        for (const Objective& o : objectives) std::cout << " " << (o.maximize ? "max " : "min ") << o.metric;
        std::cout << ") ===\n";
        std::cout << "  " << std::left << std::setw(34) << "Driver";
        for (const Objective& o : objectives) std::cout << std::setw(22) << o.metric;
        std::cout << "\n  " << std::string(34 + 22 * objectives.size(), '-') << "\n";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            std::cout << "  " << std::left << std::setw(34)
                      << ((rank[i] == 1 ? "* " : "  ") + drivers()[i]->tag());
            for (double v : points[i]) std::cout << std::setw(22) << number(v);
            std::cout << "\n";
        }
    }
    log("wrote " + path);
    std::cout << "\nObjectives written to " << path << "\n";
}

// system_summary.csv: what failures, maintenance, reservations and queue rules
// cost each driver. queue_summary.csv: the same run seen per queue.
void JsonExperiment::write_system_summary() {
    const std::string path = output_dir_ + "/system_summary.csv";
    std::ofstream csv(path, std::ios::trunc);
    csv << "tag,node_failures,node_down_hours,requeues,requeues_failure,requeues_maintenance,"
        << "requeues_evicted,requeues_preempted,lost_node_hours,limit_blocked,"
        << "rejected_jobs,rejected_power_cap,rejected_queue_limit,rejected_too_large,"
        << "rejected_missed_reservation\n";

    std::cout << "\n=== System events ===\n";
    std::cout << "  " << std::left << std::setw(20) << "Driver"
              << std::setw(10) << "Failures"
              << std::setw(12) << "Down(n-h)"
              << std::setw(10) << "Requeues"
              << std::setw(11) << "Preempted"
              << std::setw(12) << "Lost(n-h)"
              << "Rejected\n";
    std::cout << "  " << std::string(82, '-') << "\n";

    for (const auto& dp : drivers()) {
        const Simulator& sim = dp->simulator();
        const Simulator::SystemStats& st = sim.system_stats();
        const long requeues = st.requeues[0] + st.requeues[1] + st.requeues[2] + st.requeues[3];
        long power_cap = 0, queue_limit = 0, too_large = 0, missed = 0;
        for (std::size_t i = 0; i < sim.rejected_jobs().size(); ++i) {
            const std::string& why = sim.rejection_reason(i);
            (why == "power_cap" ? power_cap : why == "queue_limit" ? queue_limit
             : why == "too_large" ? too_large : missed)++;
        }
        csv << dp->tag() << "," << st.failed_nodes << "," << std::fixed << std::setprecision(3)
            << st.node_down_seconds / 3600.0 << "," << requeues << ","
            << st.requeues[0] << "," << st.requeues[1] << "," << st.requeues[2] << ","
            << st.requeues[3] << "," << st.lost_node_seconds / 3600.0 << "," << st.limit_blocked << ","
            << sim.rejected_jobs().size() << "," << power_cap << "," << queue_limit << ","
            << too_large << "," << missed << "\n";

        std::cout << "  " << std::left << std::setw(20) << dp->tag() << std::fixed
                  << std::setw(10) << st.failed_nodes
                  << std::setprecision(1) << std::setw(12) << st.node_down_seconds / 3600.0
                  << std::setw(10) << requeues
                  << std::setw(11) << st.requeues[3]
                  << std::setw(12) << st.lost_node_seconds / 3600.0
                  << sim.rejected_jobs().size() << "\n";
    }
    log("wrote " + path);
    std::cout << "\nSystem summary written to " << path << "\n";

    if (system_->queues.empty()) return;
    const std::string qpath = output_dir_ + "/queue_summary.csv";
    std::ofstream qcsv(qpath, std::ios::trunc);
    qcsv << "tag,queue,priority,jobs,avg_wait,max_wait,proc_hours,requeues,rejected\n";
    for (const auto& dp : drivers()) {
        const Simulator& sim = dp->simulator();
        struct Row { long jobs = 0; double wait = 0, max_wait = 0, proc_seconds = 0; long requeues = 0, rejected = 0; };
        std::vector<Row> rows(system_->queues.size());
        for (int id : sim.completed_jobs()) {
            Row& r = rows[static_cast<std::size_t>(sim.job_queue(id))];
            const SimJob& job = sim.get_job(id);
            const SimTime start = sim.job_start_time(id), end = sim.job_end_time(id);
            const double wait = start >= 0 ? start - job.submit_time : 0;
            ++r.jobs;
            r.wait += wait;
            r.max_wait = std::max(r.max_wait, wait);
            if (start >= 0 && end >= start) r.proc_seconds += (end - start) * job.requested.procs;
        }
        for (const RequeueRecord& rq : dp->requeues())
            ++rows[static_cast<std::size_t>(sim.job_queue(rq.job_id))].requeues;
        for (int id : sim.rejected_jobs())
            ++rows[static_cast<std::size_t>(sim.job_queue(id))].rejected;
        for (std::size_t q = 0; q < rows.size(); ++q) {
            const Row& r = rows[q];
            qcsv << dp->tag() << "," << system_->queues[q].name << "," << system_->queues[q].priority
                 << "," << r.jobs << "," << std::fixed << std::setprecision(3)
                 << (r.jobs ? r.wait / r.jobs : 0.0) << "," << r.max_wait << ","
                 << r.proc_seconds / 3600.0 << "," << r.requeues << "," << r.rejected << "\n";
        }
    }
    log("wrote " + qpath);
    std::cout << "Queue summary written to " << qpath << "\n";
}

// perf_summary.csv: what the performance model cost each driver.
void JsonExperiment::write_perf_summary() {
    const std::string path = output_dir_ + "/perf_summary.csv";
    std::ofstream csv(path, std::ios::trunc);
    csv << "tag,allocator,jobs,run_stretch_avg,run_stretch_p95,run_stretch_max,comm_stretch_avg,"
           "compute_stretch_avg,cross_group_share,slowed_to_timeout,node_hours,extra_node_hours,"
           "uplink_load_avg,saturated_time_share,hottest_c,throttled_node_hours,"
           "io_stretch_avg,file_system_load_avg,file_system_over_share\n";
    std::cout << "\n=== Performance (run time against the trace's nominal run time) ===\n"
              << "  " << std::left << std::setw(20) << "Driver" << std::setw(13) << "Allocator"
              << std::setw(10) << "Stretch" << std::setw(9) << "p95" << std::setw(12) << "Comm"
              << std::setw(10) << "Compute" << std::setw(10) << "Timeouts" << "Extra node-h\n"
              << "  " << std::string(92, '-') << "\n";
    for (const auto& dp : drivers()) {
        if (!dp->perf()) continue;
        const PerfSummary& p = dp->perf()->summary();
        csv << dp->tag() << "," << dp->placement_label() << "," << p.jobs << std::fixed << std::setprecision(5)
            << "," << p.stretch_mean << "," << p.stretch_p95 << "," << p.stretch_max << ","
            << p.comm_stretch_mean << "," << p.compute_stretch_mean << "," << p.cross_share_mean << ","
            << p.timed_out << "," << std::setprecision(2) << p.node_hours << ","
            << p.node_hours - p.node_hours_nominal << "," << std::setprecision(5) << p.uplink_mean << ","
            << p.saturated_share << "," << std::setprecision(2) << p.hottest_c << ","
            << p.throttled_node_hours << "," << std::setprecision(5) << p.io_stretch_mean << ","
            << p.file_system_mean << "," << p.file_system_over << "\n";
        csv.unsetf(std::ios::floatfield);
        std::cout << "  " << std::left << std::setw(20) << dp->tag() << std::setw(13) << dp->placement_label()
                  << std::fixed << std::setprecision(3) << std::setw(10) << p.stretch_mean << std::setw(9)
                  << p.stretch_p95 << std::setw(12) << p.comm_stretch_mean << std::setw(10)
                  << p.compute_stretch_mean << std::setw(10) << p.timed_out << std::setprecision(1)
                  << p.node_hours - p.node_hours_nominal << "\n";
        std::cout.unsetf(std::ios::floatfield);
    }
    log("wrote " + path);
    std::cout << "\nPerformance summary written to " << path << "\n";
}

void JsonExperiment::write_power_summary() {
    const std::string path = output_dir_ + "/power_summary.csv";
    std::ofstream csv(path, std::ios::trunc);
    csv << "tag,cap_watts,idle_shutdown_seconds,energy_kwh,facility_energy_kwh,cost,"
        << "avg_power_kw,peak_power_kw,busy_energy_kwh,idle_energy_kwh,off_energy_kwh,"
        << "job_energy_kwh,off_node_hours,boots,power_blocked,rejected_jobs,"
        << "loss_energy_kwh,cooling_energy_kwh,pue_avg,peak_facility_kw,co2_kg,"
        << "cap_min_watts,over_cap_hours,start_hour\n";

    std::cout << "\n=== Power (" << system_->name << ": idle "
              << std::fixed << std::setprecision(1) << system_->idle_watts_total / 1000.0
              << " kW, peak " << system_->max_watts_total / 1000.0 << " kW) ===\n";
    std::cout << "  " << std::left << std::setw(20) << "Driver"
              << std::setw(12) << "Cap(kW)"
              << std::setw(13) << "Energy(MWh)"
              << std::setw(10) << "Avg(kW)"
              << std::setw(10) << "Peak(kW)"
              << std::setw(9)  << "Idle%"
              << std::setw(9)  << "Boots"
              << std::setw(10) << "Blocked"
              << "Rejected\n";
    std::cout << "  " << std::string(100, '-') << "\n";

    for (const auto& dp : drivers()) {
        if (!dp->power()) continue;
        const PowerSummary s    = dp->power()->summary();
        const PowerConfig& pc   = dp->simulator().power()->config();
        const long blocked      = dp->simulator().power_blocked_count();
        const double idle_share = s.energy_kwh > 0 ? 100.0 * s.idle_energy_kwh / s.energy_kwh : 0.0;

        csv << dp->tag() << "," << std::fixed << std::setprecision(1) << pc.cap_watts << ","
            << pc.idle_shutdown_seconds << "," << std::setprecision(3)
            << s.energy_kwh << "," << s.facility_energy_kwh << "," << s.cost << ","
            << s.avg_power_kw << "," << s.peak_power_kw << ","
            << s.busy_energy_kwh << "," << s.idle_energy_kwh << "," << s.off_energy_kwh << ","
            << s.job_energy_kwh << "," << s.off_node_hours << ","
            << s.boots << "," << blocked << ","
            << dp->simulator().rejected_jobs().size() << ","
            << s.loss_energy_kwh << "," << s.cooling_energy_kwh << ","
            << (s.energy_kwh > 0 ? s.facility_energy_kwh / s.energy_kwh : 0.0) << ","
            << s.peak_facility_kw << "," << s.co2_kg << ","
            << std::setprecision(1) << pc.lowest_cap() << "," << std::setprecision(3)
            << s.over_cap_hours << "," << pc.start_hour << "\n";

        std::cout << "  " << std::left << std::setw(20) << dp->tag() << std::fixed;
        if (pc.cap_schedule) {
            // A schedule: its lowest and highest level; the machine's maximum means no cap.
            std::ostringstream range;
            range << std::fixed << std::setprecision(0) << pc.lowest_cap() / 1000.0 << "-";
            if (pc.cap_watts >= system_->max_watts_total) range << "none";
            else                                          range << pc.cap_watts / 1000.0;
            std::cout << std::setw(12) << range.str();
        } else if (pc.has_cap()) {
            std::cout << std::setprecision(1) << std::setw(12) << pc.cap_watts / 1000.0;
        } else {
            std::cout << std::setw(12) << "-";
        }
        std::cout << std::setprecision(2) << std::setw(13) << s.energy_kwh / 1000.0
                  << std::setprecision(1) << std::setw(10) << s.avg_power_kw
                  << std::setw(10) << s.peak_power_kw
                  << std::setw(9)  << idle_share
                  << std::setw(9)  << s.boots
                  << std::setw(10) << blocked
                  << dp->simulator().rejected_jobs().size() << "\n";
    }
    log("wrote " + path);
    std::cout << "\nPower summary written to " << path << "\n";
}

void JsonExperiment::write_placement_summary() {
    const std::string path = output_dir_ + "/placement_summary.csv";
    std::ofstream csv(path, std::ios::trunc);
    csv << "tag,allocator,placements,avg_nodes,avg_fragments,contiguous_frac,"
        << "avg_racks,single_rack_frac,avg_rack_spread,"
        << "avg_fragmentation,avg_free_runs,alloc_util,placement_blocked\n";

    std::cout << "\n=== Placement (" << system_->name << ": " << system_->node_count()
              << " nodes, " << system_->rack_count() << " racks, "
              << allocation_mode_name(system_->allocation) << ") ===\n";
    std::cout << "  " << std::left << std::setw(20) << "Driver"
              << std::setw(21) << "Allocator"
              << std::setw(11) << "Fragments"
              << std::setw(8)  << "Racks"
              << std::setw(15) << "Fragmentation"
              << std::setw(11) << "AllocUtil"
              << "Blocked\n";
    std::cout << "  " << std::string(93, '-') << "\n";

    for (const auto& dp : drivers()) {
        if (!dp->placement()) continue;
        const PlacementSummary s = dp->placement()->summary();
        const long blocked = dp->simulator().placement_blocked_count();

        csv << dp->tag() << "," << dp->placement_label() << "," << s.placements << ","
            << std::fixed << std::setprecision(4)
            << s.avg_nodes << "," << s.avg_fragments << "," << s.contiguous_frac << ","
            << s.avg_racks << "," << s.single_rack_frac << "," << s.avg_rack_spread << ","
            << s.avg_fragmentation << "," << s.avg_free_runs << "," << s.alloc_util << ","
            << blocked << "\n";

        std::cout << "  " << std::left << std::setw(20) << dp->tag()
                  << std::setw(21) << dp->placement_label()
                  << std::fixed << std::setprecision(2)
                  << std::setw(11) << s.avg_fragments
                  << std::setw(8)  << s.avg_racks
                  << std::setprecision(4)
                  << std::setw(15) << s.avg_fragmentation
                  << std::setw(11) << s.alloc_util
                  << blocked << "\n";
    }
    log("wrote " + path);
    std::cout << "\nPlacement summary written to " << path << "\n";
}
