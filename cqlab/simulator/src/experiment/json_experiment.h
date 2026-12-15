#pragma once

#include "../power/telemetry.h"
#include "../io/node_events_reader.h"
#include "experiment.h"
#include "../core/sim_time.h"
#include "../core/job.h"
#include "../core/policy.h"
#include "../adapters/simulation/simulator.h"
#include "../adapters/simulation/maintenance.h"
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <limits>

class JsonExperiment : public Experiment {
public:
    explicit JsonExperiment(const std::string& json_path);

    // Stream every driver's run to live.csv at this pace (simulated seconds per
    // wall-clock second, 0 = full speed). Overrides "live_pace" in the config.
    void set_live_pace(double pace) { live_pace_ = pace; }

protected:
    void input_initialization()  override;
    void driver_initialization() override;
    void output_analytics()      override;
    void write_placement_summary();
    void write_power_summary();
    void write_perf_summary();
    void write_system_summary();
    void write_objectives();
    void write_telemetry_summary();

private:
    std::string json_path_;

    std::vector<SimJob>            jobs_;
    std::vector<MaintenanceWindow> maintenance_;
    std::shared_ptr<const SystemModel> system_;   // null = legacy single pool
    std::shared_ptr<const RecordedPlacement> recorded_placement_;   // the trace's alloc_nodes, or null
    NodeEvents node_events_;                      // failures, maintenance, reservations
    int    total_procs_      = 0;
    int    max_submits_      = std::numeric_limits<int>::max();
    int    start_job_index_  = 0;
    SimTime legacy_start_time_ = 0;
    double legacy_cluster_fraction_ = 1.0;
    int    legacy_monitor_interval_ = 500;
    SimMode mode_            = SimMode::Normal;
    double live_pace_        = -1.0;              // < 0 = no live feed
    std::vector<double> size_bins_;
    std::vector<double> walltime_bins_;

    // Per registered driver, in order: what it is, for objectives.csv.
    struct DriverInfo { std::string policy; bool backfill = false; std::string params; };
    std::vector<DriverInfo> driver_info_;
    nlohmann::json          objectives_;          // the config's "objectives", or null
    std::shared_ptr<const TelemetryConfig> telemetry_;   // the config's "telemetry", or null

    // Owns the policy objects referenced by drivers
    std::vector<std::unique_ptr<SchedulerPolicy>> policies_;
};
