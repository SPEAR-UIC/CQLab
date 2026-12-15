#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// Allocator — WHERE a job runs. Deliberately separate from SchedulerPolicy,
// which decides the ORDER jobs are considered in: any policy can be paired with
// any allocator.
//
// An allocator is handed the machine and a per-node view of what is free, and
// picks the nodes for one job. The same call serves both "can this start now?"
// (the view is the live machine) and "could this start at time T?" (the view is
// a projected future — see placement_backfill.cpp).
// ─────────────────────────────────────────────────────────────────────────────

#include <memory>
#include <string>
#include <vector>

#include "../core/resources.h"
#include "../core/system_model.h"

class Allocator {
public:
    virtual ~Allocator() = default;

    virtual std::string name() const = 0;

    // Choose nodes for a job requesting `req`.
    //   free — one entry per node of `sys`: what is free on it. A node the
    //          caller wants left alone (down, reserved) is passed as all zero.
    // On success fills `out` (ascending node order) and returns true; on
    // failure returns false and leaves `out` empty.
    //
    // Under AllocationMode::Exclusive only completely idle nodes are used and
    // each is taken whole. Under Shared, procs are taken from any node with
    // room. A resource dimension the system does not describe (no node memory,
    // no GPUs anywhere) is not a constraint.
    //
    // Implementations must be deterministic, stateless and const: one instance
    // is shared by every simulator copy, across threads.
    virtual bool select(const SystemModel& sys,
                        const std::vector<Resources>& free,
                        const Resources& req,
                        Allocation& out) const = 0;

    // True if select() succeeds whenever enough capacity is free, wherever it
    // lies — the allocator only chooses WHICH nodes, never refuses for shape.
    // Backfill planning can then work on free-proc counts, which is exact and
    // far cheaper than per-node planning. Leave false for an allocator that can
    // fail despite sufficient capacity (e.g. one that needs adjacent nodes).
    // Whether a job needs all its nodes side by side: then no gap of enough nodes means no place.
    virtual bool one_piece() const { return false; }
    virtual bool any_free_nodes_work() const { return false; }
};

// A recorded placement: put a job on the nodes it ran on on the real machine,
// taken in the order given. Follows the same rules as select() (whole idle
// nodes under Exclusive, proc packing under Shared). False, with `out` empty,
// if those nodes, as `free` shows them, do not hold the request.
bool select_on_nodes(const SystemModel& sys,
                     const std::vector<Resources>& free,
                     const Resources& req,
                     const std::vector<int>& nodes,
                     Allocation& out);

//   first_fit  — lowest-numbered nodes that work. Fast, fragments freely.
//   best_fit   — the smallest hole (run of adjacent free nodes) that holds the
//                job; if none does, the fewest holes. Keeps large holes intact.
//   contiguous — one unbroken run of adjacent nodes, or the job waits.
//   rack_aware — fewest racks: the tightest single rack that holds the job,
//                otherwise the emptiest racks first.
//   group_aware — the same for network groups (performance model: dragonfly
//                groups, fat-tree pods); racks where there is no network model.
//   fastest    — the fastest nodes first (performance model: node speed). The
//                slowest node sets a parallel job's pace, so this keeps slow
//                nodes out of jobs while faster ones are free.
// Returns nullptr for an unknown name.
std::shared_ptr<const Allocator> make_allocator(const std::string& name);

const std::vector<std::string>& allocator_names();
