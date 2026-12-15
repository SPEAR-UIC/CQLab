#pragma once

// PlacementRecorder — observes every allocation a Simulator makes and turns it
// into the placement outputs: one row per job start (placement.csv), the
// machine's free-space shape over time (fragmentation.csv), and run totals
// (PlacementSummary). Attach with:
//
//   sim.set_allocation_observer([&rec](int job, SimTime t, const Allocation& a, bool started) {
//       rec.on_change(job, t, a, started);
//   });
//
// "Free" here means a completely idle node. A free RUN is a maximal stretch of
// adjacent idle nodes (adjacent = consecutive node ids); fragmentation is
//   1 - largest_free_run / free_nodes
// — 0 when all free nodes form one block, approaching 1 as they scatter.

#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../core/sim_time.h"
#include "../core/system_model.h"

struct PlacementSummary {
    long   placements        = 0;    // job starts recorded
    double avg_nodes         = 0.0;  // nodes per placement
    double avg_fragments     = 0.0;  // separate node runs per placement (1 = contiguous)
    double contiguous_frac   = 0.0;  // share of placements in a single run
    double avg_racks         = 0.0;  // racks touched per placement
    double single_rack_frac  = 0.0;  // share of placements inside one rack
    double avg_rack_spread   = 0.0;  // racks touched / fewest racks that could hold it
    double avg_fragmentation = 0.0;  // time-weighted, see above
    double avg_free_runs     = 0.0;  // time-weighted count of free runs
    double alloc_util        = 0.0;  // allocated proc-seconds / (total procs * observed span)
};

class PlacementRecorder {
public:
    explicit PlacementRecorder(std::shared_ptr<const SystemModel> system);

    // Optional CSV outputs; pass an empty path to skip one.
    void open(const std::string& placement_csv, const std::string& fragmentation_csv);

    void on_change(int job_id, SimTime time, const Allocation& allocation, bool started);

    // Close the observation window at `end_time` and flush. Call once, after the run.
    void finish(SimTime end_time);

    PlacementSummary summary() const;

    // Current free-space shape (useful to tests and live views).
    int free_nodes()       const { return free_nodes_; }
    int free_runs()        const { return static_cast<int>(runs_.size()); }
    int largest_free_run() const { return run_lengths_.empty() ? 0 : run_lengths_.rbegin()->first; }
    double fragmentation() const;

private:
    void advance_to(SimTime time);
    void write_fragmentation_row(SimTime time);
    void mark_busy(int first, int last);   // [first, last): idle -> busy
    void mark_idle(int first, int last);   // [first, last): busy -> idle
    void add_run(int first, int last);
    void remove_run(std::map<int, int>::iterator it);

    std::shared_ptr<const SystemModel> system_;

    std::vector<int>   used_procs_;       // per node
    std::map<int, int> runs_;             // free run start -> one past its end
    std::map<int, int> run_lengths_;      // run length -> how many runs have it
    int                free_nodes_ = 0;
    long               busy_procs_ = 0;

    // Time-weighted integrals over [first_time_, last_time_].
    bool    started_       = false;
    SimTime first_time_    = 0;
    SimTime last_time_     = 0;
    double  frag_integral_ = 0.0;
    double  runs_integral_ = 0.0;
    double  proc_seconds_  = 0.0;

    // Per-placement sums.
    long   placements_      = 0;
    double sum_nodes_       = 0.0;
    double sum_fragments_   = 0.0;
    long   contiguous_      = 0;
    double sum_racks_       = 0.0;
    long   single_rack_     = 0;
    double sum_rack_spread_ = 0.0;

    std::ofstream      placement_file_;
    std::ofstream      fragmentation_file_;
    std::vector<int>   rack_seen_;        // scratch: last placement that touched each rack
};

// "0-15 32-47 60" — an allocation's nodes as ranges of consecutive ids.
std::string format_node_ranges(const Allocation& allocation);
