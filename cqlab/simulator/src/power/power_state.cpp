#include "power_state.h"

#include <algorithm>

PowerState::PowerState(std::shared_ptr<const SystemModel> system, PowerConfig config)
    : system_(std::move(system)),
      config_(config),
      used_(system_->nodes.size(), 0),
      off_(system_->nodes.size(), 0),
      idle_since_(system_->nodes.size(), 0),
      ready_at_(system_->nodes.size(), 0),
      watts_(system_->idle_watts_total),
      idle_watts_(system_->idle_watts_total)
{
    rest_watts_ = config_.shuts_down() ? system_->off_watts_total : system_->idle_watts_total;
    for (const auto& n : system_->nodes) {
        if (n.total.procs <= 0) continue;
        const double rest     = config_.shuts_down() ? n.off_watts : n.idle_watts;
        const double per_proc = (n.max_watts - rest) / n.total.procs;
        const double wake     = (n.idle_watts - rest) / n.total.procs;
        const double run      = (n.max_watts - n.idle_watts) / n.total.procs;
        auto note = [&](Least& l) {
            l = l.any ? Least{std::min(l.per_proc, per_proc), std::min(l.wake, wake), std::min(l.run, run), true}
                      : Least{per_proc, wake, run, true};
        };
        note(least_);
        if (n.partition < 0) continue;
        if (least_in_.size() <= static_cast<std::size_t>(n.partition)) least_in_.resize(static_cast<std::size_t>(n.partition) + 1);
        note(least_in_[static_cast<std::size_t>(n.partition)]);
    }
}

namespace {

// Procs a job of `procs` ties up: whole nodes under exclusive allocation.
int footprint_procs(const SystemModel& system, int procs) {
    const int node_procs = system.uniform_node_procs;
    if (system.allocation == AllocationMode::Exclusive && node_procs > 1)
        return ((procs + node_procs - 1) / node_procs) * node_procs;
    return procs;
}

// Watts a share adds to a powered-on node that already has `used` procs taken.
double added_watts(const SystemModel::Node& n, int used, int procs, double intensity) {
    if (intensity == 1.0) return n.watts_at(used + procs) - n.watts_at(used);
    return intensity * n.watts_per_proc() * procs;
}

}  // namespace

double PowerState::least_watts_running(int procs, double intensity, int partition) const {
    procs = footprint_procs(*system_, procs);
    const Least& l = least(partition);
    if (intensity == 1.0) return rest_watts_ + procs * l.per_proc;
    return rest_watts_ + procs * (l.wake + intensity * l.run);
}

double PowerState::least_run_watts(int procs, double intensity, int partition) const {
    return footprint_procs(*system_, procs) * intensity * least(partition).run;
}

double PowerState::intensity_of(int procs, double job_watts, int partition) const {
    const bool part = partition >= 0;
    const auto p = static_cast<std::size_t>(part ? partition : 0);
    const int total = part ? system_->partition_procs[p] : system_->total_procs();
    const double idle_total = part ? system_->partition_idle_watts[p] : system_->idle_watts_total;
    const double above = (part ? system_->partition_max_watts[p] : system_->max_watts_total) - idle_total;
    if (job_watts < 0 || procs <= 0 || total <= 0 || above <= 0) return 1.0;
    procs = footprint_procs(*system_, procs);
    const double idle = idle_total * procs / total;
    return std::max(0.0, (job_watts - idle) / (above * procs / total));
}

// Every node starts powered on and idle; the shutdown clock runs from the first
// time the state is touched.
void PowerState::start(SimTime now) {
    if (started_) return;
    started_ = true;
    for (int i = 0; i < system_->node_count(); ++i)
        went_idle(i, now);
}

void PowerState::went_idle(int i, SimTime now) {
    idle_since_[static_cast<std::size_t>(i)] = now;
    if (config_.shuts_down())
        pending_.push_back(Pending{now + config_.idle_shutdown_seconds, i, now});
}

bool PowerState::power_off(const Pending& p) {
    if (!still_due(p)) return false;
    off_[static_cast<std::size_t>(p.node)] = 1;
    ++off_nodes_;
    watts_      -= saving(p.node);
    idle_watts_ -= node(p.node).idle_watts;
    off_watts_  += node(p.node).off_watts;
    return true;
}

SimTime PowerState::allocate(const Allocation& allocation, SimTime now, double intensity) {
    start(now);
    SimTime wait = 0;
    for (const NodeShare& share : allocation) {
        const auto i = static_cast<std::size_t>(share.node);
        const SystemModel::Node& n = node(share.node);
        if (off_[i]) {
            off_[i] = 0;
            --off_nodes_;
            ++boots_;
            watts_     += intensity == 1.0
                              ? n.watts_at(share.res.procs) - n.off_watts
                              : n.idle_watts + added_watts(n, 0, share.res.procs, intensity) - n.off_watts;
            off_watts_ -= n.off_watts;
            ready_at_[i] = now + config_.boot_seconds;
        } else {
            watts_ += added_watts(n, used_[i], share.res.procs, intensity);
            if (used_[i] == 0) idle_watts_ -= n.idle_watts;
        }
        if (used_[i] == 0) ++busy_nodes_;
        used_[i] += share.res.procs;
        wait = std::max(wait, ready_at_[i] - now);
    }
    return wait;
}

void PowerState::release(const Allocation& allocation, SimTime now, double intensity) {
    start(now);
    for (const NodeShare& share : allocation) {
        const auto i = static_cast<std::size_t>(share.node);
        const SystemModel::Node& n = node(share.node);
        const int left = std::max(0, used_[i] - share.res.procs);
        watts_ -= added_watts(n, left, used_[i] - left, intensity);
        used_[i] = left;
        if (left == 0) {
            --busy_nodes_;
            idle_watts_ += n.idle_watts;
            went_idle(share.node, now);
        }
    }
}

double PowerState::start_cost(const Allocation& allocation, double intensity) const {
    double cost = 0.0;
    for (const NodeShare& share : allocation) {
        const auto i = static_cast<std::size_t>(share.node);
        const SystemModel::Node& n = node(share.node);
        if (!off_[i])
            cost += added_watts(n, used_[i], share.res.procs, intensity);
        else if (intensity == 1.0)
            cost += n.watts_at(share.res.procs) - n.off_watts;
        else
            cost += n.idle_watts + added_watts(n, 0, share.res.procs, intensity) - n.off_watts;
    }
    return cost;
}

double PowerState::run_watts(const Allocation& allocation, double intensity) const {
    double watts = 0.0;
    for (const NodeShare& share : allocation) {
        const SystemModel::Node& n = node(share.node);
        watts += intensity == 1.0 ? n.watts_at(share.res.procs) - n.idle_watts
                                  : added_watts(n, 0, share.res.procs, intensity);
    }
    return watts;
}

double PowerState::sleep_watts(const Allocation& allocation) const {
    if (!config_.shuts_down()) return 0.0;
    double watts = 0.0;
    for (const NodeShare& share : allocation)
        watts += saving(share.node);
    return watts;
}

SimTime PowerState::next_shutdown_after(SimTime now) const {
    for (const Pending& p : pending_)
        if (p.time > now && still_due(p)) return p.time;
    return -1;
}
