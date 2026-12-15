#pragma once

#include <string>
#include <vector>
#include <fstream>
#include <climits>

#include <memory>
#include <atomic>

#include "simulator.h"
#include "../../core/policy.h"
#include "../../core/sim_time.h"
#include "../../core/system_model.h"
#include <optional>
#include "../../placement/placement_recorder.h"
#include "live_feed.h"
#include "../../perf/perf_recorder.h"
#include "../../power/power_recorder.h"
#include "../../io/node_events_reader.h"

struct DriverConfig {
    std::string tag;
    std::string output_dir;
    int         max_jobs  = INT_MAX;   // cap on how many jobs to submit
    int         start_job = 0;         // index into sorted job list to start from
    SimMode     mode      = SimMode::Normal;
    bool        backfill  = false;
    int         backfill_mode = 0;     // 0=off, 1=EASY, 2=conservative
    int         backfill_depth = 0;    // node-aware conservative only; 0 = default
    bool        requested_backfill_times = false;   // plan with the time asked for, not the trace's run time
    double      submit_scale  = 1.0;   // legacy cluster_fraction
    SimTime     submit_shift  = 0;     // legacy start
    int         monitor_interval = 0;  // legacy Q-event interval
    std::vector<MaintenanceWindow> maintenance;

    // Placement (optional). With a system the Driver's nodes must be
    // system->make_nodes(); each job is then mapped to a node list by the
    // allocator, and the run also writes placement.csv and fragmentation.csv.
    // Null keeps the legacy single-pool machine and its outputs unchanged.
    std::shared_ptr<const SystemModel> system;
    std::string allocator;             // empty = the system's own choice

    // Power (only with a system whose nodes declare watts): this run's cap,
    // idle shutdown and boot time. Unset = the system's own settings. The run
    // also writes power.csv and job_energy.csv.
    std::optional<PowerConfig> power;

    // Use the system's performance model, if it has one: run times then depend on
    // placement, network load and heat. The run also writes job_perf.csv and
    // conditions.csv. false = every job runs the trace's time, for comparison.
    bool performance = true;

    // Node failures, maintenance and reservations (only with a system). The
    // run then also writes node_events.csv and requeues.csv.
    NodeEvents node_events;

    // Live view (only with a system): stream job starts and ends to live.csv
    // and hold the run to this many simulated seconds per wall-clock second so
    // it can be watched. 0 = stream at full speed; negative = off.
    double live_pace = -1.0;

    // Users react: a job that follows another (SWF fields 17 and 18) is submitted
    // when that one has ended in this run, not at the trace's time (core/followers.h).
    bool feedback = false;

    // Replay: release each job to the scheduler at the time it started on the
    // real machine (submit + the trace's wait) and start it as soon as it
    // fits, so the run follows the recorded schedule instead of a policy's.
    // Waits are still counted from the job's submission.
    bool replay = false;
    // Replay only, with a system: the nodes each job ran on (the trace's
    // alloc_nodes). A listed job is put on those nodes when they are free.
    std::shared_ptr<const RecordedPlacement> recorded_placement;

    // Measured telemetry to set the run against (only with a system whose
    // nodes declare watts). The run then also writes telemetry.csv.
    std::shared_ptr<const TelemetryConfig> telemetry;
};

// How closely a replay kept to the recorded schedule.
struct ReplayStats {
    long   jobs = 0;          // completed
    long   recorded = 0;      // of those, with a recorded start
    long   late = 0;          // started after their recorded start
    double late_total = 0.0;  // seconds, over the late jobs
    double late_max = 0.0;
    long   with_nodes = 0;    // completed jobs that have recorded nodes
    long   on_nodes = 0;      // job starts that used the recorded nodes
};

// One time a running job lost its nodes and went back to the queue.
struct RequeueRecord {
    SimTime                  time;
    int                      job_id;
    Simulator::RequeueReason reason;
    int                      nodes;
    double                   lost_node_seconds;
};

// Write the per-job results CSV (job_id,req_proc,req_time,run,wait,submit,start,end)
// from a completed Simulator. Free function so the offline Driver and the headless
// `online-run` subcommand emit byte-identical per-job output: the online-advisory
// committed schedule is provably identical to an offline Driver run of the same
// policy, so the dashboard preprocesses both through one path. Single-sourced —
// same can't-drift principle as make_swf_job_record.
void write_job_results_csv(const Simulator& sim, const std::string& path);

class Driver {
public:
    Driver(std::vector<SimJob>    jobs,
           std::vector<NodeInfo>  nodes,
           SchedulerPolicy*       policy,
           DriverConfig           config);

    // Run the simulation to completion
    void run();

    // Results (valid after run())
    double avg_wait_time()  const { return avg_wait_time_; }
    SimTime makespan()      const { return makespan_; }
    int    jobs_completed() const;

    // Access the underlying simulator (e.g. for MCTS to snapshot state)
    // Jobs this run was given (after start_job and max_jobs).
    int jobs_submitted() const { return total_jobs_; }

    Simulator&       simulator()       { return sim_; }
    const Simulator& simulator() const { return sim_; }

    // Placement results (valid after run()); nullptr without a system.
    const PlacementRecorder* placement() const { return placement_.get(); }
    std::string allocator_name() const;
    // How this run placed its jobs, for reports: the allocator's name, or
    // "recorded+<allocator>" for a replay that puts jobs back on the nodes the
    // trace lists and leaves only the rest to the allocator.
    std::string placement_label() const;

    // Power results (valid after run()); nullptr unless the system describes power.
    const PowerRecorder* power() const { return power_.get(); }

    // What the performance model did (valid after run()); nullptr without one.
    const PerfRecorder* perf() const { return perf_.get(); }
    const std::vector<RequeueRecord>& requeues() const { return requeues_; }

    // Progress, safe to read from another thread while run() is going. With
    // quiet progress the driver prints no bar of its own (several drivers
    // running at once would write over each other's).
    void set_quiet_progress(bool quiet) { quiet_progress_ = quiet; }
    int  progress_jobs() const { return progress_jobs_.load(std::memory_order_relaxed); }
    int  total_jobs()    const { return total_jobs_; }

    // Valid after run(); all zero unless config().replay.
    ReplayStats replay_stats() const;

    const std::string&   tag()    const { return config_.tag; }
    const DriverConfig& config() const { return config_; }

private:
    // ── Just-in-time submit insertion ────────────────────────────────────────
    // Keeps the event queue small by inserting Submit events one at a time
    // rather than pre-loading all of them at construction.
    std::optional<std::pair<SimTime,int>> next_submit_event();
    void insert_pending_submits(std::optional<Event> next_sim_event,
                                std::optional<std::pair<SimTime,int>>& pending);

    // ── Output ───────────────────────────────────────────────────────────────
    void open_output_files();
    void log_event(const Event& e);
    void report_to_live(const Event& e);
    void log_legacy_snapshot(char event_code, SimTime sim_time);
    void log_legacy_monitors(SimTime start_time, std::optional<SimTime> next_time);
    void process_scheduling_cycle_event();
    void log_cycle(int cycle, SimTime sim_time,
                   int jobs_finished, int queue_len, int queue_size, double util,
                   int jobs_running, double cycle_ms,
                   const std::string& selected_policy,
                   int jobs_run);
    void print_progress();
    void write_job_results();

    // ── Post-run ─────────────────────────────────────────────────────────────
    void compute_stats();

    // ── State ────────────────────────────────────────────────────────────────
    DriverConfig     config_;
    std::string      run_dir_;       // output_dir/tag/

    std::vector<SimJob> jobs_sorted_;  // sorted by submit_time (a replay: the run's jobs by recorded start)
    // When a job is handed to the scheduler: its submission, or in a replay its recorded start.
    SimTime release_time(const SimJob& job) const;
    SimTime trace_zero_ = 0;           // simulation time of the trace's time 0
    int  submit_cursor_ = 0;           // next index to submit
    int  submit_limit_  = 0;           // absolute index limit
    bool has_pending_   = true;        // false once all jobs submitted

    Simulator        sim_;
    SchedulerPolicy* policy_;          // not owned — caller keeps it alive
    void warn_about_jobs_over_cap(const PowerConfig& power) const;
    void write_system_events() const;
    std::vector<RequeueRecord> requeues_;

    std::unique_ptr<PlacementRecorder> placement_;   // only with config_.system
    std::unique_ptr<PerfRecorder>      perf_;
    std::unique_ptr<PowerRecorder>     power_;       // only if the system describes power
    std::unique_ptr<LiveFeed>          live_;        // only with config_.live_pace >= 0
    std::size_t                        live_rejected_ = 0;   // rejections already reported to it

    bool             quiet_progress_ = false;
    std::atomic<int> progress_jobs_{0};

    int  cycle_number_          = 0;
    int  total_jobs_            = 0;
    int  cycle_primary_started_ = 0;
    int  cycle_backfill_started_= 0;

    // Output files
    std::ofstream perf_file_;
    std::ofstream event_file_;
    std::ofstream legacy_sys_file_;

    // Post-run stats
    double avg_wait_time_ = 0.0;
    SimTime makespan_     = 0;
};
