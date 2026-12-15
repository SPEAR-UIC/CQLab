#pragma once

// PowerRecorder — turns a Simulator's power changes into the power outputs:
// the machine's draw over time (power.csv), the energy each job is charged
// (job_energy.csv) and run totals (PowerSummary). Attach with:
//
//   sim.set_power_observer([&rec](SimTime t, const PowerState& p) { rec.on_power(t, p); });
//   sim.set_allocation_observer(... rec.on_change(job, t, allocation, started) ...);
//
// A job is charged the full draw of what it holds — for each node, max_watts
// (or, for a job with measured power, the watts its intensity gives) times its
// share of the node's procs — for as long as it holds it, boot included. Under whole-node allocation the jobs' energy plus the idle and
// powered-off energy add up to the machine's.

#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>

#include "facility.h"
#include "power_state.h"
#include "telemetry.h"

struct PowerSummary {
    double span_seconds        = 0.0;   // observed window
    double energy_kwh          = 0.0;   // IT energy
    double facility_energy_kwh = 0.0;   // energy_kwh * pue, or the facility model's
    double cost                = 0.0;   // facility energy at the price in force
    double loss_energy_kwh     = 0.0;   // power conversion (facility model)
    double cooling_energy_kwh  = 0.0;   // cooling, or the static pue's overhead
    double co2_kg              = 0.0;   // facility energy at the grid's carbon intensity
    double peak_facility_kw    = 0.0;
    double over_cap_hours      = 0.0;   // time the machine drew more than the cap in force
    double avg_power_kw        = 0.0;
    double peak_power_kw       = 0.0;
    double busy_energy_kwh     = 0.0;   // drawn by nodes with a job on them
    double idle_energy_kwh     = 0.0;   // drawn by powered-on nodes with none
    double off_energy_kwh      = 0.0;   // drawn by powered-off nodes
    double job_energy_kwh      = 0.0;   // charged to jobs
    double off_node_hours      = 0.0;
    long   boots               = 0;     // nodes powered back on for a job
    long   jobs                = 0;     // job allocations charged
};

class PowerRecorder {
public:
    PowerRecorder(std::shared_ptr<const SystemModel> system, PowerConfig config);

    // Optional CSV outputs; pass an empty path to skip one.
    void open(const std::string& power_csv, const std::string& job_energy_csv,
              const std::string& facility_csv = "");

    void on_power(SimTime time, const PowerState& state);
    // `intensity` is the job's (PowerState): 1 unless its power was measured.
    void on_change(int job_id, SimTime time, const Allocation& allocation, bool started,
                   double intensity = 1.0);

    // Compare the run with measured telemetry (telemetry.h); call before the
    // run. `sim_time_of_trace_zero`: simulation time = trace time + this.
    // finish() writes `telemetry_csv` (empty = no file). Outside the run's own
    // span the machine is taken as idle before it and as it ended after it.
    void set_telemetry(std::shared_ptr<const TelemetryConfig> config, SimTime sim_time_of_trace_zero,
                       const std::string& telemetry_csv = "");
    const TelemetryMeter* telemetry() const { return telemetry_.get(); }

    // Close the observation window at `end_time` and flush. Call once, after the run.
    void finish(SimTime end_time);

    PowerSummary summary() const;

    // Watts a job holding this allocation is charged.
    double job_watts(const Allocation& allocation, double intensity = 1.0) const;

private:
    struct Sample {
        double watts = 0.0, idle = 0.0, off = 0.0;
        int    busy_nodes = 0, idle_nodes = 0, off_nodes = 0;
    };
    struct Held {
        SimTime since;
        double  watts;
        int     nodes;
    };
    void advance_to(SimTime time);
    void write_row();

    std::shared_ptr<const SystemModel> system_;
    PowerConfig config_;
    FacilityMeter facility_;
    std::unique_ptr<TelemetryMeter> telemetry_;
    std::string telemetry_csv_;

    bool    started_   = false;
    bool    row_dirty_ = false;   // sample_ not yet written for last_time_
    SimTime first_time_ = 0;
    SimTime last_time_  = 0;
    Sample  sample_;              // state from last_time_ on

    double watt_seconds_      = 0.0;
    double idle_watt_seconds_ = 0.0;
    double off_watt_seconds_  = 0.0;
    double off_node_seconds_  = 0.0;
    double job_watt_seconds_  = 0.0;
    double peak_watts_        = 0.0;
    long   boots_             = 0;
    long   jobs_              = 0;

    std::unordered_map<int, Held> held_;
    std::ofstream power_file_;
    std::ofstream job_file_;
};
