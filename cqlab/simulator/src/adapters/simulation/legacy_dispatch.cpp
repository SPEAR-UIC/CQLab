#include "legacy_dispatch.h"
#include "placement_backfill.h"
#include "power_budget.h"
#include "reservation_timeline.h"

#include <algorithm>
#include <stdexcept>
#include <unordered_set>

using namespace reservation_timeline;

namespace {

static std::vector<ReservationPoint>
build_reservation_timeline(const Simulator& s, SimTime current_time) {
    // Under placement a running job ties up its whole allocation, which can
    // exceed its request (whole nodes).
    const bool placed = s.has_placement();
    std::vector<std::pair<SimTime, int>> releases;
    for (int jid : s.running_jobs()) {
        SimTime end_time = s.get_job_end_time(jid);
        if (end_time < current_time)
            continue;
        releases.push_back({end_time, placed ? s.job_footprint_procs(jid)
                                             : s.get_job(jid).requested.procs});
    }
    std::sort(releases.begin(), releases.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<ReservationPoint> timeline;
    timeline.push_back({current_time, s.available_procs()});

    int free_procs = s.available_procs();
    for (std::size_t i = 0; i < releases.size();) {
        SimTime time = releases[i].first;
        while (i < releases.size() && releases[i].first == time) {
            free_procs += releases[i].second;
            ++i;
        }
        timeline.push_back({time, free_procs});
    }
    return timeline;
}

// Procs a queued job will tie up once started. Identity in the legacy model;
// under whole-node placement a request is rounded up to full nodes.
struct Footprint {
    int node_procs = 1;
    explicit Footprint(const Simulator& s) {
        const SystemModel* sys = s.system();
        if (sys && sys->allocation == AllocationMode::Exclusive && sys->uniform_node_procs > 1)
            node_procs = sys->uniform_node_procs;
    }
    int operator()(const SimJob& job) const {
        const int procs = job.requested.procs;
        if (node_procs <= 1) return procs;
        return ((procs + node_procs - 1) / node_procs) * node_procs;
    }
};

// reserve_earliest() for a job that must also fit the power budget.
SimTime reserve_earliest_within(std::vector<ReservationPoint>& timeline, PowerBudget& budget,
                                SimTime current_time, int procs, SimTime duration,
                                double intensity) {
    if (!budget.active())
        return reserve_earliest(timeline, current_time, procs, duration);
    if (timeline.empty())
        return current_time;

    const PowerBudget::Demand demand = budget.for_footprint(procs, intensity);
    SimTime start = timeline.back().time;   // as reserve_earliest: the last point if nothing fits
    for (std::size_t i = ensure_timepoint(timeline, current_time); i < timeline.size(); ++i) {
        const SimTime candidate = timeline[i].time;
        if (timeline[i].free_procs >= procs &&
            can_fit_interval(timeline, candidate, candidate + duration, procs) &&
            budget.fits(candidate, candidate + duration, demand)) {
            start = candidate;
            break;
        }
    }
    reserve_interval(timeline, start, start + duration, procs);
    budget.reserve(start, start + duration, demand);
    return start;
}

}  // namespace

SimTime legacy_reservation_duration(const SimJob& job, SimMode mode, bool requested_times) {
    if (requested_times && mode != SimMode::Perfect && job.walltime > 0) return job.walltime;
    return job.run_time > 0 ? job.run_time : job.walltime;
}

bool requested_backfill_times(const std::string& text) {
    if (text == "requested") return true;
    if (text == "actual")    return false;
    throw std::runtime_error("'backfill_times' must be \"requested\" or \"actual\", not \"" + text + "\"");
}

std::vector<int> legacy_backfill_candidates(const Simulator& s,
                                            const std::deque<int>& remaining,
                                            SimTime current_time,
                                            SimMode mode,
                                            int backfill_mode,
                                            bool requested_times) {
    std::vector<int> selected;
    if (remaining.size() <= 1 || backfill_mode <= 0)
        return selected;

    std::vector<ReservationPoint> timeline = build_reservation_timeline(s, current_time);
    const Footprint footprint(s);

    // Power (inactive, and free, unless the simulator has a cap): each slot
    // must fit the watt budget as well, and a job may hold its nodes for a
    // boot before it runs.
    PowerBudget budget(s, current_time);
    const SimTime boot = s.boot_margin();
    for (SimTime t : budget.gain_times())
        ensure_timepoint(timeline, t);

    const SimJob& head = s.get_job(remaining.front());
    reserve_earliest_within(
        timeline,
        budget,
        current_time,
        footprint(head),
        legacy_reservation_duration(head, mode, requested_times) + boot,
        s.job_intensity(head.id)
    );

    for (std::size_t idx = 1; idx < remaining.size(); ++idx) {
        const SimJob& job = s.get_job(remaining[idx]);
        SimTime duration = legacy_reservation_duration(job, mode, requested_times) + boot;
        const int procs = footprint(job);
        const PowerBudget::Demand demand = budget.for_footprint(procs, s.job_intensity(job.id));
        bool can_backfill = can_fit_interval(
            timeline,
            current_time,
            current_time + duration,
            procs
        ) && budget.fits(current_time, current_time + duration, demand);
        if (can_backfill)
            selected.push_back(job.id);

        if (backfill_mode == 1) {
            if (can_backfill) {
                reserve_interval(
                    timeline,
                    current_time,
                    current_time + duration,
                    procs
                );
                budget.reserve(current_time, current_time + duration, demand);
            }
        } else {
            reserve_earliest_within(timeline, budget, current_time, procs, duration,
                                    s.job_intensity(job.id));
        }
    }

    return selected;
}

std::deque<int> dispatch_ordered_jobs(Simulator& s,
                                      SchedulerPolicy* policy,
                                      SimTime current_time,
                                      int& primary_started,
                                      int& backfill_started) {
    State state;
    state.current_time = current_time;
    // Ordering policies only read total capacity from State::nodes, so under
    // placement hand them one aggregate node instead of copying every node.
    if (s.has_placement())
        state.nodes = { NodeInfo(0, s.system()->name, Resources{s.system()->total_procs(), 0, 0}) };
    else
        state.nodes = s.nodes();
    state.sim = &s;

    for (int id : s.get_job_queue())
        state.pending.push_back(&s.get_job(id));
    for (int id : s.running_jobs())
        state.running.push_back(&s.get_job(id));
    for (const Job* job : state.pending)
        state.job_walltimes.emplace(job->id, s.job_walltime_for(job->id));
    for (const Job* job : state.running)
        state.job_walltimes.emplace(job->id, s.job_walltime_for(job->id));

    std::vector<const Job*> ordered = policy ? policy->order(state) : state.pending;
    std::unordered_set<int> started;

    primary_started = 0;
    backfill_started = 0;

    const bool queues = s.has_placement() && !s.system()->queues.empty();
    if (!queues) {
        for (std::size_t i = 0; i < ordered.size(); ++i) {
            int job_id = ordered[i]->id;
            if (!s.try_start_job(job_id, current_time, false))
                break;
            started.insert(job_id);
            primary_started++;
        }
    } else {
        // Queue priority outranks the policy's order; within a tier the policy decides.
        const SystemModel& sys = *s.system();
        if (sys.queues_have_priority) {
            std::stable_sort(ordered.begin(), ordered.end(), [&sys](const Job* a, const Job* b) {
                return sys.queues[static_cast<std::size_t>(sys.queue_for(*a))].priority >
                       sys.queues[static_cast<std::size_t>(sys.queue_for(*b))].priority;
            });
        }
        // Jobs start in order until one cannot. With separate node pools
        // (queues on different partitions, reservations) that stops only its
        // own pool.
        const bool pools = s.has_pools();
        std::vector<char> pool_blocked;
        for (std::size_t i = 0; i < ordered.size(); ++i) {
            int job_id = ordered[i]->id;
            if (s.held_by_limit(job_id))
                continue;                   // waits on its queue's limit, not on nodes
            int pool = 0;
            if (pools) {
                pool = s.job_pool(job_id);
                if (pool >= static_cast<int>(pool_blocked.size()))
                    pool_blocked.resize(static_cast<std::size_t>(pool) + 1, 0);
                if (pool_blocked[static_cast<std::size_t>(pool)]) continue;
            }
            if (!s.try_start_job(job_id, current_time, false) &&
                !s.try_preempt_for(job_id, current_time)) {
                if (!pools) break;
                pool_blocked[static_cast<std::size_t>(pool)] = 1;
                continue;
            }
            started.insert(job_id);
            primary_started++;
        }
    }

    std::deque<int> remaining;
    for (const Job* job : ordered) {
        if (!started.count(job->id))
            remaining.push_back(job->id);
    }
    return remaining;
}

// With placement, may the backfill pass still plan on free-proc counts? Yes
// when nodes are interchangeable for every job in the queue: the allocator
// takes any free nodes, each job's footprint is known up front, and no job
// carries a memory or GPU requirement that its nodes might not meet: where jobs
// have whole nodes, as many as it asks for may have enough whichever they are. Then a count plan is
// always realisable — whichever nodes are free at start time will do — and it
// costs the same as the legacy planner regardless of machine size.
static bool count_planning_is_exact(const Simulator& s, const std::deque<int>& remaining) {
    const SystemModel& sys = *s.system();
    if (!s.allocator()->any_free_nodes_work()) return false;
    if (sys.allocation == AllocationMode::Exclusive && sys.uniform_node_procs <= 0) return false;
    if (s.power_capped() && !sys.power_uniform) return false;   // watts depend on the nodes
    if (s.has_node_restrictions()) return false;                // pools, or a known node window
    if (sys.tracks_memory || sys.tracks_gpus) {
        for (int job_id : remaining) {
            const Resources& req = s.get_job(job_id).requested;
            if (sys.tracks_memory && s.get_job(job_id).mem_per_node_mb > sys.least_node_memory_mb)
                return false;   // some nodes are too small for it
            const bool memory = sys.tracks_memory && req.memory_mb > 0, gpus = sys.tracks_gpus && req.gpus > 0;
            if (!memory && !gpus) continue;
            if (sys.allocation != AllocationMode::Exclusive || !s.exact_planning()) return false;
            const long count = (req.procs + sys.uniform_node_procs - 1) / sys.uniform_node_procs;
            if (memory && count * sys.least_node_memory_mb < req.memory_mb) return false;
            if (gpus && count * static_cast<long>(sys.least_node_gpus) < req.gpus) return false;
        }
    }
    return true;
}

std::deque<int> backfill_remaining_jobs(Simulator& s,
                                        std::deque<int> remaining,
                                        SimTime current_time,
                                        const LegacyDispatchConfig& config,
                                        int& backfill_started) {
    if (!config.backfill || config.backfill_mode <= 0 || remaining.empty())
        return remaining;

    // A job waiting on its queue's or its user's limit is not planned for: it holds
    // no reservation and is not a backfill candidate.
    std::deque<int> plannable_storage;
    const std::deque<int>* plannable = &remaining;
    std::unordered_set<int> backfilled;
    auto leave_out_the_held = [&] {
        plannable_storage.clear();
        for (int job_id : remaining)
            if (!backfilled.count(job_id) && !s.held_by_limit(job_id)) plannable_storage.push_back(job_id);
        plannable = &plannable_storage;
    };
    if (s.has_limits()) leave_out_the_held();

    // The starts of one plan can bring a user to a limit. What it gave to that
    // user's other jobs is then free again, and is planned once more.
    for (bool again = true; again;) {
        again = false;
        if (s.has_placement() && !count_planning_is_exact(s, *plannable)) {
            for (const PlannedStart& plan : placement_backfill_candidates(
                    s, *plannable, current_time, config.backfill_mode, config.backfill_depth, config.requested_times)) {
                if (s.try_start_job_on(plan.job_id, plan.allocation, current_time, true)) {
                    backfilled.insert(plan.job_id);
                    backfill_started++;
                } else if (s.exact_planning() && s.has_limits() && s.held_by_limit(plan.job_id)) {
                    again = true;
                    break;                               // the rest was planned around it
                }
            }
        } else {
            for (int job_id : legacy_backfill_candidates(
                    s, *plannable, current_time, s.mode(), config.backfill_mode, config.requested_times)) {
                if (s.try_start_job(job_id, current_time, true)) {
                    backfilled.insert(job_id);
                    backfill_started++;
                } else if (s.exact_planning() && s.has_limits() && s.held_by_limit(job_id)) {
                    again = true;
                    break;                               // the rest was planned around it
                }
            }
        }
        if (again) leave_out_the_held();
    }

    if (backfilled.empty())
        return remaining;

    std::deque<int> filtered;
    for (int job_id : remaining) {
        if (!backfilled.count(job_id))
            filtered.push_back(job_id);
    }
    return filtered;
}

void install_legacy_scheduling_callback(Simulator& sim,
                                        SchedulerPolicy* policy,
                                        const LegacyDispatchConfig& config,
                                        int* cycle_primary_started,
                                        int* cycle_backfill_started) {
    sim.set_scheduling_callback([policy, config, cycle_primary_started, cycle_backfill_started](Simulator& s, SimTime t) {
        int primary_started = 0;
        int backfill_started = 0;

        std::deque<int> remaining = dispatch_ordered_jobs(
            s,
            policy,
            t,
            primary_started,
            backfill_started
        );

        if (config.start_all_that_fit) {
            std::deque<int> waiting;
            for (int job_id : remaining) {
                if (s.try_start_job(job_id, t, true)) backfill_started++;
                else                                  waiting.push_back(job_id);
            }
            remaining = std::move(waiting);
        } else {
            remaining = backfill_remaining_jobs(s, std::move(remaining), t, config, backfill_started);
        }

        if (cycle_primary_started)
            *cycle_primary_started = primary_started;
        if (cycle_backfill_started)
            *cycle_backfill_started = backfill_started;

        s.sort_job_queue(remaining);
    });
}
