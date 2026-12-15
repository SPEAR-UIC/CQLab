#include "power_budget.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
const double kEpsilon = 1e-6;   // watts
}

PowerBudget::PowerBudget(const Simulator& s, SimTime now) : sim_(&s) {
    if (!s.power_capped()) return;
    active_ = true;

    const PowerState&  power = *s.power();
    const PowerConfig& cfg   = power.config();
    const bool sleeps = cfg.shuts_down();
    tail_ = sleeps ? cfg.idle_shutdown_seconds : 0;
    // A node shared by several jobs may stay busy after one of them ends, so
    // only whole-node allocations are sure to power off afterwards.
    const bool nodes_sleep_after_job =
        sleeps && s.system()->allocation == AllocationMode::Exclusive;

    std::vector<std::pair<SimTime, double>> gains;
    for (int jid : s.running_jobs()) {
        const Simulator::JobPower* jp = s.job_power(jid);
        const SimTime end = s.get_job_end_time(jid);
        if (!jp || end < now) continue;   // overdue: no known release (as for procs)
        gains.emplace_back(end, jp->run);
        if (nodes_sleep_after_job && jp->sleep > 0)
            gains.emplace_back(end + tail_, jp->sleep);
    }
    power.for_each_pending_shutdown([&](SimTime time, double watts) {
        if (time > now) gains.emplace_back(time, watts);
    });
    std::sort(gains.begin(), gains.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    cap_  = cfg.cap_schedule.get();
    cap0_ = cfg.cap_at(now);
    covered_until_ = now;
    double free = cap0_ - power.watts();
    std::size_t i = 0;
    for (; i < gains.size() && gains[i].first <= now; ++i)   // due back this instant
        free += gains[i].second;
    timeline_.push_back(Point{now, free});
    while (i < gains.size()) {
        const SimTime time = gains[i].first;
        for (; i < gains.size() && gains[i].first == time; ++i)
            free += gains[i].second;
        timeline_.push_back(Point{time, free});
        gain_times_.push_back(time);
    }

    if (cap_) {   // the next few rises of the cap are start times worth trying too
        SimTime t = now;
        for (int i = 0; i < 4; ++i) {
            t = cap_->next_rise(t);
            if (!std::isfinite(t)) break;
            gain_times_.push_back(t);
        }
        std::sort(gain_times_.begin(), gain_times_.end());
        gain_times_.erase(std::unique(gain_times_.begin(), gain_times_.end()), gain_times_.end());
    }
}

void PowerBudget::cover(SimTime time) const {
    while (covered_until_ < time) {
        const SimTime next = cap_->next_change(covered_until_);
        if (!(next < time)) {
            covered_until_ = time;
            return;
        }
        auto it = std::lower_bound(timeline_.begin(), timeline_.end(), next,
                                   [](const Point& p, SimTime t) { return p.time < t; });
        if (it == timeline_.end() || it->time != next) {
            const double free = it != timeline_.begin() ? (it - 1)->free : timeline_.front().free;
            timeline_.insert(it, Point{next, free});
        }
        covered_until_ = next;
    }
}

PowerBudget::Demand PowerBudget::for_footprint(int procs, double intensity) const {
    Demand d;
    if (!active_) return d;
    const SystemModel& sys = *sim_->system();
    const SystemModel::Node& node = sys.nodes.front();
    const double saving = sim_->power()->config().shuts_down()
                              ? node.idle_watts - node.off_watts : 0.0;
    if (sys.allocation == AllocationMode::Exclusive) {
        const int nodes = (procs + node.total.procs - 1) / node.total.procs;
        d.run  = nodes * (node.max_watts - node.idle_watts);
        if (intensity != 1.0) d.run *= intensity;
        d.wake = nodes * saving;
    } else {
        d.run  = procs * node.watts_per_proc();
        if (intensity != 1.0) d.run *= intensity;
        d.wake = std::min(procs, sys.node_count()) * saving;   // at worst one node per proc
    }
    return d;
}

PowerBudget::Demand PowerBudget::for_allocation(const Allocation& allocation, double intensity) const {
    Demand d;
    if (!active_) return d;
    d.run  = sim_->power()->run_watts(allocation, intensity);
    d.wake = sim_->power()->sleep_watts(allocation);
    return d;
}

bool PowerBudget::hopeless(SimTime start, SimTime end, int procs, double intensity, int partition) const {
    // A hair less, as the exact sum over a job's nodes rounds differently.
    return active_ && !fits(start, end, Demand{(1.0 - 1e-9) * sim_->power()->least_run_watts(procs, intensity, partition), 0.0});
}

bool PowerBudget::fits(SimTime start, SimTime end, const Demand& demand) const {
    if (!active_) return true;
    if (end < start) end = start;
    return room(start, end, demand.run + demand.wake) &&
           room(end, end + tail_, demand.wake);
}

void PowerBudget::reserve(SimTime start, SimTime end, const Demand& demand) {
    if (!active_) return;
    if (end < start) end = start;
    take(start, end, demand.run);
    take(start, end + tail_, demand.wake);
}

bool PowerBudget::room(SimTime start, SimTime end, double watts) const {
    if (watts <= 0.0 || end <= start) return true;
    if (cap_) cover(end);
    auto it = std::upper_bound(timeline_.begin(), timeline_.end(), start,
                               [](SimTime t, const Point& p) { return t < p.time; });
    if (it != timeline_.begin()) --it;
    for (; it != timeline_.end() && it->time < end; ++it)
        if (free_at(*it) + kEpsilon < watts) return false;
    return true;
}

void PowerBudget::take(SimTime start, SimTime end, double watts) {
    if (watts <= 0.0 || end <= start) return;
    const std::size_t first = ensure(start);
    const std::size_t last  = ensure(end);
    for (std::size_t i = first; i < last; ++i)
        timeline_[i].free -= watts;
}

std::size_t PowerBudget::ensure(SimTime time) {
    auto it = std::lower_bound(timeline_.begin(), timeline_.end(), time,
                               [](const Point& p, SimTime t) { return p.time < t; });
    if (it != timeline_.end() && it->time == time)
        return static_cast<std::size_t>(it - timeline_.begin());
    const double free = it != timeline_.begin() ? (it - 1)->free : timeline_.front().free;
    it = timeline_.insert(it, Point{time, free});
    return static_cast<std::size_t>(it - timeline_.begin());
}
