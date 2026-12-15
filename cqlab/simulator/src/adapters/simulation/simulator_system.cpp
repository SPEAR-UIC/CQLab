// Simulator — the "fuller system" pieces that sit on top of placement:
// queues (partitions, limits, priority), node windows (failures, maintenance,
// reservations), requeueing and preemption. None of this runs unless the
// system describes queues or the run adds node windows.

#include "simulator.h"

#include <algorithm>
#include <limits>

namespace {

// Do a job's nodes (ascending) and a window's nodes (ascending) overlap?
bool touches(const Allocation& allocation, const std::vector<int>& nodes) {
    std::size_t a = 0, b = 0;
    while (a < allocation.size() && b < nodes.size()) {
        if (allocation[a].node == nodes[b]) return true;
        if (allocation[a].node < nodes[b]) ++a; else ++b;
    }
    return false;
}

bool has_node(const std::vector<int>& nodes, int node) {
    return std::binary_search(nodes.begin(), nodes.end(), node);
}

}  // namespace

// ── Queues ────────────────────────────────────────────────────────────────────

int Simulator::job_queue(int job_id) const {
    if (!system_ || system_->queues.empty()) return -1;
    auto it = jobs_->find(job_id);
    return it != jobs_->end() ? system_->queue_for(it->second) : -1;
}

bool Simulator::has_pools() const {
    if (!system_ || system_->queues.empty()) return false;
    if (system_->queues_use_partitions) return true;
    for (const auto& r : queue_reservations_)
        if (!r.empty()) return true;
    return false;
}

// Pool ids: one per partition, then one per reservation-bound queue.
int Simulator::job_pool(int job_id) const {
    const int q = job_queue(job_id);
    if (q < 0) return 0;
    if (!queue_reservations_[static_cast<std::size_t>(q)].empty())
        return static_cast<int>(system_->partitions.size()) + q;
    const int partition = system_->queues[static_cast<std::size_t>(q)].partition;
    return partition >= 0 ? partition : 0;
}

bool Simulator::queue_is_full(int job_id) const {
    const int q = job_queue(job_id);
    if (q < 0) return false;
    const int limit = system_->queues[static_cast<std::size_t>(q)].max_running;
    return limit > 0 && queue_running_[static_cast<std::size_t>(q)] >= limit;
}

// Why a job can never run here; nullptr if it can.
const char* Simulator::why_rejected(const SimJob& job) const {
    if (!fits_power_cap(job)) return "power_cap";
    if (!fits_empty_machine(job)) return "too_large";
    if (system_->queues.empty()) return nullptr;

    const int q = system_->queue_for(job);
    const SystemModel::Queue& queue = system_->queues[static_cast<std::size_t>(q)];
    const int procs = job.requested.procs;
    if (!queue.admits(job)) return "queue_limit";

    const auto& reservations = queue_reservations_[static_cast<std::size_t>(q)];
    if (!reservations.empty()) {
        // It runs only inside one of its reservations: one must be big enough
        // and still have room for the whole run.
        const SimTime walltime = job_walltime_for(job.id);
        for (int idx : reservations) {
            const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
            int capacity = 0;
            for (int n : w.nodes) capacity += system_->nodes[static_cast<std::size_t>(n)].total.procs;
            if (procs <= capacity && std::max(current_time_, w.start) + walltime <= w.end)
                return nullptr;
        }
        return "too_large";
    }
    const int capacity = queue.partition >= 0
        ? system_->partition_procs[static_cast<std::size_t>(queue.partition)]
        : system_->total_procs();
    return procs > capacity ? "too_large" : nullptr;
}

// Could the job run with the whole machine to itself? (Its queue's partition,
// if it has one, is checked by the caller's capacity test.)
bool Simulator::fits_empty_machine(const SimJob& job) const {
    const Resources& req = job.requested;
    if (req.procs > system_->total_procs()) return false;
    const bool special = memory_restricts(job) || (system_->tracks_gpus && req.gpus > 0) ||
                         (system_->tracks_memory && req.memory_mb > 0);
    if (!special) return true;
    const int q = system_->queue_for(job);
    const int partition = q >= 0 ? system_->queues[static_cast<std::size_t>(q)].partition : -1;
    const std::array<long, 5> key{req.procs, req.gpus, req.memory_mb, job.mem_per_node_mb, partition};
    if (const auto it = fits_empty_.find(key); it != fits_empty_.end()) return it->second;
    std::vector<Resources> empty;
    empty.reserve(system_->nodes.size());
    for (const SystemModel::Node& n : system_->nodes) {
        const bool usable = (partition < 0 || n.partition == partition) &&
                            (job.mem_per_node_mb <= 0 || !system_->tracks_memory ||
                             n.total.memory_mb >= job.mem_per_node_mb);
        empty.push_back(usable ? n.total : Resources{});
    }
    Allocation unused;
    return fits_empty_[key] = allocator_->select(*system_, empty, req, unused);
}

// ── Node windows ──────────────────────────────────────────────────────────────

void Simulator::add_node_windows(std::vector<NodeWindow> windows) {
    if (windows.empty()) return;
    if (!system_)
        throw std::logic_error("Simulator::add_node_windows: placement must be set first");
    if (windows_)
        throw std::logic_error("Simulator::add_node_windows: windows were already added");

    for (NodeWindow& w : windows) {
        std::sort(w.nodes.begin(), w.nodes.end());
        w.nodes.erase(std::unique(w.nodes.begin(), w.nodes.end()), w.nodes.end());
        if (w.nodes.empty() || w.nodes.front() < 0 || w.nodes.back() >= system_->node_count())
            throw std::invalid_argument("node window '" + w.name + "': node ids out of range");
        if (!(w.end > w.start))
            throw std::invalid_argument("node window '" + w.name + "': it must end after it starts");
        if (w.kind == NodeWindow::Kind::Reservation) {
            if (w.queue >= static_cast<int>(system_->queues.size()))
                throw std::invalid_argument("node window '" + w.name + "': unknown queue");
        } else {
            w.queue = -1;
        }
        if (w.kind == NodeWindow::Kind::Failure || w.notice > w.start) w.notice = w.start;
    }

    window_active_.assign(windows.size(), 0);
    down_count_.assign(nodes_.size(), 0);
    failed_count_.assign(nodes_.size(), 0);
    for (int i = 0; i < static_cast<int>(windows.size()); ++i) {
        const NodeWindow& w = windows[static_cast<std::size_t>(i)];
        if (w.kind == NodeWindow::Kind::Reservation && w.queue >= 0)
            queue_reservations_[static_cast<std::size_t>(w.queue)].push_back(i);
        if (w.kind != NodeWindow::Kind::Failure) {
            push_event({EventType::NodeWindowNotice, w.notice, i});
            ++window_events_left_;
        }
        push_event({EventType::NodeWindowStart, w.start, i});
        push_event({EventType::NodeWindowEnd,   w.end,   i});
        window_events_left_ += 2;
    }
    windows_ = std::make_shared<const std::vector<NodeWindow>>(std::move(windows));
}

const std::vector<NodeWindow>& Simulator::node_windows() const {
    static const std::vector<NodeWindow> none;
    return windows_ ? *windows_ : none;
}

bool Simulator::only_node_windows_left() const {
    return windows_ && running_jobs_.empty() && job_queue_.empty() &&
           event_queue_.size() == window_events_left_ + (signal_step_pending_ ? 1 : 0);
}

bool Simulator::has_node_restrictions() const {
    return has_pools() || !known_windows_.empty();
}

bool Simulator::node_down_until_known_time(int node) const {
    return !down_count_.empty() && down_count_[static_cast<std::size_t>(node)] > 0 &&
           failed_count_[static_cast<std::size_t>(node)] == 0;
}

std::vector<Simulator::NodeReturn> Simulator::known_node_returns() const {
    std::vector<NodeReturn> out;
    for (int idx : known_windows_) {
        const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
        if (!window_active_[static_cast<std::size_t>(idx)] || !w.takes_nodes_down()) continue;
        for (int n : w.nodes)   // a node under two windows returns when it is really back
            if (down_count_[static_cast<std::size_t>(n)] == 1) out.push_back(NodeReturn{w.end, n});
    }
    return out;
}

std::vector<SimTime> Simulator::known_window_times(SimTime now) const {
    std::vector<SimTime> out;
    for (int idx : known_windows_) {
        const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
        if (w.start > now) out.push_back(w.start);
        if (w.end > now)   out.push_back(w.end);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// A node is Offline while a failure holds it, else in Maintenance while a
// maintenance window does, else Online.
void Simulator::set_window_node_state(int node) {
    const std::size_t n = static_cast<std::size_t>(node);
    nodes_[n].state = failed_count_[n] > 0 ? NodeState::Offline
                    : down_count_[n]   > 0 ? NodeState::Maintenance
                                           : NodeState::Online;
    sync_placement_cache(node);
}

bool Simulator::restricts_nodes(const SimJob& job, SimTime start) const {
    if (!system_) return false;
    const int q = system_->queue_for(job);
    if (q >= 0 && system_->queues[static_cast<std::size_t>(q)].partition >= 0) return true;
    return restricts_nodes_within_partition(job, start);
}

bool Simulator::restricts_nodes_within_partition(const SimJob& job, SimTime start) const {
    if (!system_) return false;
    if (memory_restricts(job)) return true;
    const int q = system_->queue_for(job);
    if (q >= 0 && !queue_reservations_[static_cast<std::size_t>(q)].empty()) return true;
    if (known_windows_.empty()) return false;
    const SimTime end = start + job_walltime_for(job.id);
    for (int idx : known_windows_) {
        const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
        if (start < w.end && end > w.start) return true;
    }
    return false;
}

void Simulator::mask_ineligible(const SimJob& job, SimTime start, std::vector<Resources>& view) const {
    if (memory_restricts(job)) {
        // Whole nodes need enough memory; on shared ones it must be free.
        const bool whole = system_->allocation == AllocationMode::Exclusive;
        for (std::size_t i = 0; i < view.size(); ++i)
            if ((whole ? system_->nodes[i].total.memory_mb : view[i].memory_mb) < job.mem_per_node_mb)
                view[i] = Resources{};
    }
    const int     q   = system_->queue_for(job);
    const SimTime end = start + job_walltime_for(job.id);

    const bool reserved_queue = q >= 0 && !queue_reservations_[static_cast<std::size_t>(q)].empty();
    if (reserved_queue) {
        // Only the nodes of a reservation of its own that holds the whole run.
        allowed_scratch_.assign(view.size(), 0);
        for (int idx : queue_reservations_[static_cast<std::size_t>(q)]) {
            const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
            if (start >= w.start && end <= w.end)
                for (int n : w.nodes) allowed_scratch_[static_cast<std::size_t>(n)] = 1;
        }
        for (std::size_t i = 0; i < view.size(); ++i)
            if (!allowed_scratch_[i]) view[i] = Resources{};
    } else if (q >= 0 && system_->queues[static_cast<std::size_t>(q)].partition >= 0) {
        const int partition = system_->queues[static_cast<std::size_t>(q)].partition;
        for (std::size_t i = 0; i < view.size(); ++i)
            if (system_->nodes[i].partition != partition) view[i] = Resources{};
    }

    // Nodes an announced maintenance or someone else's reservation needs
    // before this job would be done.
    for (int idx : known_windows_) {
        const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
        if (reserved_queue && w.kind == NodeWindow::Kind::Reservation && w.queue == q) continue;
        if (start < w.end && end > w.start)
            for (int n : w.nodes) view[static_cast<std::size_t>(n)] = Resources{};
    }
}

bool Simulator::node_eligible(const SimJob& job, SimTime start, int node) const {
    if (memory_restricts(job) &&
        (system_->allocation == AllocationMode::Exclusive
             ? system_->nodes[static_cast<std::size_t>(node)].total.memory_mb
             : free_view_[static_cast<std::size_t>(node)].memory_mb) < job.mem_per_node_mb)
        return false;
    const int     q   = system_->queue_for(job);
    const SimTime end = start + job_walltime_for(job.id);

    const bool reserved_queue = q >= 0 && !queue_reservations_[static_cast<std::size_t>(q)].empty();
    if (reserved_queue) {
        bool inside = false;
        for (int idx : queue_reservations_[static_cast<std::size_t>(q)]) {
            const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
            if (start >= w.start && end <= w.end && has_node(w.nodes, node)) inside = true;
        }
        if (!inside) return false;
    } else if (q >= 0 && system_->queues[static_cast<std::size_t>(q)].partition >= 0) {
        if (system_->nodes[static_cast<std::size_t>(node)].partition !=
            system_->queues[static_cast<std::size_t>(q)].partition)
            return false;
    }
    for (int idx : known_windows_) {
        const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
        if (reserved_queue && w.kind == NodeWindow::Kind::Reservation && w.queue == q) continue;
        if (start < w.end && end > w.start && has_node(w.nodes, node)) return false;
    }
    return true;
}

// free_view_ narrowed to the nodes `job` may use; null if those hold too few procs.
const std::vector<Resources>* Simulator::eligible_view(const SimJob& job, SimTime start) {
    if (!restricts_nodes(job, start)) return &free_view_;
    eligible_view_ = free_view_;
    mask_ineligible(job, start, eligible_view_);
    long procs = 0;
    for (const Resources& r : eligible_view_) procs += r.procs;
    return procs >= job.requested.procs ? &eligible_view_ : nullptr;
}

void Simulator::handle_window_notice(const Event& e) {
    known_windows_.push_back(e.job_id);
}

void Simulator::handle_window_start(const Event& e) {
    const int idx = e.job_id;
    const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
    if (w.kind == NodeWindow::Kind::Failure && blind_to_failures_) return;
    window_active_[static_cast<std::size_t>(idx)] = 1;

    if (w.takes_nodes_down()) {
        const bool failure = w.kind == NodeWindow::Kind::Failure;
        for (int n : w.nodes) {
            ++down_count_[static_cast<std::size_t>(n)];
            if (failure) ++failed_count_[static_cast<std::size_t>(n)];
            set_window_node_state(n);
        }
        if (failure) stats_.failed_nodes += static_cast<long>(w.nodes.size());
    }

    // Whatever runs on those nodes and has no right to stay goes back to the queue.
    const RequeueReason reason =
        w.kind == NodeWindow::Kind::Failure     ? RequeueReason::Failure :
        w.kind == NodeWindow::Kind::Maintenance ? RequeueReason::Maintenance
                                                : RequeueReason::Evicted;
    std::vector<int> losers;
    for (int jid : running_jobs_) {
        if (w.kind == NodeWindow::Kind::Reservation && w.queue >= 0 && job_queue(jid) == w.queue)
            continue;
        const Allocation* a = job_allocation(jid);
        if (a && touches(*a, w.nodes)) losers.push_back(jid);
    }
    for (int jid : losers)
        requeue_job(jid, e.time, reason);

    push_event({EventType::SchedulingCycle, e.time, -1});
}

void Simulator::handle_window_end(const Event& e) {
    const int idx = e.job_id;
    const NodeWindow& w = (*windows_)[static_cast<std::size_t>(idx)];
    known_windows_.erase(std::remove(known_windows_.begin(), known_windows_.end(), idx),
                         known_windows_.end());
    if (!window_active_[static_cast<std::size_t>(idx)]) return;   // a failure a rollout never saw
    window_active_[static_cast<std::size_t>(idx)] = 0;

    if (w.takes_nodes_down()) {
        for (int n : w.nodes) {
            --down_count_[static_cast<std::size_t>(n)];
            if (w.kind == NodeWindow::Kind::Failure) --failed_count_[static_cast<std::size_t>(n)];
            set_window_node_state(n);
        }
        stats_.node_down_seconds += (w.end - w.start) * static_cast<double>(w.nodes.size());
    }
    if (w.kind == NodeWindow::Kind::Reservation && w.queue >= 0) {
        // Jobs of its queue still waiting have missed it. Unless a later
        // reservation can take them they would wait forever: turn them away.
        std::deque<int> kept;
        for (int jid : job_queue_) {
            if (job_queue(jid) == w.queue && why_rejected(jobs_->at(jid))) {
                rejected_jobs_.push_back(jid);
                rejection_reasons_.push_back("missed_reservation");
                release_followers(jid, e.time);
            } else {
                kept.push_back(jid);
            }
        }
        job_queue_.swap(kept);
    }
    push_event({EventType::SchedulingCycle, e.time, -1});
}

// ── Requeue and preemption ────────────────────────────────────────────────────

const char* Simulator::requeue_reason_name(RequeueReason r) {
    switch (r) {
        case RequeueReason::Failure:     return "failure";
        case RequeueReason::Maintenance: return "maintenance";
        case RequeueReason::Evicted:     return "evicted";
        case RequeueReason::Preempted:   return "preempted";
        case RequeueReason::TimeLimit:   return "time limit";
    }
    return "unknown";
}

void Simulator::set_requeue_observer(RequeueObserverFn fn) {
    requeue_observer_ = std::move(fn);
}

// Take a running job's nodes away and put it back in the queue. It starts
// over from the beginning when it runs again.
void Simulator::requeue_job(int job_id, SimTime time, RequeueReason reason) {
    const Allocation* a = job_allocation(job_id);
    const int nodes = a ? static_cast<int>(a->size()) : 0;
    double lost = 0.0;
    if (auto st = first_start_times_.find(job_id); st != first_start_times_.end())
        lost = std::max<SimTime>(0, time - st->second) * nodes;
    ++stats_.requeues[static_cast<int>(reason)];
    stats_.lost_node_seconds += lost;
    if (requeue_observer_)
        requeue_observer_(time, job_id, reason, nodes, lost);
    first_start_times_.erase(job_id);   // the run that counts is the one that finishes
    kill_job(job_id, time);
}

bool Simulator::try_preempt_for(int job_id, SimTime current_time) {
    if (!system_ || system_->queues.empty()) return false;
    auto it = jobs_->find(job_id);
    if (it == jobs_->end()) return false;
    const SimJob& job = it->second;
    const SystemModel::Queue& queue =
        system_->queues[static_cast<std::size_t>(system_->queue_for(job))];
    if (!queue.preempts || held_by_limit(job_id)) return false;
    if (blocked_by_announced_maintenance(job_id, current_time)) return false;

    // Victims: preemptible jobs of lower-priority queues — lowest queue first,
    // then the most recently started, which loses the least work.
    struct Victim { int priority; SimTime start; int job; };
    std::vector<Victim> victims;
    for (int jid : running_jobs_) {
        const int vq = job_queue(jid);
        if (vq < 0) continue;
        const SystemModel::Queue& other = system_->queues[static_cast<std::size_t>(vq)];
        if (!other.preemptible || other.priority >= queue.priority) continue;
        victims.push_back(Victim{other.priority, job_start_time(jid), jid});
    }
    if (victims.empty()) return false;
    std::sort(victims.begin(), victims.end(), [](const Victim& a, const Victim& b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        if (a.start != b.start)       return a.start > b.start;
        return a.job < b.job;
    });
    const std::size_t kMaxVictims = 64;
    if (victims.size() > kMaxVictims) victims.resize(kMaxVictims);

    // Hand victims' nodes back one job at a time until the job has a placement.
    const bool restricted = restricts_nodes(job, current_time);
    std::vector<Resources> view = free_view_;
    std::vector<Resources> usable;
    Allocation allocation;
    std::size_t taken = 0;
    bool placed = false;
    for (; taken < victims.size() && !placed; ++taken) {
        for (const NodeShare& share : *job_allocation(victims[taken].job))
            if (nodes_[static_cast<std::size_t>(share.node)].state == NodeState::Online)
                view[static_cast<std::size_t>(share.node)] += share.res;
        usable = view;
        if (restricted) mask_ineligible(job, current_time, usable);
        placed = allocator_->select(*system_, usable, job.requested, allocation);
    }
    if (!placed) return false;

    // Only the victims whose nodes the placement actually uses have to go.
    std::vector<int> nodes;
    for (const NodeShare& share : allocation) nodes.push_back(share.node);
    std::vector<int> evict;
    for (std::size_t i = 0; i < taken; ++i)
        if (touches(*job_allocation(victims[i].job), nodes)) evict.push_back(victims[i].job);

    if (power_capped()) {
        PowerState after = *power_;
        for (int jid : evict) after.release(*job_allocation(jid), current_time, job_intensity(jid));
        const SimJob& starting = get_job(job_id);
        const SimTime duration = longest_run(starting) + boot_margin();
        const PowerConfig& cfg = power_->config();
        const double cap = cfg.cap_schedule ? cfg.cap_schedule->min_over(current_time, current_time + duration)
                                            : cfg.cap_watts;
        if (after.watts() + after.start_cost(allocation, job_intensity(job_id)) > cap + 1e-6)
            return false;
    }

    for (int jid : evict)
        requeue_job(jid, current_time, RequeueReason::Preempted);
    commit_placed_start(job_id, std::move(allocation), current_time, false);
    return true;
}
