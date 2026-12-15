#include "placement_backfill.h"

#include <algorithm>
#include <limits>
#include <map>

#include "legacy_dispatch.h"
#include "power_budget.h"
#include "reservation_timeline.h"

using namespace reservation_timeline;

namespace {

// ── Per-node view arithmetic ──────────────────────────────────────────────────

int view_procs(const std::vector<Resources>& view) {
    int procs = 0;
    for (const auto& r : view) procs += r.procs;
    return procs;
}

// Remove an allocation from a view. A share can exceed what the view shows on a
// node only when it was planned on capacity that is not really free yet; clamp.
void take(std::vector<Resources>& view, const Allocation& a) {
    for (const NodeShare& s : a) {
        Resources& r = view[static_cast<std::size_t>(s.node)];
        r.procs     = std::max(0, r.procs - s.res.procs);
        r.memory_mb = std::max(0L, r.memory_mb - s.res.memory_mb);
        r.gpus      = std::max(0, r.gpus - s.res.gpus);
    }
}

bool node_online(const Simulator& s, int node) {
    return s.nodes()[static_cast<std::size_t>(node)].state == NodeState::Online;
}

// A running job and when the scheduler expects its nodes back. `returning`
// marks nodes coming back from maintenance instead (or, with an empty
// allocation, just a time at which a node window starts or ends).
struct Release {
    SimTime           time;
    const Allocation* allocation;
    bool              returning = false;
};

// The partition that every job of a pool is confined to; -1 if there is none.
// A pool's plan then looks at that partition only, so its counts of free procs
// mean something and jobs that cannot fit are passed over without node work.
int partition_of_pool(const Simulator& s, const std::deque<int>& queue) {
    int partition = -1;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const int q = s.job_queue(queue[i]);
        const int p = q >= 0 ? s.system()->queues[static_cast<std::size_t>(q)].partition : -1;
        if (p < 0 || (i > 0 && p != partition)) return -1;
        partition = p;
    }
    return partition;
}

bool in_partition(const Simulator& s, int node, int partition) {
    return partition < 0 || s.system()->nodes[static_cast<std::size_t>(node)].partition == partition;
}

void keep_partition(const Simulator& s, std::vector<Resources>& view, int partition) {
    if (partition < 0) return;
    for (std::size_t i = 0; i < view.size(); ++i)
        if (s.system()->nodes[i].partition != partition) view[i] = Resources{};
}

bool restricted(const Simulator& s, const SimJob& job, SimTime start, int partition) {
    return partition < 0 ? s.restricts_nodes(job, start) : s.restricts_nodes_within_partition(job, start);
}

// `view` narrowed to the nodes `job` may use if it starts at `start` (its
// queue's partition or reservation, minus announced windows). Returns `view`
// itself when nothing is ruled out; otherwise the result lives in `masked`.
const std::vector<Resources>& eligible(const Simulator& s, const std::vector<Resources>& view,
                                       const SimJob& job, SimTime start,
                                       std::vector<Resources>& masked, int partition) {
    if (!restricted(s, job, start, partition)) return view;
    masked = view;
    s.mask_ineligible(job, start, masked);
    return masked;
}

// Running jobs by expected end. A job already past its expected end has no
// known release time and is left out — its nodes stay busy in every view —
// exactly as the legacy timeline treats it.
std::vector<Release> expected_releases(const Simulator& s, SimTime now) {
    std::vector<Release> out;
    out.reserve(s.running_jobs().size());
    for (int jid : s.running_jobs()) {
        const SimTime end = s.get_job_end_time(jid);
        const Allocation* a = s.job_allocation(jid);
        if (end < now || !a) continue;
        out.push_back(Release{end, a});
    }
    return out;
}

// Node-window times the plan must look at, as releases: nodes back from
// maintenance, and the start and end of every known window (a job may only
// become placeable then). The allocations live in `storage`.
void add_window_releases(const Simulator& s, SimTime now, std::vector<Release>& out,
                         std::deque<Allocation>& storage) {
    static const Allocation nothing;
    std::map<SimTime, Allocation> back;
    for (const Simulator::NodeReturn& r : s.known_node_returns())
        if (r.time > now)
            back[r.time].push_back(
                NodeShare{r.node, s.system()->nodes[static_cast<std::size_t>(r.node)].total});
    for (SimTime t : s.known_window_times(now)) {
        auto it = back.find(t);
        if (it == back.end()) { out.push_back(Release{t, &nothing, true}); continue; }
        storage.push_back(std::move(it->second));
        out.push_back(Release{t, &storage.back(), true});
    }
}

std::vector<Release> sorted(std::vector<Release> out) {
    std::stable_sort(out.begin(), out.end(),
                     [](const Release& a, const Release& b) { return a.time < b.time; });
    return out;
}

// Return a finished job's shares to `view`; returns the procs that came back.
int give_online(const Simulator& s, std::vector<Resources>& view, const Release& r, int partition) {
    int procs = 0;
    for (const NodeShare& share : *r.allocation) {
        if (!in_partition(s, share.node, partition)) continue;
        if (!r.returning && !node_online(s, share.node)) continue;
        view[static_cast<std::size_t>(share.node)] += share.res;
        procs += share.res.procs;
    }
    return procs;
}

// Procs in the longest stretch of free whole nodes, and in the longest of those that hold
// one of these nodes. What a single job can take of them is never more, whatever else it asks for.
bool is_free(const SystemModel& sys, const std::vector<Resources>& view, std::size_t i) {
    return view[i].procs > 0 && view[i].procs == sys.nodes[i].total.procs;
}
int longest_run(const SystemModel& sys, const std::vector<Resources>& view) {
    int best = 0, here = 0;
    for (std::size_t i = 0; i < view.size(); ++i) {
        here = is_free(sys, view, i) ? here + view[i].procs : 0;
        best = std::max(best, here);
    }
    return best;
}
int longest_run_at(const SystemModel& sys, const std::vector<Resources>& view, const Allocation& nodes) {
    int best = 0;
    std::size_t done = 0;                                // everything before it has been looked at
    for (const NodeShare& share : nodes) {
        std::size_t i = static_cast<std::size_t>(share.node);
        if (i < done || !is_free(sys, view, i)) continue;
        while (i > 0 && is_free(sys, view, i - 1)) --i;
        int here = 0;
        for (; i < view.size() && is_free(sys, view, i); ++i) here += view[i].procs;
        best = std::max(best, here);
        done = i;
    }
    return best;
}

// ── EASY ──────────────────────────────────────────────────────────────────────
//
// Until the head starts nothing new is reserved in the future, so capacity only
// ever comes back. Two snapshots therefore describe everything:
//   now_view    — what is free from this instant on;
//   shadow_view — what is free at the head's earliest start (its shadow time).
// A candidate must fit in now_view, and, if it would still be running at the
// shadow time, must leave the head a placement in shadow_view.
//
// One wrinkle is inherited from the legacy planner on purpose: a running job
// whose expected end is exactly `now` counts as released even though its End
// event may still be in the queue behind this scheduling cycle. A candidate
// that needs such capacity is planned (later candidates see it as taken) but
// cannot start until that End fires and triggers the next cycle. `real_view`
// is what can actually be started on.
std::vector<PlannedStart> plan_easy(const Simulator& s,
                                    const std::deque<int>& remaining,
                                    SimTime now,
                                    PowerBudget& budget,
                                    bool requested_times) {
    std::vector<PlannedStart> selected;
    const SystemModel& sys   = *s.system();
    const Allocator&   alloc = *s.allocator();
    const SimMode      mode  = s.mode();

    const int partition = partition_of_pool(s, remaining);
    std::vector<Resources> real_view = s.free_view();
    keep_partition(s, real_view, partition);

    std::deque<Allocation> returning;
    std::vector<Release> all = expected_releases(s, now);
    add_window_releases(s, now, all, returning);
    const std::vector<Release> releases = sorted(std::move(all));
    std::size_t next_release = 0;
    std::vector<Resources> masked;   // scratch for eligible()

    std::vector<Resources> now_view = real_view;
    for (; next_release < releases.size() && releases[next_release].time <= now; ++next_release)
        give_online(s, now_view, releases[next_release], partition);
    int now_procs = view_procs(now_view);

    // Head: walk forward through the expected releases to its earliest start.
    const SimJob& head = s.get_job(remaining.front());
    std::vector<Resources> shadow_view = now_view;
    int        shadow_procs = now_procs;
    SimTime    shadow       = now;
    bool       has_shadow   = false;
    Allocation head_plan;

    // Power: inactive unless the simulator has a cap. The head's watts are
    // reserved from its shadow time, so a backfilled job must leave them free.
    const SimTime boot = s.boot_margin();
    const SimTime head_duration = legacy_reservation_duration(head, mode, requested_times) + boot;
    PowerBudget::Demand head_demand;
    // Nodes only come back here, so a stretch long enough can only appear where some just did.
    const bool one_piece = alloc.one_piece() && sys.allocation == AllocationMode::Exclusive;
    bool       long_enough = !one_piece || longest_run(sys, shadow_view) >= head.requested.procs;
    while (true) {
        if (long_enough && head.requested.procs <= shadow_procs &&
            alloc.select(sys, eligible(s, shadow_view, head, shadow, masked, partition), head.requested, head_plan)) {
            head_demand = budget.for_allocation(head_plan, s.job_intensity(head.id));
            if (budget.fits(shadow, shadow + head_duration, head_demand)) {
                has_shadow = true;
                break;
            }
        }
        if (next_release >= releases.size()) break;
        shadow = releases[next_release].time;
        const std::size_t first_back = next_release;
        for (; next_release < releases.size() && releases[next_release].time == shadow; ++next_release)
            shadow_procs += give_online(s, shadow_view, releases[next_release], partition);
        for (std::size_t k = first_back; !long_enough && k < next_release; ++k)
            long_enough = longest_run_at(sys, shadow_view, *releases[k].allocation) >= head.requested.procs;
    }

    if (has_shadow)
        budget.reserve(shadow, shadow + head_duration, head_demand);

    const SimTime maintenance_start = s.next_maintenance_start();
    std::vector<Resources> scratch;
    Allocation head_try;
    int longest_now = one_piece ? longest_run(sys, now_view) : 0;

    for (std::size_t idx = 1; idx < remaining.size(); ++idx) {
        const SimJob& job = s.get_job(remaining[idx]);
        if (job.requested.procs > now_procs || (one_piece && job.requested.procs > longest_now)) continue;

        const SimTime duration     = legacy_reservation_duration(job, mode, requested_times) + boot;
        const bool    past_shadow  = has_shadow && now + duration > shadow;
        // By count alone the head could not keep its start: skip the node work.
        if (past_shadow && shadow_procs - job.requested.procs < head.requested.procs) continue;

        if (budget.hopeless(now, now + duration, job.requested.procs, s.job_intensity(job.id), partition)) continue;

        // With `a` placed, can the head still start at its shadow time?
        auto leaves_head_room = [&](const Allocation& a) {
            if (!past_shadow) return true;
            scratch = shadow_view;
            take(scratch, a);
            if (restricted(s, head, shadow, partition)) s.mask_ineligible(head, shadow, scratch);
            if (!alloc.select(sys, scratch, head.requested, head_try)) return false;
            if (budget.active()) {   // the head's new nodes must fit the watts held for it
                const PowerBudget::Demand d = budget.for_allocation(head_try, s.job_intensity(head.id));
                if (d.run > head_demand.run + 1e-6 || d.wake > head_demand.wake + 1e-6) return false;
            }
            head_plan = head_try;
            return true;
        };
        // A placement in `view`: the allocator's own choice if that leaves the
        // head room, otherwise its choice among nodes outside the head's plan.
        auto place_in = [&](const std::vector<Resources>& view, Allocation& out) {
            if (alloc.select(sys, eligible(s, view, job, now, masked, partition), job.requested, out) &&
                leaves_head_room(out))
                return true;
            if (!past_shadow) return false;
            scratch = view;
            take(scratch, head_plan);
            if (restricted(s, job, now, partition)) s.mask_ineligible(job, now, scratch);
            return alloc.select(sys, scratch, job.requested, out);
        };

        Allocation chosen;
        const bool held_by_maintenance = now + s.job_walltime_for(job.id) > maintenance_start;
        const bool startable = !held_by_maintenance && place_in(real_view, chosen);
        if (!startable && !place_in(now_view, chosen))
            continue;
        const PowerBudget::Demand demand = budget.for_allocation(chosen, s.job_intensity(job.id));
        if (!budget.fits(now, now + duration, demand))
            continue;
        budget.reserve(now, now + duration, demand);

        take(now_view, chosen);
        now_procs -= allocation_procs(chosen);
        if (one_piece) longest_now = longest_run(sys, now_view);
        if (past_shadow) {
            take(shadow_view, chosen);
            shadow_procs -= allocation_procs(chosen);
        }
        if (startable) {
            take(real_view, chosen);
            selected.push_back(PlannedStart{job.id, std::move(chosen)});
        }
    }
    return selected;
}

// ── Conservative ──────────────────────────────────────────────────────────────

// What every node is committed to over time: running jobs until their expected
// end, plus the reservations made so far in this planning pass.
class NodeProfile {
public:
    NodeProfile(const Simulator& s, SimTime now, int partition)
        : whole_nodes_(s.system()->allocation == AllocationMode::Exclusive),
          held_until_(s.nodes().size(), -std::numeric_limits<SimTime>::infinity()),
          busy_(s.nodes().size()),
          reserved_(s.nodes().size(), 0),
          now_(now)
    {
        const auto& nodes = s.nodes();
        base_.resize(nodes.size());
        // A node down for maintenance counts as there: the jobs that overlap
        // its window are kept off it by Simulator::mask_ineligible.
        for (std::size_t i = 0; i < nodes.size(); ++i)
            base_[i] = in_partition(s, static_cast<int>(i), partition) &&
                       (nodes[i].state == NodeState::Online ||
                        s.node_down_until_known_time(static_cast<int>(i)))
                ? nodes[i].total : Resources{};

        const SimTime forever = std::numeric_limits<SimTime>::infinity();
        for (int jid : s.running_jobs()) {
            const Allocation* a = s.job_allocation(jid);
            if (!a) continue;
            SimTime end = s.get_job_end_time(jid);
            if (end < now) end = forever;   // overdue: no known release
            if (end <= now) continue;       // due back this instant
            for (const NodeShare& share : *a) {
                const auto node = static_cast<std::size_t>(share.node);
                if (whole_nodes_) held_until_[node] = std::max(held_until_[node], end);
                else              busy_[node].push_back(Busy{-forever, end, share.res});
            }
        }
        if (whole_nodes_)
            for (std::size_t i = 0; i < base_.size(); ++i)
                if (held_until_[i] <= now && base_[i].procs > 0) idle_.push_back(static_cast<int>(i));
    }

    // Whether nodes that stay free throughout [start, end) hold this many procs at
    // all. Cheaper than view() and a placement, and most tries end here. On shared
    // nodes it always says yes.
    bool may_hold(SimTime start, SimTime end, int procs) const {
        if (!whole_nodes_) return true;
        int found = 0;
        auto counts = [&](std::size_t i) {
            if (reserved_[i])
                for (const Busy& b : busy_[i])
                    if (b.start < end && b.end > start) return;
            found += base_[i].procs;
        };
        if (start <= now_) {         // most jobs are only tried now, on the few nodes that are idle
            for (const int i : idle_) {
                counts(static_cast<std::size_t>(i));
                if (found >= procs) return true;
            }
            return false;
        }
        for (std::size_t i = 0; i < base_.size(); ++i) {
            if (held_until_[i] > start || base_[i].procs <= 0) continue;
            counts(i);
            if (found >= procs) return true;
        }
        return false;
    }

    // Per node, what stays free throughout [start, end).
    void view(SimTime start, SimTime end, std::vector<Resources>& out) const {
        out.resize(base_.size());
        if (whole_nodes_) {   // a job has all of a node: it is free, or it is not
            for (std::size_t i = 0; i < base_.size(); ++i) {
                bool free = held_until_[i] <= start;
                if (free && reserved_[i])
                    for (const Busy& b : busy_[i])
                        if (b.start < end && b.end > start) { free = false; break; }
                out[i] = free ? base_[i] : Resources{};
            }
            return;
        }
        for (std::size_t i = 0; i < base_.size(); ++i) {
            const auto& busy = busy_[i];
            if (busy.empty()) { out[i] = base_[i]; continue; }

            // Peak concurrent use within the window, per dimension. The peak of
            // a step function is reached where some interval begins.
            overlapping_.clear();
            for (const Busy& b : busy)
                if (b.start < end && b.end > start) overlapping_.push_back(&b);

            Resources peak;
            if (overlapping_.size() == 1) {
                peak = overlapping_.front()->res;
            } else {
                for (const Busy* a : overlapping_) {
                    const SimTime at = std::max(a->start, start);
                    Resources use;
                    for (const Busy* b : overlapping_)
                        if (b->start <= at && b->end > at) use += b->res;
                    peak.procs     = std::max(peak.procs, use.procs);
                    peak.memory_mb = std::max(peak.memory_mb, use.memory_mb);
                    peak.gpus      = std::max(peak.gpus, use.gpus);
                }
            }
            out[i].procs     = std::max(0, base_[i].procs - peak.procs);
            out[i].memory_mb = std::max(0L, base_[i].memory_mb - peak.memory_mb);
            out[i].gpus      = std::max(0, base_[i].gpus - peak.gpus);
        }
    }

    void reserve(const Allocation& a, SimTime start, SimTime end) {
        for (const NodeShare& share : a) {
            busy_[static_cast<std::size_t>(share.node)].push_back(Busy{start, end, share.res});
            reserved_[static_cast<std::size_t>(share.node)] = 1;
        }
    }

private:
    struct Busy {
        SimTime   start;
        SimTime   end;
        Resources res;
    };
    const bool                        whole_nodes_;
    std::vector<SimTime>              held_until_;   // whole nodes: the end of the job that is on it
    std::vector<Resources>            base_;
    std::vector<std::vector<Busy>>    busy_;         // reservations; on shared nodes running jobs too
    std::vector<char>                 reserved_;     // whether there are any: most nodes have none
    const SimTime                     now_;
    std::vector<int>                  idle_;         // whole nodes: those free now
    mutable std::vector<const Busy*>  overlapping_;   // scratch for view()
};

// Whether any free nodes of the partition will do for every job of the queue: then
// free procs can be counted, and a plan holds whichever nodes are free when the
// time comes. The same question as count_planning_is_exact (legacy_dispatch.cpp)
// asks of a whole machine.
bool nodes_are_alike(const Simulator& s, const std::deque<int>& queue, SimTime now, int partition) {
    const SystemModel& sys = *s.system();
    if (!s.exact_planning() || sys.allocation != AllocationMode::Exclusive || sys.uniform_node_procs <= 0 ||
        !s.allocator()->any_free_nodes_work() || s.power_capped() ||
        !s.known_window_times(now).empty() || !s.known_node_returns().empty())
        return false;
    long memory = -1, gpus = -1;                     // the least that one of its nodes has
    for (const auto& n : sys.nodes) {
        if (partition >= 0 && n.partition != partition) continue;
        if (memory < 0 || n.total.memory_mb < memory) memory = n.total.memory_mb;
        if (gpus < 0 || n.total.gpus < gpus) gpus = n.total.gpus;
    }
    for (int id : queue) {
        const SimJob& job = s.get_job(id);
        const long count = (job.requested.procs + sys.uniform_node_procs - 1) / sys.uniform_node_procs;
        if (restricted(s, job, now, partition)) return false;
        if (sys.tracks_memory && (job.mem_per_node_mb > memory || job.requested.memory_mb > count * memory)) return false;
        if (sys.tracks_gpus && job.requested.gpus > count * gpus) return false;
    }
    return true;
}

std::vector<PlannedStart> plan_conservative(const Simulator& s,
                                            const std::deque<int>& remaining,
                                            SimTime now,
                                            std::size_t reservation_depth,
                                            PowerBudget& budget,
                                            bool requested_times) {
    std::vector<PlannedStart> selected;
    const SystemModel& sys   = *s.system();
    const Allocator&   alloc = *s.allocator();
    const SimMode      mode  = s.mode();

    const std::vector<Release> releases = sorted(expected_releases(s, now));
    const int partition = partition_of_pool(s, remaining);
    NodeProfile profile(s, now, partition);

    // Free-proc counts over time: a cheap filter so the per-node check only
    // runs at times where the job at least fits by count.
    std::vector<Resources> view;
    profile.view(now, now + 1, view);   // nothing reserved yet: this is "from now on"
    std::vector<ReservationPoint> counts;
    int free_procs = view_procs(view);
    counts.push_back({now, free_procs});
    for (std::size_t i = 0; i < releases.size();) {
        const SimTime time = releases[i].time;
        if (time <= now) { ++i; continue; }
        while (i < releases.size() && releases[i].time == time) {
            for (const NodeShare& share : *releases[i].allocation)
                if (node_online(s, share.node) && in_partition(s, share.node, partition))
                    free_procs += share.res.procs;
            ++i;
        }
        counts.push_back({time, free_procs});
    }
    for (SimTime t : s.known_window_times(now))   // a job may only become placeable then
        ensure_timepoint(counts, t);

    const SimTime boot = s.boot_margin();

    Allocation chosen;
    if (nodes_are_alike(s, remaining, now, partition)) {
        // Every job gets its place, by count; nodes are only picked for those that start.
        profile.view(now, now + 1, view);
        for (std::size_t idx = 0; idx < remaining.size(); ++idx) {
            const SimJob& job      = s.get_job(remaining[idx]);
            const SimTime duration = legacy_reservation_duration(job, mode, requested_times) + boot;
            const int     procs    = job.requested.procs;
            for (std::size_t i = 0; i < counts.size(); ++i) {
                const SimTime start = counts[i].time;
                if (counts[i].free_procs < procs) continue;
                if (!can_fit_interval(counts, start, start + duration, procs)) continue;
                if (idx > 0 && start == now) {
                    if (!alloc.select(sys, view, job.requested, chosen)) continue;
                    take(view, chosen);
                    selected.push_back(PlannedStart{job.id, chosen});
                }
                reserve_interval(counts, start, start + duration, procs);
                break;
            }
        }
        return selected;
    }
    for (std::size_t idx = 0; idx < remaining.size(); ++idx) {
        const SimJob& job      = s.get_job(remaining[idx]);
        const SimTime duration = legacy_reservation_duration(job, mode, requested_times) + boot;
        const int     procs    = job.requested.procs;
        // Past the reservation depth a job is only tried at `now` (counts[0]).
        const std::size_t last_start = idx < reservation_depth ? counts.size() : 1;

        for (std::size_t i = 0; i < last_start && i < counts.size(); ++i) {
            const SimTime start = counts[i].time;
            if (counts[i].free_procs < procs) continue;
            if (!can_fit_interval(counts, start, start + duration, procs)) continue;

            if (budget.hopeless(start, start + duration, procs, s.job_intensity(job.id), partition)) continue;

            if (!profile.may_hold(start, start + duration, procs)) continue;
            profile.view(start, start + duration, view);
            if (restricted(s, job, start, partition)) s.mask_ineligible(job, start, view);
            if (!alloc.select(sys, view, job.requested, chosen)) continue;
            const PowerBudget::Demand demand = budget.for_allocation(chosen, s.job_intensity(job.id));
            if (!budget.fits(start, start + duration, demand)) continue;

            profile.reserve(chosen, start, start + duration);
            budget.reserve(start, start + duration, demand);
            reserve_interval(counts, start, start + duration, allocation_procs(chosen));
            if (idx > 0 && start == now)
                selected.push_back(PlannedStart{job.id, chosen});
            break;
        }
    }
    return selected;
}

}  // namespace

std::vector<PlannedStart> placement_backfill_candidates(const Simulator& s,
                                                        const std::deque<int>& remaining,
                                                        SimTime current_time,
                                                        int backfill_mode,
                                                        int reservation_depth,
                                                        bool requested_times) {
    if (!s.has_placement() || remaining.size() <= 1 || backfill_mode <= 0)
        return {};
    const std::size_t depth =
        static_cast<std::size_t>(reservation_depth > 0 ? reservation_depth : s.exact_planning() && s.system()->node_count() <= kSmallMachine ? kExactReservationDepth : kDefaultReservationDepth);

    PowerBudget budget(s, current_time);   // shared: every pool draws on the same watts
    auto plan = [&](const std::deque<int>& queue) {
        if (queue.size() <= 1) return std::vector<PlannedStart>{};
        return backfill_mode == 1 ? plan_easy(s, queue, current_time, budget, requested_times)
                                  : plan_conservative(s, queue, current_time, depth, budget, requested_times);
    };
    if (!s.has_pools())
        return plan(remaining);

    // Separate node pools never compete for nodes, so each gets its own plan,
    // with its own head job to protect.
    std::vector<int> order;                  // pools by first appearance in the queue
    std::map<int, std::deque<int>> by_pool;
    for (int job_id : remaining) {
        const int pool = s.job_pool(job_id);
        if (by_pool.find(pool) == by_pool.end()) order.push_back(pool);
        by_pool[pool].push_back(job_id);
    }
    std::vector<PlannedStart> selected;
    for (int pool : order)
        for (PlannedStart& p : plan(by_pool[pool]))
            selected.push_back(std::move(p));
    return selected;
}
