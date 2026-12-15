#pragma once

// PowerState — which nodes are busy, idle or powered off, and what the machine
// draws right now. The Simulator owns one whenever its system describes power;
// it is the single source of truth for power-capped starts, boot delays and
// the power reports.
//
// Node power (SystemModel::Node):
//   powered off          off_watts
//   on, `used` procs     idle_watts + (max_watts - idle_watts) * used / procs
//
// Idle shutdown is lazy: a node that has been idle for idle_shutdown_seconds is
// off from that instant, but the state only catches up when advance() is
// called. Nodes become idle in time order, so the pending shutdowns are a FIFO.
//
// A node that must boot draws its job's power from the moment it is allocated.
//
// Job intensity. By default a job drives its share of a node to max_watts. A
// job whose power was measured has an `intensity` that scales the part above
// idle instead: 0 leaves its nodes at idle, 1 is max_watts (the default, and
// the exact code path as before), above 1 is a job that drew more than the
// node's declared maximum. intensity_of() derives it from the job's watts.

#include <deque>
#include <memory>
#include <vector>

#include "../core/sim_time.h"
#include "../core/system_model.h"

class PowerState {
public:
    PowerState(std::shared_ptr<const SystemModel> system, PowerConfig config);

    const PowerConfig& config() const { return config_; }

    // Apply every shutdown due at or before `now`. `on_change(time)` is called
    // once per distinct shutdown time, after the nodes due then are off.
    template <typename F>
    void advance(SimTime now, F&& on_change) {
        start(now);
        while (!pending_.empty() && pending_.front().time <= now) {
            const SimTime when = pending_.front().time;
            bool changed = false;
            while (!pending_.empty() && pending_.front().time == when) {
                changed = power_off(pending_.front()) || changed;
                pending_.pop_front();
            }
            if (changed) on_change(when);
        }
    }
    void advance(SimTime now) { advance(now, [](SimTime) {}); }

    // A job takes / gives back its shares at `now` (call advance(now) first).
    // allocate() returns how long the job waits for powered-off nodes to boot.
    // Release with the intensity the job was allocated with.
    SimTime allocate(const Allocation& allocation, SimTime now, double intensity = 1.0);
    void    release(const Allocation& allocation, SimTime now, double intensity = 1.0);

    // Watts this allocation would add if it started now, waking nodes included.
    double start_cost(const Allocation& allocation, double intensity = 1.0) const;
    // Watts it draws above idle while it runs (the part given back when it ends).
    double run_watts(const Allocation& allocation, double intensity = 1.0) const;
    // Watts saved once its nodes have powered off again after it ends.
    double sleep_watts(const Allocation& allocation) const;
    // The least the machine can draw while a job of `procs` runs: everything
    // else at rest. Exact on identical whole-node systems, a lower bound otherwise.
    // `partition`: the only nodes it may use; -1 for any.
    double least_watts_running(int procs, double intensity = 1.0, int partition = -1) const;
    // What a job of `procs` adds above idle on the most frugal nodes there are: never more than run_watts().
    double least_run_watts(int procs, double intensity = 1.0, int partition = -1) const;
    // Intensity of a job of `procs` that draws `job_watts` in all, its nodes'
    // idle draw included. Exact when all nodes draw alike; otherwise it uses the
    // machine's average node. 1 when the watts are unknown (negative).
    double intensity_of(int procs, double job_watts, int partition = -1) const;

    double watts()      const { return watts_; }        // IT power now
    double idle_watts() const { return idle_watts_; }   // share drawn by idle, powered-on nodes
    double off_watts()  const { return off_watts_; }    // share drawn by powered-off nodes
    int    busy_nodes() const { return busy_nodes_; }
    int    off_nodes()  const { return off_nodes_; }
    int    idle_nodes() const { return static_cast<int>(used_.size()) - busy_nodes_ - off_nodes_; }
    long   boots()      const { return boots_; }
    bool   is_off(int node) const { return off_[static_cast<std::size_t>(node)] != 0; }

    // Shutdowns still to come, in time order: fn(time, watts_saved).
    template <typename F>
    void for_each_pending_shutdown(F&& fn) const {
        for (const Pending& p : pending_)
            if (still_due(p)) fn(p.time, saving(p.node));
    }
    // Earliest shutdown after `now`, or a negative value if none is pending.
    SimTime next_shutdown_after(SimTime now) const;

private:
    struct Pending {
        SimTime time;    // when the node powers off
        int     node;
        SimTime since;   // the idle_since_ it was queued for
    };

    const SystemModel::Node& node(int i) const { return system_->nodes[static_cast<std::size_t>(i)]; }
    double saving(int i) const { return node(i).idle_watts - node(i).off_watts; }
    bool   still_due(const Pending& p) const {
        const auto i = static_cast<std::size_t>(p.node);
        return used_[i] == 0 && !off_[i] && idle_since_[i] == p.since;
    }
    void start(SimTime now);
    void went_idle(int i, SimTime now);
    bool power_off(const Pending& p);

    std::shared_ptr<const SystemModel> system_;
    PowerConfig config_;

    std::vector<int>     used_;         // procs allocated per node
    std::vector<char>    off_;          // powered off
    std::vector<SimTime> idle_since_;   // meaningful while used_ == 0
    std::vector<SimTime> ready_at_;     // when a booting node is up
    std::deque<Pending>  pending_;

    double rest_watts_         = 0.0;   // the machine with no jobs: all off, or idle if never off
    struct Least {                      // the cheapest there is, per proc, over some nodes
        double per_proc = 0.0;          // watts above rest
        double wake     = 0.0;          // ... the rest-to-idle part of it
        double run      = 0.0;          // ... the idle-to-max part of it
        bool   any      = false;
    };
    const Least& least(int partition) const {
        return partition >= 0 && static_cast<std::size_t>(partition) < least_in_.size() && least_in_[static_cast<std::size_t>(partition)].any
                   ? least_in_[static_cast<std::size_t>(partition)] : least_;
    }
    Least              least_;          // over all nodes
    std::vector<Least> least_in_;       // over those of a partition
    bool   started_    = false;
    double watts_      = 0.0;
    double idle_watts_ = 0.0;
    double off_watts_  = 0.0;
    int    busy_nodes_ = 0;
    int    off_nodes_  = 0;
    long   boots_      = 0;
};
