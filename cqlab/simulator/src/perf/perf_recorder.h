#pragma once

// Writes what the performance model did to a run:
//   job_perf.csv    one row per finished run of a job
//   conditions.csv  the machine after every change: uplink load, stretch, heat
// and keeps the totals for perf_summary.csv.

#include <fstream>
#include <string>

#include "performance.h"

struct PerfSummary {
    long   jobs = 0;
    long   timed_out = 0;            // killed at their walltime only because they were slowed
    double stretch_mean = 1.0;       // run / nominal, averaged over jobs
    double stretch_p95 = 1.0;
    double stretch_max = 1.0;
    double comm_stretch_mean = 1.0;  // over jobs that communicate across groups
    double compute_stretch_mean = 1.0;
    double io_stretch_mean = 1.0;    // over jobs that use the file system
    double cross_share_mean = 0.0;   // over jobs with traffic and at least two nodes
    double node_hours_nominal = 0.0, node_hours = 0.0;
    double uplink_mean = 0.0;        // time averages
    double saturated_share = 0.0;    // of the time, some uplink was overloaded
    double file_system_mean = 0.0;   // load / bandwidth, time average
    double file_system_over = 0.0;   // of the time, the file system was overloaded
    double hottest_c = 0.0;
    double throttled_node_hours = 0.0;
};

class PerfRecorder {
public:
    explicit PerfRecorder(std::shared_ptr<const SystemModel> system) : system_(std::move(system)) {}
    void open(const std::string& jobs_path, const std::string& conditions_path);
    void on_finished(const JobPerfRecord& record, const SimJob& job);
    void on_change(SimTime time, const PerfState& state);
    void finish(SimTime end);
    const PerfSummary& summary() const { return summary_; }

private:
    void flush_interval(SimTime until);

    std::shared_ptr<const SystemModel> system_;
    std::ofstream jobs_, conditions_;
    PerfSummary summary_;
    std::vector<double> stretches_;
    double comm_sum_ = 0, compute_sum_ = 0, cross_sum_ = 0, io_sum_ = 0;
    long   comm_jobs_ = 0, traffic_jobs_ = 0, io_jobs_ = 0;
    bool       have_ = false;
    SimTime    since_ = 0;
    Conditions now_;
    double     observed_ = 0, uplink_sum_ = 0, saturated_ = 0, files_sum_ = 0, files_over_ = 0;
};
