#include "facility.h"

#include <algorithm>
#include <cmath>
#include <iomanip>

namespace {
const double kJoulesPerKwh = 3.6e6;
}

double conversion_efficiency(const FacilityConfig& f, double load) {
    const auto& curve = f.efficiency;
    if (curve.empty()) return 1.0;
    if (load <= curve.front().first) return curve.front().second;
    if (load >= curve.back().first)  return curve.back().second;
    for (std::size_t i = 1; i < curve.size(); ++i) {
        if (load > curve[i].first) continue;
        const double span = curve[i].first - curve[i - 1].first;
        const double w = span > 0 ? (load - curve[i - 1].first) / span : 1.0;
        return curve[i - 1].second + w * (curve[i].second - curve[i - 1].second);
    }
    return curve.back().second;
}

FacilityPower facility_power(const FacilityConfig* f, double static_pue, double it_watts,
                             double max_it_watts, double temperature_c) {
    FacilityPower p;
    if (!f) {
        p.cooling = (static_pue - 1.0) * it_watts;
        return p;
    }
    const double load = max_it_watts > 0 ? it_watts / max_it_watts : 0.0;
    const double eff  = conversion_efficiency(*f, load);
    p.loss  = eff > 0 ? it_watts / eff - it_watts : 0.0;
    p.other = f->other_watts;
    if (!f->cooling_modelled) {
        p.cooling = (static_pue - 1.0) * it_watts;
        return p;
    }
    const double heat = it_watts + p.loss;
    p.cooling = heat * f->fan_pump_fraction + f->cooling_fixed_watts;
    if (temperature_c >= f->free_cooling_below_c) {
        const double cop = std::max(f->min_cop,
                                    f->cop + f->cop_per_degree * (temperature_c - f->reference_c));
        p.cooling += heat / cop;
    }
    return p;
}

FacilityMeter::FacilityMeter(const PowerConfig& power, double max_it_watts)
    : power_(power), max_it_watts_(max_it_watts) {
    if (power.facility) {
        config_   = *power.facility;
        modelled_ = true;
    } else {
        config_.price_per_kwh = Signal::constant(power.price_per_kwh);
    }
    if (!(config_.sample_seconds > 0)) config_.sample_seconds = 900;
}

void FacilityMeter::open(const std::string& facility_csv) {
    if (facility_csv.empty()) return;
    file_.open(facility_csv, std::ios::trunc);
    file_ << "time,seconds,it_w,loss_w,cooling_w,other_w,facility_w,pue,temperature_c,"
             "price_per_kwh,carbon_g_per_kwh,cap_w,cost,co2_kg\n";
}

SimTime FacilityMeter::next_signal_change(SimTime t) const {
    SimTime next = std::min({config_.temperature_c.next_change(t),
                             config_.price_per_kwh.next_change(t),
                             config_.carbon_g_per_kwh.next_change(t)});
    if (power_.cap_schedule) next = std::min(next, power_.cap_schedule->next_change(t));
    return next;
}

void FacilityMeter::add(SimTime from, SimTime to, double it_watts) {
    if (!(to > from)) return;
    if (!started_) {
        started_   = true;
        bin_start_ = from;
    }
    SimTime t = from;
    while (t < to) {
        const SimTime bin_end = bin_start_ + config_.sample_seconds;
        const SimTime until   = std::min({to, bin_end, next_signal_change(t)});
        piece(t, until, it_watts);
        t = until;
        if (t >= bin_end) {
            write_bin();
            bin_start_ = bin_end;
        }
    }
}

void FacilityMeter::scan(SimTime from, SimTime to, double it_watts) const {
    if (!on_piece_) return;
    for (SimTime t = from; t < to;) {
        const SimTime until = std::min(to, next_signal_change(t));
        on_piece_(t, until, it_watts,
                  facility_power(modelled_ ? &config_ : nullptr, power_.pue, it_watts, max_it_watts_,
                                 config_.temperature_c.at(t)));
        t = until;
    }
}

void FacilityMeter::piece(SimTime from, SimTime to, double it_watts) {
    const double dt = to - from;
    if (!(dt > 0)) return;
    const double temperature = config_.temperature_c.at(from);
    const double price       = config_.price_per_kwh.at(from);
    const double carbon      = config_.carbon_g_per_kwh.at(from);
    const FacilityPower p = facility_power(modelled_ ? &config_ : nullptr, power_.pue, it_watts,
                                           max_it_watts_, temperature);
    const double facility = p.total(it_watts);
    const double kwh      = facility * dt / kJoulesPerKwh;
    const double cap      = power_.has_cap() ? power_.cap_at(from) : 0.0;

    bin_.seconds     += dt;
    bin_.it          += it_watts * dt;
    bin_.loss        += p.loss * dt;
    bin_.cooling     += p.cooling * dt;
    bin_.other       += p.other * dt;
    bin_.temperature += temperature * dt;
    bin_.price       += price * dt;
    bin_.carbon      += carbon * dt;
    if (power_.has_cap() && cap < max_it_watts_) {   // a cap at the machine's maximum is no cap
        bin_.cap         += cap * dt;
        bin_.cap_seconds += dt;
    }
    bin_.cost        += kwh * price;
    bin_.co2_g       += kwh * carbon;

    peak_watts_ = std::max(peak_watts_, facility);
    if (power_.has_cap() && it_watts > cap + 1e-6) over_cap_seconds_ += dt;
    if (on_piece_) on_piece_(from, to, it_watts, p);
}

void FacilityMeter::write_bin() {
    if (!(bin_.seconds > 0)) return;
    total_.seconds += bin_.seconds;
    total_.it      += bin_.it;
    total_.loss    += bin_.loss;
    total_.cooling += bin_.cooling;
    total_.other   += bin_.other;
    total_.cost    += bin_.cost;
    total_.co2_g   += bin_.co2_g;

    if (file_.is_open()) {
        const double s        = bin_.seconds;
        const double it       = bin_.it / s;
        const double facility = (bin_.it + bin_.loss + bin_.cooling + bin_.other) / s;
        file_ << std::setprecision(17) << bin_start_ << "," << std::setprecision(10) << s << ","
              << it << "," << bin_.loss / s << "," << bin_.cooling / s << "," << bin_.other / s << ","
              << facility << "," << (it > 0 ? facility / it : 0.0) << ","
              << bin_.temperature / s << "," << bin_.price / s << "," << bin_.carbon / s << ",";
        if (bin_.cap_seconds > 0) file_ << bin_.cap / bin_.cap_seconds;
        file_ << "," << bin_.cost << "," << bin_.co2_g / 1000.0 << "\n";
    }
    bin_ = Bin{};
}

void FacilityMeter::finish() {
    write_bin();
    if (file_.is_open()) file_.flush();
}

FacilitySummary FacilityMeter::summary() const {
    FacilitySummary s;
    s.modelled           = modelled_;
    s.energy_kwh         = (total_.it + total_.loss + total_.cooling + total_.other) / kJoulesPerKwh;
    s.loss_energy_kwh    = total_.loss / kJoulesPerKwh;
    s.cooling_energy_kwh = total_.cooling / kJoulesPerKwh;
    s.other_energy_kwh   = total_.other / kJoulesPerKwh;
    s.cost               = total_.cost;
    s.co2_kg             = total_.co2_g / 1000.0;
    s.peak_kw            = peak_watts_ / 1000.0;
    s.over_cap_seconds   = over_cap_seconds_;
    return s;
}
