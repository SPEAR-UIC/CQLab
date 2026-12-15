#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// Performance model: how fast a placed job actually runs.
//
// Without it a job's run time is the trace's, wherever it lands. With it the
// trace's run time is the NOMINAL one (all nodes at speed 1, all traffic inside
// one network group, nothing in the way) and a running job's speed follows the
// conditions around it, recomputed whenever they change:
//
//   stretch = ( (1 - f - h) * compute + f * comm + h * io ) / system_speed(t)
//
//   f, h     the shares of the nominal run time spent communicating (comm_frac)
//            and reading or writing files (io_frac)
//   compute  1 / min over the job's nodes of speed_i * thermal_i
//            (bulk-synchronous: everyone waits for the slowest node)
//   comm     1 + x * ( (1 + cross_group_penalty) * wait(U) - 1 )
//            x = share of the job's traffic that leaves its network groups,
//            U = load / capacity of the busiest group uplink it uses
//   io       wait(load / bandwidth of the file system)
//   wait(u)  how much longer a transfer takes on a link with mean load u:
//            max(1, u) for steady traffic; with bursts, the mean of max(1, L)
//            over a log-normal load L with mean u and the given variation
//
// Network: nodes belong to groups (dragonfly groups, fat-tree pods) joined by
// uplinks. The load on an uplink is the sum of what every running job offers it
// at nominal speed; an overloaded uplink slows all its users in proportion.
// With `detours` an uplink is a bundle of direct links, one for each other group:
// what two groups send each other beyond theirs passes through the other groups,
// evenly, and loads their uplinks as well. A share of it (`adaptive`) goes where there is
// most room instead, filling the least busy uplinks to one level: as good as routing can be.
// In a grid (torus, hypercube) a job loads every link between its groups that its
// traffic passes over, and U is the load of the fullest of them.
//
// Temperature: node = supply(t) + inlet offset + rack_c_per_kw * rack power
//              + c_per_watt * node power (steady state, no thermal inertia);
//              above throttle_c a node loses slowdown_per_c of its speed per degree.
//
// Keeping to bandwidth (keep_to_bandwidth): a slowed job sends what it has to send
// over a longer time. So a link carries the sum of rate / stretch of its jobs, never
// more than it can, and they wait as if the load were that times their wait:
//
//   load = carried * wait(load)      carried = sum of rate / stretch, over the bandwidth
//
// solved for all links, the file system and all jobs together, as each job's stretch
// depends on the waits and they on it. Without, the load is what jobs offer at
// nominal speed, and a crowded link could carry more than its bandwidth.
//
// A job is still killed at its walltime, so a slowed job can run out of time;
// that keeps every reservation a planner makes on walltimes valid.
// ─────────────────────────────────────────────────────────────────────────────

#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "../core/job.h"
#include "../core/sim_time.h"
#include "../core/system_model.h"

// What one finished run of a job looked like.
struct JobPerfRecord {
    int     job_id = -1;
    SimTime start = 0, end = 0;
    int     nodes = 0;
    int     groups = 0;             // network groups it touched (0 = no network model)
    double  nominal = 0.0;          // seconds at stretch 1
    double  cross_share = 0.0;      // share of its traffic that left its groups
    double  comm_stretch = 1.0;     // time averages over the run
    double  compute_stretch = 1.0;
    double  io_stretch = 1.0;
    double  max_temp_c = 0.0;       // hottest any of its nodes got (thermal model only)
    double  done = 1.0;             // share of its work finished
    bool    timed_out = false;      // hit its walltime only because it was slowed

    double run() const { return static_cast<double>(end - start); }
    double stretch() const { return nominal > 0 ? run() / (nominal * (done > 0 ? done : 1.0)) : 1.0; }
};

// The machine's state at one instant, for reports and agents.
struct Conditions {
    double uplink_max = 0.0, uplink_mean = 0.0;   // load / capacity over the groups
    int    saturated_groups = 0;                  // uplinks with load > capacity
    double file_system_load = 0.0;                // load / bandwidth
    double stretch_mean = 1.0;                    // over running jobs, weighted by nodes
    double hottest_c = 0.0;
    int    throttled_nodes = 0;
    double system_speed = 1.0;
};

// wait(u) above.
double transfer_wait(double load, double burst_cv);

// The same curve from a table, for where it is asked for millions of times: cubic
// between points 1% apart, off by less than one part in 10^9.
class WaitCurve {
public:
    explicit WaitCurve(double burst_cv);
    double operator()(double load) const;
private:
    static constexpr double kFrom = -7.0, kStep = 0.01;      // natural logarithm of the load
    static constexpr int    kPoints = 1400;                  // from 0.1% to 1,100 times the bandwidth
    double              cv_;
    std::vector<double> value_, slope_;
};

class PerfState {
public:
    explicit PerfState(std::shared_ptr<const SystemModel> system);

    // A job takes its nodes. `start` may lie ahead of `now` (booting nodes);
    // `limit` is its walltime. node_watts = draw per share above idle.
    void start(const SimJob& job, std::shared_ptr<const Allocation> allocation, SimTime now,
               SimTime start, SimTime limit, const std::vector<double>& node_watts);
    // A job gives its nodes back. The record says how the run went.
    JobPerfRecord remove(int job_id, SimTime now);

    // Bring every job whose conditions changed up to `now`. Calls
    // moved(job_id, end) for each job whose end time is new or different.
    void refresh(SimTime now, const std::function<void(int, SimTime)>& moved);
    bool dirty() const { return any_dirty_; }
    double work_under_way(SimTime now) const;                  // node seconds at full speed that running jobs have done
    void conditions_changed() { all_dirty_ = any_dirty_ = true; }   // a signal stepped
    void keep_to_bandwidth(bool yes);

    // The first instant after `t` at which the supply temperature or the
    // system speed changes; +infinity if never.
    SimTime next_signal_change(SimTime t) const;

    // ── Reading ──────────────────────────────────────────────────────────────
    Conditions conditions(SimTime now) const;
    double stretch_of(int job_id) const;               // 1 if not running
    double uplink_load(int group) const;               // load / capacity, with what passes through; in a grid, of the fullest link from there
    double link_load(int link) const;                  // the same of one link (PerformanceConfig::links)
    double passing_gbs(int group) const;               // of it: GB/s between two other groups
    double passing_evenly(int group) const;            // ... were it spread over all of them
    // What a running job offers each group's uplink, GB/s; nullptr if it is not running.
    const std::vector<std::pair<int, double>>* uplinks_of(int job_id) const;
    double file_system_load() const {                  // load / bandwidth
        return cfg_->file_system_gbs > 0 ? file_system_gbs_ / cfg_->file_system_gbs : 0.0;
    }
    double node_temp(int node, SimTime now) const;
    const PerformanceConfig& config() const { return *cfg_; }

private:
    struct PairFlow { int a, b; double gbs; };         // a < b, GB/s each way
    struct Running {
        std::shared_ptr<const Allocation> allocation;
        std::vector<double> node_watts;
        std::vector<std::pair<int, double>> uplinks;   // group -> GB/s it offers the uplink
        std::vector<PairFlow> pairs;                   // the same between each two groups, for detours
        std::vector<int> racks;
        int     groups = 0;
        double  nominal = 0, remaining = 0;            // seconds at stretch 1
        double  comm_frac = 0, cross = 0;
        double  io_frac = 0, io_gbs = 0;               // io_gbs: all its nodes together
        double  stretch = 1, comm = 1, compute = 1, io = 1;
        SimTime start = 0, since = 0, limit = 0, end = -1;
        double  comm_sum = 0, compute_sum = 0, io_sum = 0, max_temp = 0;   // integrals over run time
        bool    fresh = true, changed = false;
        double  carries = 0;                           // 1 / stretch, as it stands in the sums of its links
    };

    void   advance(Running& r, SimTime now) const;
    void   recompute(Running& r, SimTime now, bool nodes_changed);
    double link_wait(int link);                       // transfer_wait of its uplink, worked out once for each load
    void   settle(SimTime now);                        // the waits that links, files and jobs agree on
    void   carry(Running& r, double sign);             // what it really sends, onto its links, or off them
    void   slow(Running& r, SimTime now) const;        // its stretch, from the waits
    void   traffic(Running& r, double gbs, CommPattern pattern) const;
    void   direct(const std::vector<PairFlow>& pairs, double sign);   // put on the direct links, or take off
    double thermal_speed(double temp_c) const;
    // Detours of `total` GB/s through the groups with most room beside `own` traffic, all filled to one level.
    void   least_busy(const std::vector<double>& own, double total, std::vector<double>& through) const;

    std::shared_ptr<const SystemModel>       system_;
    std::shared_ptr<const PerformanceConfig> cfg_;
    std::map<int, Running> running_;           // ordered: event order must not depend on hashing
    std::vector<double> uplink_gbs_;           // offered load per group, or per link in a grid
    std::vector<double> link_wait_;            // by group; < 0 = the load has changed since
    double              uneven_gbs_ = 0;       // detours between groups that differ: all their uplinks together; 0 if they are alike
    std::vector<double> pair_gbs_;             // detours only: offered between a and b, at a * groups + b, a < b
    std::vector<double> over_gbs_;             // ... what a group's direct links cannot take, summed over the others
    double              over_total_ = 0;       // ... and over all pairs
    double              files_wait_ = -1;      // the same for the file system
    double              file_system_gbs_ = 0;  // offered load
    std::vector<double> node_watts_;           // thermal only
    std::vector<double> rack_watts_;
    std::vector<char>   group_dirty_, rack_dirty_;
    bool all_dirty_ = false, any_dirty_ = false, files_dirty_ = false;

    bool                keeps_ = false;        // keep_to_bandwidth
    std::shared_ptr<const WaitCurve> link_curve_, file_curve_;
    std::vector<double> carried_gbs_;          // by group: rate / stretch of its jobs
    std::vector<double> wait_;                 // by group: how much longer a transfer takes on its link
    double              files_carried_gbs_ = 0, files_now_ = 1;
    double              detour_ratio_ = 1;     // carried over offered, between all groups
    std::vector<double> through_;              // adaptive only: by group, what passes through as things are carried
    mutable std::vector<double> through_offered_;   // ... and as offered; worked out when asked for
    mutable bool        through_stale_ = true;
};
