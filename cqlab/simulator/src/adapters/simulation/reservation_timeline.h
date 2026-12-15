#pragma once

// The proc-count reservation timeline used by backfilling: a step function of
// free procs over time. Shared by the legacy (single-pool) planner and, as a
// cheap necessary-condition filter, by the node-aware planner.

#include <algorithm>
#include <cstddef>
#include <vector>

#include "../../core/sim_time.h"

namespace reservation_timeline {

struct ReservationPoint {
    SimTime time = 0;
    int free_procs = 0;
};

inline std::size_t ensure_timepoint(std::vector<ReservationPoint>& timeline, SimTime time) {
    auto it = std::lower_bound(
        timeline.begin(),
        timeline.end(),
        time,
        [](const ReservationPoint& point, SimTime target) { return point.time < target; }
    );
    if (it != timeline.end() && it->time == time)
        return static_cast<std::size_t>(it - timeline.begin());

    int free_procs = timeline.empty() ? 0 : timeline.front().free_procs;
    if (it != timeline.begin())
        free_procs = (it - 1)->free_procs;

    it = timeline.insert(it, ReservationPoint{time, free_procs});
    return static_cast<std::size_t>(it - timeline.begin());
}

inline bool can_fit_interval(const std::vector<ReservationPoint>& timeline,
                             SimTime start,
                             SimTime end,
                             int procs) {
    if (timeline.empty())
        return false;
    if (end <= start)
        end = start;

    auto it = std::upper_bound(
        timeline.begin(),
        timeline.end(),
        start,
        [](SimTime target, const ReservationPoint& point) { return target < point.time; }
    );
    if (it != timeline.begin())
        --it;

    for (; it != timeline.end() && it->time < end; ++it) {
        if (it->free_procs < procs)
            return false;
    }
    return true;
}

inline void reserve_interval(std::vector<ReservationPoint>& timeline,
                             SimTime start,
                             SimTime end,
                             int procs) {
    if (end <= start)
        end = start;
    std::size_t begin = ensure_timepoint(timeline, start);
    std::size_t finish = ensure_timepoint(timeline, end);
    for (std::size_t i = begin; i < finish; ++i)
        timeline[i].free_procs -= procs;
}

inline SimTime reserve_earliest(std::vector<ReservationPoint>& timeline,
                                SimTime current_time,
                                int procs,
                                SimTime duration) {
    if (timeline.empty())
        return current_time;

    std::size_t i = ensure_timepoint(timeline, current_time);
    while (i < timeline.size()) {
        SimTime candidate = timeline[i].time;
        if (timeline[i].free_procs < procs) {
            ++i;
            continue;
        }
        if (can_fit_interval(timeline, candidate, candidate + duration, procs)) {
            reserve_interval(timeline, candidate, candidate + duration, procs);
            return candidate;
        }
        ++i;
    }

    SimTime candidate = timeline.back().time;
    reserve_interval(timeline, candidate, candidate + duration, procs);
    return candidate;
}

}  // namespace reservation_timeline
