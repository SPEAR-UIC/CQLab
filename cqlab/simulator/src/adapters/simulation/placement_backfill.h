#pragma once

// Node-aware backfilling — the placement counterpart of
// legacy_backfill_candidates(). The legacy planner reasons about free proc
// COUNTS over time; this one reasons about which NODES are free when, so a
// reservation holds real nodes and a backfilled job cannot take them.

#include <deque>
#include <vector>

#include "simulator.h"
#include "../../core/system_model.h"

struct PlannedStart {
    int        job_id = -1;
    Allocation allocation;   // nodes to start on now (Simulator::try_start_job_on)
};

// `remaining` is the ordered wait queue after the primary dispatch pass; its
// front is the blocked head job. Returns the jobs to backfill right now, in
// queue order, each with the nodes chosen for it.
//
//   backfill_mode 1 (EASY)         — only the head is protected: a job may jump
//       ahead if, with it placed, the head can still start at its earliest
//       possible time. On a system with no placement constraints this selects
//       exactly the jobs the legacy count-based planner selects.
//   backfill_mode 2 (conservative) — queued jobs get reservations on specific
//       nodes, in queue order; a job backfills only if its own reservation
//       starts now. Reserving ahead for every queued job costs
//       O(queue x start times x nodes) per cycle, so — as production schedulers
//       do — only the first `reservation_depth` jobs are reserved into the
//       future. Jobs beyond that may still start now, on nodes none of those
//       reservations need. 0 picks kDefaultReservationDepth.
//
// Requires s.has_placement().
constexpr int kDefaultReservationDepth = 20;
constexpr int kExactReservationDepth   = 100;   // Simulator::set_exact_planning, up to kSmallMachine nodes; where nodes are alike, all jobs
constexpr int kSmallMachine            = 1000;

std::vector<PlannedStart> placement_backfill_candidates(const Simulator& s,
                                                        const std::deque<int>& remaining,
                                                        SimTime current_time,
                                                        int backfill_mode,
                                                        int reservation_depth = 0,
                                                        bool requested_times = false);
