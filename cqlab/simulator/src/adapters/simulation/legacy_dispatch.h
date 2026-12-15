#pragma once

#include "simulator.h"
#include "../../core/policy.h"
#include <deque>
#include <string>
#include <vector>

struct LegacyDispatchConfig {
    bool backfill = false;
    int  backfill_mode = 0;
    // Node-aware conservative backfilling only: how many queued jobs get a
    // reservation in the future. 0 = the planner's default. See
    // placement_backfill.h.
    int  backfill_depth = 0;
    // Replay: start every queued job that fits, in order, holding nothing back
    // for the jobs ahead of it. No reservations are planned.
    bool start_all_that_fit = false;
    // What a plan takes as the length of a job that has not started. false: its
    // run time in the trace, as CQSim does, though no scheduler could know it.
    // true: the time its user asked for, which it cannot exceed.
    bool requested_times = false;
};

// "backfill_times" in a config: "actual" (the default) or "requested".
bool requested_backfill_times(const std::string& text);

std::vector<int> legacy_backfill_candidates(const Simulator& s,
                                            const std::deque<int>& remaining,
                                            SimTime current_time,
                                            SimMode mode,
                                            int backfill_mode,
                                            bool requested_times = false);

// How long the backfill planners assume a queued job will hold its resources.
// Single-sourced so the legacy and the node-aware planner cannot drift.
SimTime legacy_reservation_duration(const SimJob& job, SimMode mode, bool requested_times = false);

// The backfill pass of a scheduling cycle: choose which of `remaining` (the
// ordered queue left after the primary pass) can jump ahead, and start them.
// Uses the node-aware planner when the simulator has placement, the legacy
// count-based one otherwise. Returns `remaining` minus the jobs it started;
// adds the number started to `backfill_started`.
std::deque<int> backfill_remaining_jobs(Simulator& s,
                                        std::deque<int> remaining,
                                        SimTime current_time,
                                        const LegacyDispatchConfig& config,
                                        int& backfill_started);

std::deque<int> dispatch_ordered_jobs(Simulator& s,
                                      SchedulerPolicy* policy,
                                      SimTime current_time,
                                      int& primary_started,
                                      int& backfill_started);

void install_legacy_scheduling_callback(Simulator& sim,
                                        SchedulerPolicy* policy,
                                        const LegacyDispatchConfig& config,
                                        int* cycle_primary_started,
                                        int* cycle_backfill_started);
