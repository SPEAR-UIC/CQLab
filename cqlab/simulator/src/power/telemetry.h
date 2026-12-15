#pragma once

// Telemetry replay — set what the simulation says the machine did against what
// was measured on it. A TelemetrySeries is one measured quantity over time (IT
// power, busy nodes, ...) cut into equal bins; a TelemetryMeter collects the
// same quantity from a run, bin by bin, and reports how far apart they are.
//
// Times in a telemetry file are trace times (the SWF's clock). A run may shift
// its clock; the meter is told the simulation time of trace time 0.

#include <memory>
#include <string>
#include <vector>

#include "../core/sim_time.h"

enum class TelemetryQuantity {
    ItPower,         // the nodes' draw
    BusyPower,       // IT power less what idle and powered-off nodes draw
    FacilityPower,
    CoolingPower,
    LossPower,       // power conversion
    Pue,             // facility energy / IT energy within the bin
    BusyNodes,
    IdleNodes,
    OffNodes,
};

// "it_power_w", "busy_power_w", ...; throws std::invalid_argument on an unknown name.
TelemetryQuantity parse_telemetry_quantity(const std::string& name);
const char*       telemetry_quantity_name(TelemetryQuantity q);

struct TelemetrySeries {
    std::string         name;                 // label in the outputs
    TelemetryQuantity   quantity = TelemetryQuantity::ItPower;
    double              first_time  = 0.0;    // trace time at which bin 0 starts
    double              bin_seconds = 0.0;
    std::vector<double> measured;             // mean per bin; NaN where nothing was measured
};

struct TelemetryConfig {
    std::vector<TelemetrySeries> series;
};

// Read one series from a CSV with a header. Each row's value holds from its
// time until the next row's (the last one for one bin). `bin_seconds` <= 0
// takes the spacing of the first two rows. Values are multiplied by `scale`
// and times moved by `offset_seconds`. Throws std::runtime_error.
TelemetrySeries read_telemetry_series(const std::string& path, const std::string& time_column,
                                      const std::string& value_column, double scale = 1.0,
                                      double offset_seconds = 0.0, double bin_seconds = 0.0);

// The machine as simulated over one stretch of time.
struct TelemetrySample {
    double it_w = 0, busy_w = 0, facility_w = 0, cooling_w = 0, loss_w = 0;
    double busy_nodes = 0, idle_nodes = 0, off_nodes = 0;
};

// How one simulated series compares with its measurement, over the bins the
// meter was fed in full. Percentages are of the measured mean.
struct TelemetryResult {
    std::string name;
    std::string quantity;
    double bin_seconds = 0;
    long   bins = 0;                 // compared
    long   measured_bins = 0;        // in the file
    double measured_mean = 0, simulated_mean = 0;
    double bias_pct = 0;             // (simulated - measured) mean
    double mae_pct = 0, rmse_pct = 0;
    double correlation = 0;          // NaN when either side is constant
    double measured_peak = 0, simulated_peak = 0, peak_error_pct = 0;
    double mae_pct_hourly = 0, correlation_hourly = 0, correlation_daily = 0;
};

class TelemetryMeter {
public:
    // `sim_time_of_trace_zero`: simulation time = trace time + this.
    TelemetryMeter(std::shared_ptr<const TelemetryConfig> config, SimTime sim_time_of_trace_zero);

    // The machine was in this state from `from` to `to` (simulation time).
    void add(SimTime from, SimTime to, const TelemetrySample& sample);

    // Write telemetry.csv (series,time,seconds,measured,simulated — one row per
    // compared bin, in simulation time). An empty path writes nothing.
    void write(const std::string& csv_path) const;

    std::vector<TelemetryResult> results() const;

    // Simulation times at which the measurements begin and end.
    SimTime first_time() const;
    SimTime last_time() const;

private:
    struct Bins {
        std::vector<double> num, den, cover;   // value x seconds, weight, seconds seen
    };
    bool   compared(std::size_t series, std::size_t bin) const;
    double simulated(std::size_t series, std::size_t bin) const;

    std::shared_ptr<const TelemetryConfig> config_;
    SimTime offset_;
    std::vector<Bins> bins_;
};
