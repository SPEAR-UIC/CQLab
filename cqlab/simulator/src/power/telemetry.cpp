#include "telemetry.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {

const double kNaN = std::numeric_limits<double>::quiet_NaN();

const std::pair<const char*, TelemetryQuantity> kQuantities[] = {
    {"it_power_w", TelemetryQuantity::ItPower},
    {"busy_power_w", TelemetryQuantity::BusyPower},
    {"facility_power_w", TelemetryQuantity::FacilityPower},
    {"cooling_power_w", TelemetryQuantity::CoolingPower},
    {"loss_power_w", TelemetryQuantity::LossPower},
    {"pue", TelemetryQuantity::Pue},
    {"busy_nodes", TelemetryQuantity::BusyNodes},
    {"idle_nodes", TelemetryQuantity::IdleNodes},
    {"off_nodes", TelemetryQuantity::OffNodes},
};

std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> out;
    std::string cell;
    std::istringstream in(line);
    while (std::getline(in, cell, ',')) {
        while (!cell.empty() && (cell.back() == '\r' || cell.back() == ' ')) cell.pop_back();
        std::size_t lead = 0;
        while (lead < cell.size() && cell[lead] == ' ') ++lead;
        out.push_back(cell.substr(lead));
    }
    if (!line.empty() && line.back() == ',') out.emplace_back();   // a trailing empty cell
    return out;
}

// Pearson correlation and the mean absolute / root mean square difference.
struct Agreement {
    double r = kNaN, mae = 0, rmse = 0, mean_a = 0, mean_b = 0;
};

Agreement agreement(const std::vector<double>& a, const std::vector<double>& b) {
    Agreement g;
    const std::size_t n = a.size();
    if (n == 0) return g;
    for (std::size_t i = 0; i < n; ++i) { g.mean_a += a[i]; g.mean_b += b[i]; }
    g.mean_a /= n;
    g.mean_b /= n;
    double cov = 0, va = 0, vb = 0, abs_sum = 0, sq_sum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double da = a[i] - g.mean_a, db = b[i] - g.mean_b, d = b[i] - a[i];
        cov += da * db;
        va  += da * da;
        vb  += db * db;
        abs_sum += std::fabs(d);
        sq_sum  += d * d;
    }
    g.mae  = abs_sum / n;
    g.rmse = std::sqrt(sq_sum / n);
    if (va > 0 && vb > 0) g.r = cov / std::sqrt(va * vb);
    return g;
}

// Average bins into groups of `width` seconds; only groups with every bin present count.
void regroup(const std::vector<double>& times, const std::vector<double>& a, const std::vector<double>& b,
             double bin_seconds, double width, std::vector<double>& out_a, std::vector<double>& out_b) {
    out_a.clear();
    out_b.clear();
    const long per_group = std::max(1L, std::lround(width / bin_seconds));
    if (per_group == 1) { out_a = a; out_b = b; return; }
    std::size_t i = 0;
    while (i < times.size()) {
        const double group = std::floor(times[i] / width);
        double sa = 0, sb = 0;
        long count = 0;
        while (i < times.size() && std::floor(times[i] / width) == group) {
            sa += a[i];
            sb += b[i];
            ++count;
            ++i;
        }
        if (count == per_group) {
            out_a.push_back(sa / count);
            out_b.push_back(sb / count);
        }
    }
}

double percent(double part, double whole) {
    return whole != 0 ? 100.0 * part / std::fabs(whole) : kNaN;
}

}  // namespace

TelemetryQuantity parse_telemetry_quantity(const std::string& name) {
    std::string known;
    for (const auto& q : kQuantities) {
        if (name == q.first) return q.second;
        known += std::string(known.empty() ? "" : ", ") + q.first;
    }
    throw std::invalid_argument("telemetry: unknown quantity '" + name + "' (" + known + ")");
}

const char* telemetry_quantity_name(TelemetryQuantity quantity) {
    for (const auto& q : kQuantities)
        if (q.second == quantity) return q.first;
    return "";
}

TelemetrySeries read_telemetry_series(const std::string& path, const std::string& time_column,
                                      const std::string& value_column, double scale,
                                      double offset_seconds, double bin_seconds) {
    std::ifstream file(path);
    if (!file.is_open()) throw std::runtime_error("telemetry: cannot open " + path);

    std::string line;
    if (!std::getline(file, line)) throw std::runtime_error("telemetry: " + path + " is empty");
    const std::vector<std::string> header = split_csv(line);
    const auto column = [&](const std::string& name) {
        const auto it = std::find(header.begin(), header.end(), name);
        if (it == header.end())
            throw std::runtime_error("telemetry: " + path + " has no column '" + name + "'");
        return static_cast<std::size_t>(it - header.begin());
    };
    const std::size_t tc = column(time_column), vc = column(value_column);

    std::vector<double> times, values;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::string> cells = split_csv(line);
        if (cells.size() <= std::max(tc, vc) || cells[tc].empty()) continue;
        try {
            const double t = std::stod(cells[tc]);
            const double v = cells[vc].empty() ? kNaN : std::stod(cells[vc]) * scale;
            if (!times.empty() && t <= times.back())
                throw std::runtime_error("telemetry: times in " + path + " must increase");
            times.push_back(t + offset_seconds);
            values.push_back(v);
        } catch (const std::invalid_argument&) {
            throw std::runtime_error("telemetry: not a number in " + path + ": " + line);
        }
    }
    if (times.empty()) throw std::runtime_error("telemetry: no rows in " + path);

    TelemetrySeries s;
    s.bin_seconds = bin_seconds > 0 ? bin_seconds : times.size() > 1 ? times[1] - times[0] : 3600.0;
    s.first_time  = times.front();
    const double end = times.back() + s.bin_seconds;
    const std::size_t count = static_cast<std::size_t>(std::ceil((end - s.first_time) / s.bin_seconds - 1e-9));

    // Each row is a step that lasts until the next one: average the steps per bin.
    std::vector<double> sum(count, 0.0), seen(count, 0.0);
    for (std::size_t i = 0; i < times.size(); ++i) {
        if (std::isnan(values[i])) continue;
        double from = times[i];
        const double to = i + 1 < times.size() ? times[i + 1] : end;
        std::size_t b = static_cast<std::size_t>((from - s.first_time) / s.bin_seconds + 1e-9);
        while (from < to && b < count) {
            const double edge = std::min(to, s.first_time + (b + 1) * s.bin_seconds);
            sum[b]  += values[i] * (edge - from);
            seen[b] += edge - from;
            from = edge;
            ++b;
        }
    }
    s.measured.resize(count);
    for (std::size_t b = 0; b < count; ++b)
        s.measured[b] = seen[b] >= s.bin_seconds * (1 - 1e-9) ? sum[b] / seen[b] : kNaN;
    return s;
}

TelemetryMeter::TelemetryMeter(std::shared_ptr<const TelemetryConfig> config, SimTime sim_time_of_trace_zero)
    : config_(std::move(config)), offset_(sim_time_of_trace_zero), bins_(config_->series.size()) {
    for (std::size_t i = 0; i < bins_.size(); ++i) {
        const std::size_t n = config_->series[i].measured.size();
        bins_[i].num.assign(n, 0.0);
        bins_[i].den.assign(n, 0.0);
        bins_[i].cover.assign(n, 0.0);
    }
}

void TelemetryMeter::add(SimTime from, SimTime to, const TelemetrySample& sample) {
    if (!(to > from)) return;
    for (std::size_t i = 0; i < bins_.size(); ++i) {
        const TelemetrySeries& s = config_->series[i];
        double value = 0, weight = 1;
        switch (s.quantity) {
            case TelemetryQuantity::ItPower:       value = sample.it_w; break;
            case TelemetryQuantity::BusyPower:     value = sample.busy_w; break;
            case TelemetryQuantity::FacilityPower: value = sample.facility_w; break;
            case TelemetryQuantity::CoolingPower:  value = sample.cooling_w; break;
            case TelemetryQuantity::LossPower:     value = sample.loss_w; break;
            case TelemetryQuantity::Pue:           value = sample.facility_w; weight = sample.it_w; break;
            case TelemetryQuantity::BusyNodes:     value = sample.busy_nodes; break;
            case TelemetryQuantity::IdleNodes:     value = sample.idle_nodes; break;
            case TelemetryQuantity::OffNodes:      value = sample.off_nodes; break;
        }
        const double start = s.first_time + offset_;      // simulation time of bin 0
        const double count = static_cast<double>(s.measured.size());
        double t = std::max<double>(from, start);
        const double stop = std::min<double>(to, start + count * s.bin_seconds);
        if (!(t < stop)) continue;
        std::size_t b = static_cast<std::size_t>((t - start) / s.bin_seconds + 1e-9);
        Bins& bins = bins_[i];
        while (t < stop && b < s.measured.size()) {
            const double edge = std::min(stop, start + (b + 1) * s.bin_seconds);
            const double dt = edge - t;
            bins.num[b]   += value * dt;
            bins.den[b]   += weight * dt;
            bins.cover[b] += dt;
            t = edge;
            ++b;
        }
    }
}

SimTime TelemetryMeter::first_time() const {
    double t = std::numeric_limits<double>::infinity();
    for (const TelemetrySeries& s : config_->series) t = std::min(t, s.first_time + offset_);
    return t;
}

SimTime TelemetryMeter::last_time() const {
    double t = -std::numeric_limits<double>::infinity();
    for (const TelemetrySeries& s : config_->series)
        t = std::max(t, s.first_time + offset_ + s.bin_seconds * static_cast<double>(s.measured.size()));
    return t;
}

bool TelemetryMeter::compared(std::size_t series, std::size_t bin) const {
    const TelemetrySeries& s = config_->series[series];
    return !std::isnan(s.measured[bin]) && bins_[series].cover[bin] >= s.bin_seconds * (1 - 1e-6) &&
           bins_[series].den[bin] > 0;
}

double TelemetryMeter::simulated(std::size_t series, std::size_t bin) const {
    return bins_[series].num[bin] / bins_[series].den[bin];
}

void TelemetryMeter::write(const std::string& csv_path) const {
    if (csv_path.empty()) return;
    std::ofstream f(csv_path, std::ios::trunc);
    f << "series,time,seconds,measured,simulated\n";
    for (std::size_t i = 0; i < bins_.size(); ++i) {
        const TelemetrySeries& s = config_->series[i];
        for (std::size_t b = 0; b < s.measured.size(); ++b) {
            if (!compared(i, b)) continue;
            f << s.name << "," << std::setprecision(12) << s.first_time + offset_ + b * s.bin_seconds << ","
              << s.bin_seconds << "," << std::setprecision(8) << s.measured[b] << "," << simulated(i, b) << "\n";
        }
    }
}

std::vector<TelemetryResult> TelemetryMeter::results() const {
    std::vector<TelemetryResult> out;
    for (std::size_t i = 0; i < bins_.size(); ++i) {
        const TelemetrySeries& s = config_->series[i];
        TelemetryResult r;
        r.name          = s.name;
        r.quantity      = telemetry_quantity_name(s.quantity);
        r.bin_seconds   = s.bin_seconds;
        r.measured_bins = static_cast<long>(s.measured.size());

        std::vector<double> times, m, v;
        for (std::size_t b = 0; b < s.measured.size(); ++b) {
            if (!compared(i, b)) continue;
            times.push_back(b * s.bin_seconds);
            m.push_back(s.measured[b]);
            v.push_back(simulated(i, b));
        }
        r.bins = static_cast<long>(m.size());
        if (!m.empty()) {
            const Agreement g = agreement(m, v);
            r.measured_mean  = g.mean_a;
            r.simulated_mean = g.mean_b;
            r.bias_pct       = percent(g.mean_b - g.mean_a, g.mean_a);
            r.mae_pct        = percent(g.mae, g.mean_a);
            r.rmse_pct       = percent(g.rmse, g.mean_a);
            r.correlation    = g.r;
            r.measured_peak  = *std::max_element(m.begin(), m.end());
            r.simulated_peak = *std::max_element(v.begin(), v.end());
            r.peak_error_pct = percent(r.simulated_peak - r.measured_peak, r.measured_peak);

            std::vector<double> ga, gb;
            regroup(times, m, v, s.bin_seconds, 3600.0, ga, gb);
            const Agreement hourly = agreement(ga, gb);
            r.mae_pct_hourly     = ga.empty() ? kNaN : percent(hourly.mae, hourly.mean_a);
            r.correlation_hourly = hourly.r;
            regroup(times, m, v, s.bin_seconds, 86400.0, ga, gb);
            r.correlation_daily  = agreement(ga, gb).r;
        }
        out.push_back(std::move(r));
    }
    return out;
}
