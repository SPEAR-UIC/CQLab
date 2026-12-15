#include "performance.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>

double transfer_wait(double load, double burst_cv) {
    if (burst_cv <= 0 || load <= 0) return std::max(1.0, load);
    const double s = std::sqrt(std::log(1.0 + burst_cv * burst_cv));
    const double m = std::log(load) - s * s / 2.0;
    const auto phi = [](double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
    return phi(-m / s) + load * phi(m / s + s);
}

WaitCurve::WaitCurve(double burst_cv) : cv_(burst_cv) {
    if (cv_ <= 0) return;
    const double s = std::sqrt(std::log(1.0 + cv_ * cv_));
    for (int i = 0; i <= kPoints; ++i) {
        const double x = kFrom + i * kStep, load = std::exp(x);
        value_.push_back(transfer_wait(load, cv_));
        // d wait / d load = P(Z < m/s + s); times the load, as the table runs over its logarithm.
        slope_.push_back(load * 0.5 * std::erfc(-((x - s * s / 2.0) / s + s) / std::sqrt(2.0)));
    }
}

double WaitCurve::operator()(double load) const {
    if (cv_ <= 0 || load <= 0) return std::max(1.0, load);
    const double at = (std::log(load) - kFrom) / kStep;
    if (at < 0) return 1.0;
    const int i = static_cast<int>(at);
    if (i >= kPoints) return load;
    const double t = at - i, u = 1.0 - t;
    const auto k = static_cast<std::size_t>(i);
    return u * u * (1 + 2 * t) * value_[k] + t * t * (3 - 2 * t) * value_[k + 1]
         + kStep * t * u * (u * slope_[k] - t * slope_[k + 1]);
}

void PerfState::keep_to_bandwidth(bool yes) {
    keeps_ = yes;
    if (!keeps_ || link_curve_) return;
    link_curve_ = std::make_shared<const WaitCurve>(cfg_->network_burst_cv);
    file_curve_ = std::make_shared<const WaitCurve>(cfg_->file_system_burst_cv);
}

PerfState::PerfState(std::shared_ptr<const SystemModel> system)
    : system_(std::move(system)), cfg_(system_ ? system_->performance : nullptr) {
    if (!cfg_) throw std::invalid_argument("PerfState: the system has no performance model");
    const std::size_t links = cfg_->links();
    uplink_gbs_.assign(links, 0.0);
    link_wait_.assign(links, -1.0);
    group_dirty_.assign(links, 0);
    carried_gbs_.assign(links, 0.0);
    wait_.assign(links, transfer_wait(0.0, cfg_->network_burst_cv));
    rack_dirty_.assign(system_->racks.size(), 0);
    if (const std::size_t n = cfg_->group_uplink_gbs.size(); cfg_->detours && n > 2) {
        pair_gbs_.assign(n * n, 0.0);
        over_gbs_.assign(n, 0.0);
        const std::vector<double>& u = cfg_->group_uplink_gbs;
        if (std::any_of(u.begin(), u.end(), [&](double x) { return x != u.front(); }))
            for (double x : u) uneven_gbs_ += x;
    }
    if (cfg_->thermal) {
        node_watts_.resize(system_->nodes.size());
        rack_watts_.assign(system_->racks.size(), 0.0);
        for (std::size_t i = 0; i < system_->nodes.size(); ++i) {
            node_watts_[i] = system_->nodes[i].idle_watts;
            rack_watts_[static_cast<std::size_t>(system_->nodes[i].rack)] += node_watts_[i];
        }
    }
}

// What the job offers each group's uplink, and the share of its traffic that
// leaves the group it starts in.
void PerfState::traffic(Running& r, double gbs, CommPattern pattern) const {
    const Allocation& a = *r.allocation;
    const int n = static_cast<int>(a.size());
    std::map<int, int> per_group;
    for (const NodeShare& s : a)
        ++per_group[cfg_->group_of_node[static_cast<std::size_t>(s.node)]];
    r.groups = static_cast<int>(per_group.size());
    if (r.groups < 2 || n < 2) return;

    std::map<int, double> out;   // GB/s leaving each group
    std::map<std::pair<int, int>, double> between;      // ... and between two of them
    if (pattern == CommPattern::Neighbor) {
        // A ring over the nodes in index order: half of each node's traffic goes
        // to the next node and half to the one before it.
        for (int i = 0; i < n; ++i) {
            const int g  = cfg_->group_of_node[static_cast<std::size_t>(a[static_cast<std::size_t>(i)].node)];
            const int h  = cfg_->group_of_node[static_cast<std::size_t>(a[static_cast<std::size_t>((i + 1) % n)].node)];
            if (g != h) {
                out[g] += gbs / 2.0;
                out[h] += gbs / 2.0;
                if ((!over_gbs_.empty() || !cfg_->grid.empty()) && gbs > 0) between[{std::min(g, h), std::max(g, h)}] += gbs / 2.0;
            }
        }
    } else {
        // Uniform: every node talks to every other equally.
        for (const auto& [g, k] : per_group)
            out[g] += k * gbs * static_cast<double>(n - k) / static_cast<double>(n - 1);
        if ((!over_gbs_.empty() || !cfg_->grid.empty()) && gbs > 0) {
            r.pairs.reserve(per_group.size() * (per_group.size() - 1) / 2);
            for (auto a = per_group.begin(); a != per_group.end(); ++a)
                for (auto b = std::next(a); b != per_group.end(); ++b)
                    r.pairs.push_back({a->first, b->first, gbs * a->second * b->second / static_cast<double>(n - 1)});
        }
    }
    for (const auto& [ab, rate] : between) r.pairs.push_back({ab.first, ab.second, rate});
    double leaving = 0.0;
    for (const auto& [g, rate] : out) leaving += rate;
    // The shape of the traffic decides the share, so it is defined without a rate too.
    if (gbs > 0) {
        r.cross = leaving / (gbs * n);
        r.uplinks.assign(out.begin(), out.end());
    }
    if (!cfg_->grid.empty() && gbs > 0) {           // both ways, over every link between
        std::map<int, double> on;
        for (const PairFlow& p : r.pairs) {
            const auto use = [&](std::size_t link, double part) { on[static_cast<int>(link)] += part; };
            cfg_->way(p.a, p.b, p.gbs, use);
            cfg_->way(p.b, p.a, p.gbs, use);
        }
        r.uplinks.assign(on.begin(), on.end());
        r.pairs.clear();
    }
}

void PerfState::direct(const std::vector<PairFlow>& pairs, double sign) {
    const std::size_t n = over_gbs_.size();
    bool moved = false;
    for (const PairFlow& p : pairs) {
        double& load = pair_gbs_[static_cast<std::size_t>(p.a) * n + static_cast<std::size_t>(p.b)];
        const double room = cfg_->pair_gbs(p.a, p.b), before = std::max(0.0, load - room);
        load = std::max(0.0, load + sign * p.gbs);
        if (load < 1e-9 * room) load = 0.0;              // what is left of sums of many
        double more = std::max(0.0, load - room) - before;
        if (more == 0.0) continue;
        if (uneven_gbs_ > 0) more /= std::max(1e-9, uneven_gbs_ - cfg_->group_uplink_gbs[static_cast<std::size_t>(p.a)] - cfg_->group_uplink_gbs[static_cast<std::size_t>(p.b)]);
        over_gbs_[static_cast<std::size_t>(p.a)] += more;
        over_gbs_[static_cast<std::size_t>(p.b)] += more;
        over_total_ += more;
        moved = true;
    }
    if (!moved) return;
    // It passes through all the others.
    std::fill(group_dirty_.begin(), group_dirty_.end(), 1);
    std::fill(link_wait_.begin(), link_wait_.end(), -1.0);
    any_dirty_ = true;
}

void PerfState::least_busy(const std::vector<double>& own, double total, std::vector<double>& through) const {
    const std::size_t groups = over_gbs_.size();
    through.assign(groups, 0.0);
    if (!(total > 0)) return;
    const std::vector<double>& room = cfg_->group_uplink_gbs;
    std::vector<std::pair<double, std::size_t>> by(groups);
    for (std::size_t g = 0; g < groups; ++g) by[g] = {own[g] / room[g], g};
    std::sort(by.begin(), by.end());
    double space = 0.0, used = 0.0, level = 0.0;
    for (std::size_t k = 0; k < groups; ++k) {
        space += room[by[k].second];
        used  += own[by[k].second];
        level  = (total + used) / space;
        if (k + 1 < groups && level <= by[k + 1].first) break;
    }
    for (std::size_t g = 0; g < groups; ++g) through[g] = std::max(0.0, level * room[g] - own[g]);
}

double PerfState::passing_gbs(int group) const {
    if (over_gbs_.empty()) return 0.0;
    if (cfg_->adaptive <= 0) return passing_evenly(group);
    if (through_stale_) {
        double total = 0.0;
        for (std::size_t g = 0; g < over_gbs_.size(); ++g) total += passing_evenly(static_cast<int>(g));
        least_busy(uplink_gbs_, total, through_offered_);
        through_stale_ = false;
    }
    return (1.0 - cfg_->adaptive) * passing_evenly(group) + cfg_->adaptive * through_offered_[static_cast<std::size_t>(group)];
}

double PerfState::passing_evenly(int group) const {
    // Both ways, but only once out of this group; its own overflow passes elsewhere. Where
    // groups differ each takes a part as large as its links.
    if (uneven_gbs_ > 0)
        return std::max(0.0, 2.0 * (over_total_ - over_gbs_[static_cast<std::size_t>(group)])) * cfg_->group_uplink_gbs[static_cast<std::size_t>(group)];
    return std::max(0.0, 2.0 * (over_total_ - over_gbs_[static_cast<std::size_t>(group)])) / static_cast<double>(over_gbs_.size() - 2);
}

void PerfState::start(const SimJob& job, std::shared_ptr<const Allocation> allocation, SimTime now,
                      SimTime start, SimTime limit, const std::vector<double>& node_watts) {
    Running r;
    r.allocation = std::move(allocation);
    r.nominal    = r.remaining = job.run_time > 0 ? static_cast<double>(job.run_time)
                                                  : static_cast<double>(job.walltime);
    r.start = r.since = start;
    r.limit = limit;
    r.comm_frac = std::clamp(job.comm_frac, 0.0, 1.0);
    if (cfg_->file_system_gbs > 0) {
        r.io_frac = std::clamp(job.io_frac, 0.0, 1.0 - r.comm_frac);
        r.io_gbs  = std::max(0.0, job.io_gbs) * static_cast<double>(r.allocation->size());
        file_system_gbs_ += r.io_gbs;
        files_wait_ = -1;
        files_dirty_ = files_dirty_ || r.io_gbs > 0;
    }
    if (cfg_->network) {
        traffic(r, std::max(0.0, job.net_gbs), job.comm_pattern);
        for (const auto& [g, rate] : r.uplinks) {
            uplink_gbs_[static_cast<std::size_t>(g)] += rate;
            link_wait_[static_cast<std::size_t>(g)] = -1;
            group_dirty_[static_cast<std::size_t>(g)] = 1;
        }
        if (!r.pairs.empty()) direct(r.pairs, 1.0);
    }
    if (cfg_->thermal) {
        r.node_watts = node_watts;
        r.node_watts.resize(r.allocation->size(), 0.0);
        for (std::size_t i = 0; i < r.allocation->size(); ++i) {
            const auto node = static_cast<std::size_t>((*r.allocation)[i].node);
            const int rack = system_->nodes[node].rack;
            node_watts_[node] += r.node_watts[i];
            rack_watts_[static_cast<std::size_t>(rack)] += r.node_watts[i];
            rack_dirty_[static_cast<std::size_t>(rack)] = 1;
            if (r.racks.empty() || r.racks.back() != rack) r.racks.push_back(rack);
        }
    }
    (void)now;
    running_[job.id] = std::move(r);
    any_dirty_ = true;
    through_stale_ = true;
}

double PerfState::thermal_speed(double temp_c) const {
    if (temp_c <= cfg_->throttle_c) return 1.0;
    return std::max(cfg_->min_speed, 1.0 - cfg_->slowdown_per_c * (temp_c - cfg_->throttle_c));
}

double PerfState::node_temp(int node, SimTime now) const {
    if (!cfg_->thermal) return 0.0;
    const auto i = static_cast<std::size_t>(node);
    return cfg_->supply_c.at(now) + (cfg_->inlet_offset_c.empty() ? 0.0 : cfg_->inlet_offset_c[i])
         + cfg_->rack_c_per_kw * rack_watts_[static_cast<std::size_t>(system_->nodes[i].rack)] / 1000.0
         + cfg_->c_per_watt * node_watts_[i];
}

// Count the work done since the last look, at the speed that held until now.
void PerfState::advance(Running& r, SimTime now) const {
    const double dt = static_cast<double>(now - r.since);
    if (dt <= 0) return;             // also a job whose nodes are still booting
    r.remaining    = std::max(0.0, r.remaining - dt / r.stretch);
    r.comm_sum    += dt * r.comm;
    r.compute_sum += dt * r.compute;
    r.io_sum      += dt * r.io;
    r.since = now;
}

double PerfState::work_under_way(SimTime now) const {
    double sum = 0.0;
    for (const auto& [id, r] : running_) {
        const double left = std::max(0.0, r.remaining - std::max(0.0, static_cast<double>(now - r.since)) / r.stretch);
        sum += (r.nominal - left) * static_cast<double>(r.node_watts.size());
    }
    return sum;
}

double PerfState::link_wait(int link) {
    double& w = link_wait_[static_cast<std::size_t>(link)];
    if (w < 0) w = transfer_wait(link_load(link), cfg_->network_burst_cv);
    return w;
}

void PerfState::recompute(Running& r, SimTime now, bool nodes_changed) {
    double slowest = std::numeric_limits<double>::infinity();
    if (nodes_changed) for (const NodeShare& s : *r.allocation) {
        double speed = system_->nodes[static_cast<std::size_t>(s.node)].speed;
        if (cfg_->thermal) {
            const double temp = node_temp(s.node, now);
            r.max_temp = std::max(r.max_temp, temp);
            speed *= thermal_speed(temp);
        }
        slowest = std::min(slowest, speed);
    }
    if (nodes_changed) r.compute = 1.0 / slowest;

    double busiest = 0.0;
    int fullest = -1;
    for (const auto& [g, rate] : r.uplinks)
        if (const double load = link_load(g); load > busiest) {
            busiest = load;
            fullest = g;
        }
    const double wait = fullest < 0 ? transfer_wait(0.0, cfg_->network_burst_cv) : link_wait(fullest);
    r.comm = 1.0 + r.cross * ((1.0 + cfg_->cross_group_penalty) * wait - 1.0);
    if (r.io_frac > 0 && files_wait_ < 0) files_wait_ = transfer_wait(file_system_load(), cfg_->file_system_burst_cv);
    r.io   = r.io_frac > 0 ? files_wait_ : 1.0;

    r.stretch = ((1.0 - r.comm_frac - r.io_frac) * r.compute + r.comm_frac * r.comm + r.io_frac * r.io)
              / cfg_->system_speed.at(now);
}

void PerfState::carry(Running& r, double sign) {
    const double share = sign > 0 ? 1.0 / r.stretch : -r.carries;
    for (const auto& [g, rate] : r.uplinks) {
        double& sum = carried_gbs_[static_cast<std::size_t>(g)];
        sum = std::max(0.0, sum + rate * share);
        group_dirty_[static_cast<std::size_t>(g)] = 1;
    }
    if (r.io_gbs > 0) {
        files_carried_gbs_ = std::max(0.0, files_carried_gbs_ + r.io_gbs * share);
        files_dirty_ = true;
    }
    r.carries = sign > 0 ? share : 0.0;
}

void PerfState::slow(Running& r, SimTime now) const {
    double wait = 1.0;
    for (const auto& [g, rate] : r.uplinks) wait = std::max(wait, wait_[static_cast<std::size_t>(g)]);
    r.comm = 1.0 + r.cross * ((1.0 + cfg_->cross_group_penalty) * wait - 1.0);
    r.io   = r.io_frac > 0 ? files_now_ : 1.0;
    r.stretch = ((1.0 - r.comm_frac - r.io_frac) * r.compute + r.comm_frac * r.comm + r.io_frac * r.io)
              / cfg_->system_speed.at(now);
}

// Sweeps over links and jobs until nothing moves. Each step brings a wait closer to the
// one that fits: where a link is crowded its jobs get slower and send less per second,
// which is what limits the wait.
void PerfState::settle(SimTime now) {
    constexpr double close = 1e-8;
    const std::size_t groups = wait_.size();
    for (int sweep = 0; sweep < 200; ++sweep) {
        bool links = false, files = false;
        // Detours shrink as everything does that is sent between groups.
        double ratio = 1.0;
        if (!over_gbs_.empty() && over_total_ > 0) {
            double offered = 0.0, carried = 0.0;
            for (std::size_t g = 0; g < groups; ++g) { offered += uplink_gbs_[g]; carried += carried_gbs_[g]; }
            ratio = offered > 0 ? std::min(1.0, carried / offered) : 1.0;
        }
        const bool everywhere = std::abs(ratio - detour_ratio_) > close;      // what passes through changed for all
        detour_ratio_ = everywhere ? ratio : detour_ratio_;
        const bool seeks = cfg_->adaptive > 0 && !over_gbs_.empty() && over_total_ > 0;      // what one link carries then matters to all
        if (seeks) {
            double total = 0.0;
            for (std::size_t g = 0; g < groups; ++g) total += passing_evenly(static_cast<int>(g));
            least_busy(carried_gbs_, total * detour_ratio_, through_);
        }
        for (std::size_t g = 0; g < groups; ++g) {
            if (!group_dirty_[g] && !everywhere && !seeks) continue;
            const double capacity = cfg_->room(g);
            double passing = over_gbs_.empty() ? 0.0 : passing_evenly(static_cast<int>(g)) * detour_ratio_;
            if (seeks) passing = (1.0 - cfg_->adaptive) * passing + cfg_->adaptive * through_[g];
            // What only passes through does not slow down for this link: were it to fill a small group's, jobs there would wait for ever.
            if (uneven_gbs_ > 0) passing = std::min(0.95 * capacity, passing);
            const double carried  = capacity > 0 ? (carried_gbs_[g] + passing) / capacity : 0.0;
            const double wait     = (*link_curve_)(carried * wait_[g]);
            group_dirty_[g] = std::abs(wait - wait_[g]) > close * wait ? 1 : 0;
            if (group_dirty_[g]) { wait_[g] = wait; links = true; }
        }
        if (files_dirty_ && cfg_->file_system_gbs > 0) {
            const double wait = (*file_curve_)(files_carried_gbs_ / cfg_->file_system_gbs * files_now_);
            files_dirty_ = std::abs(wait - files_now_) > close * wait;
            if (files_dirty_) { files_now_ = wait; files = true; }
        } else {
            files_dirty_ = false;
        }
        if (!links && !files) return;
        const std::vector<char> moved = group_dirty_;
        std::fill(group_dirty_.begin(), group_dirty_.end(), 0);
        files_dirty_ = false;
        for (auto& [id, r] : running_) {
            bool hit = files && r.io_frac > 0;
            for (std::size_t i = 0; !hit && i < r.uplinks.size(); ++i)
                hit = moved[static_cast<std::size_t>(r.uplinks[i].first)] != 0;
            if (!hit) continue;
            advance(r, now);
            carry(r, -1.0);
            slow(r, std::max(now, r.start));
            carry(r, 1.0);
            r.changed = true;
        }
        // A link whose wait moved has to be looked at again even if none of its jobs did.
        for (std::size_t g = 0; g < groups; ++g) if (moved[g]) group_dirty_[g] = 1;
        files_dirty_ = files_dirty_ || files;
    }
}

void PerfState::refresh(SimTime now, const std::function<void(int, SimTime)>& moved) {
    if (!any_dirty_) return;
    if (keeps_) {
        for (auto& [id, r] : running_) {           // first those whose nodes changed speed, and the new ones
            bool nodes = all_dirty_ || r.fresh;
            for (std::size_t i = 0; !nodes && i < r.racks.size(); ++i)
                nodes = rack_dirty_[static_cast<std::size_t>(r.racks[i])] != 0;
            if (!nodes) continue;
            advance(r, now);
            carry(r, -1.0);
            const double comm = r.comm, io = r.io;
            recompute(r, std::max(now, r.start), true);     // its nodes; what it says of the network is not used
            r.comm = comm;
            r.io   = io;
            slow(r, std::max(now, r.start));
            carry(r, 1.0);
            r.changed = true;
        }
        settle(now);
        for (auto& [id, r] : running_) {
            if (!r.changed) continue;
            const SimTime finish = std::max(now, r.start) + r.remaining * r.stretch;
            const SimTime end = std::min(finish, r.start + r.limit);
            if (r.fresh || std::abs(end - r.end) > 1e-6) {
                r.end = end;
                moved(id, end);
            }
            r.fresh = r.changed = false;
        }
        std::fill(group_dirty_.begin(), group_dirty_.end(), 0);
        std::fill(rack_dirty_.begin(), rack_dirty_.end(), 0);
        all_dirty_ = any_dirty_ = files_dirty_ = false;
        return;
    }
    for (auto& [id, r] : running_) {
        bool nodes = all_dirty_ || r.fresh;                  // their speed may have changed, not only what is around them
        for (std::size_t i = 0; !nodes && i < r.racks.size(); ++i)
            nodes = rack_dirty_[static_cast<std::size_t>(r.racks[i])] != 0;
        bool hit = nodes || (files_dirty_ && r.io_frac > 0);
        for (std::size_t i = 0; !hit && i < r.uplinks.size(); ++i)
            hit = group_dirty_[static_cast<std::size_t>(r.uplinks[i].first)] != 0;
        if (!hit) continue;
        advance(r, now);
        recompute(r, std::max(now, r.start), nodes);
        const SimTime finish = std::max(now, r.start) + r.remaining * r.stretch;
        const SimTime end = std::min(finish, r.start + r.limit);
        // Sums of loads drift in the last bits; an end that has not moved stays.
        if (r.fresh || std::abs(end - r.end) > 1e-6) {
            r.end = end;
            moved(id, end);
        }
        r.fresh = false;
    }
    std::fill(group_dirty_.begin(), group_dirty_.end(), 0);
    std::fill(rack_dirty_.begin(), rack_dirty_.end(), 0);
    all_dirty_ = any_dirty_ = files_dirty_ = false;
}

JobPerfRecord PerfState::remove(int job_id, SimTime now) {
    JobPerfRecord rec;
    auto it = running_.find(job_id);
    if (it == running_.end()) return rec;
    Running& r = it->second;
    advance(r, now);

    rec.job_id  = job_id;
    rec.start   = r.start;
    rec.end     = now;
    rec.nodes   = static_cast<int>(r.allocation->size());
    rec.groups  = r.groups;
    rec.nominal = r.nominal;
    rec.cross_share = r.cross;
    const double ran = static_cast<double>(now - r.start);
    if (ran > 0) {
        rec.comm_stretch    = r.comm_sum / ran;
        rec.compute_stretch = r.compute_sum / ran;
        rec.io_stretch      = r.io_sum / ran;
    }
    rec.max_temp_c = r.max_temp;
    const bool unfinished = r.remaining > 1e-6 * std::max(1.0, r.nominal);
    rec.done      = r.nominal > 0 && unfinished ? 1.0 - r.remaining / r.nominal : 1.0;
    rec.timed_out = unfinished && r.nominal < static_cast<double>(r.limit);

    if (keeps_) carry(r, -1.0);
    if (r.io_gbs > 0) {
        file_system_gbs_ = std::max(0.0, file_system_gbs_ - r.io_gbs);
        files_wait_ = -1;
        files_dirty_ = any_dirty_ = true;
    }
    for (const auto& [g, rate] : r.uplinks) {
        double& load = uplink_gbs_[static_cast<std::size_t>(g)];
        load = std::max(0.0, load - rate);
        link_wait_[static_cast<std::size_t>(g)] = -1;
        group_dirty_[static_cast<std::size_t>(g)] = 1;
        any_dirty_ = true;
    }
    if (!r.pairs.empty()) direct(r.pairs, -1.0);
    through_stale_ = true;
    for (std::size_t i = 0; i < r.node_watts.size(); ++i) {
        const auto node = static_cast<std::size_t>((*r.allocation)[i].node);
        const auto rack = static_cast<std::size_t>(system_->nodes[node].rack);
        node_watts_[node] -= r.node_watts[i];
        rack_watts_[rack] -= r.node_watts[i];
        rack_dirty_[rack] = 1;
        any_dirty_ = true;
    }
    running_.erase(it);
    return rec;
}

SimTime PerfState::next_signal_change(SimTime t) const {
    SimTime next = cfg_->system_speed.next_change(t);
    if (cfg_->thermal) next = std::min(next, cfg_->supply_c.next_change(t));
    return next;
}

double PerfState::stretch_of(int job_id) const {
    auto it = running_.find(job_id);
    return it == running_.end() ? 1.0 : it->second.stretch;
}

const std::vector<std::pair<int, double>>* PerfState::uplinks_of(int job_id) const {
    auto it = running_.find(job_id);
    return it == running_.end() ? nullptr : &it->second.uplinks;
}

double PerfState::uplink_load(int group) const {
    if (cfg_->grid.empty()) return link_load(group);
    const int ways = 2 * static_cast<int>(cfg_->grid.size());
    double most = 0.0;
    for (int k = 0; k < ways; ++k) most = std::max(most, link_load(ways * group + k));
    return most;
}

double PerfState::link_load(int group) const {
    const auto g = static_cast<std::size_t>(group);
    const double capacity = cfg_->room(g);
    return capacity > 0 ? (over_gbs_.empty() ? uplink_gbs_[g] : uplink_gbs_[g] + passing_gbs(group)) / capacity : 0.0;
}

Conditions PerfState::conditions(SimTime now) const {
    Conditions c;
    c.system_speed = cfg_->system_speed.at(now);
    c.file_system_load = file_system_load();
    const std::size_t groups = cfg_->group_uplink_gbs.size();
    for (std::size_t g = 0; g < groups; ++g) {
        const double u = uplink_load(static_cast<int>(g));
        c.uplink_max   = std::max(c.uplink_max, u);
        c.uplink_mean += u / static_cast<double>(groups);
        if (u > 1.0 + 1e-9) ++c.saturated_groups;
    }
    double nodes = 0, sum = 0;
    for (const auto& [id, r] : running_) {
        const double k = static_cast<double>(r.allocation->size());
        nodes += k;
        sum   += k * r.stretch;
    }
    if (nodes > 0) c.stretch_mean = sum / nodes;
    if (cfg_->thermal) {
        c.hottest_c = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < system_->node_count(); ++i) {
            const double t = node_temp(i, now);
            c.hottest_c = std::max(c.hottest_c, t);
            if (t > cfg_->throttle_c) ++c.throttled_nodes;
        }
    }
    return c;
}
