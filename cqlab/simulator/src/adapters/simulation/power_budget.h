#pragma once

// PowerBudget — the power cap as a backfill planner sees it: watts still free
// under the cap from `now` on, as a step function of time.
//
// It starts from what the machine draws now and rises as running jobs end and
// as idle nodes power off. A planner asks fits() before it gives a job a slot
// and calls reserve() when it does, exactly as it does for procs.
//
// The plan is never optimistic. A job's Demand assumes every node it gets is
// powered off (`wake`), and those watts stay reserved until the nodes would
// power off again after the job; a release only gives back what is certain.
// So a start the plan allows is one the Simulator's exact check allows too.
//
// With a cap schedule the free watts also move with the cap: a job fits only
// if it stays under the cap in force at every moment of its run.
//
// Without a cap the budget is inactive: fits() is always true, and the planners
// behave exactly as before.

#include <vector>

#include "simulator.h"

class PowerBudget {
public:
    struct Demand {
        double run  = 0.0;   // watts above idle while the job holds its nodes
        double wake = 0.0;   // watts to bring its nodes from off to idle
    };

    PowerBudget(const Simulator& s, SimTime now);

    bool active() const { return active_; }

    // A job that ties up `procs` on a system whose nodes all draw alike.
    // `intensity` is the job's (Simulator::job_intensity).
    Demand for_footprint(int procs, double intensity = 1.0) const;
    // A job on these nodes.
    Demand for_allocation(const Allocation& allocation, double intensity = 1.0) const;

    // Whether the cap rules a job out on any nodes at all. Asked before nodes are looked for, which
    // on a large machine costs far more.
    bool hopeless(SimTime start, SimTime end, int procs, double intensity, int partition) const;

    bool fits(SimTime start, SimTime end, const Demand& demand) const;
    void reserve(SimTime start, SimTime end, const Demand& demand);

    // Every instant the free watts rise — the start times worth trying.
    const std::vector<SimTime>& gain_times() const { return gain_times_; }

private:
    struct Point {
        SimTime time;
        double  free;
    };
    bool        room(SimTime start, SimTime end, double watts) const;
    void        take(SimTime start, SimTime end, double watts);
    std::size_t ensure(SimTime time);

    // With a cap schedule: make every cap change up to `time` a point of the timeline.
    void   cover(SimTime time) const;
    double free_at(const Point& p) const {
        return cap_ ? p.free + (cap_->at(p.time) - cap0_) : p.free;
    }

    const Simulator*     sim_;
    bool                 active_ = false;
    SimTime              tail_   = 0;   // how long woken nodes stay on after a job
    const Signal*        cap_    = nullptr;   // the schedule, if the cap varies
    double               cap0_   = 0.0;       // the cap at `now`; Point::free is relative to it
    mutable SimTime            covered_until_ = 0;
    mutable std::vector<Point> timeline_;
    std::vector<SimTime> gain_times_;
};
