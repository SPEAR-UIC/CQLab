#pragma once
#include "sort_policy.h"

// Replay: the queue in the order the jobs started on the real machine. The
// driver releases each job at its recorded start (DriverConfig::replay), so
// this only settles ties and the order of jobs that could not start on time.
class ReplayPolicy : public SortPolicy {
public:
    ReplayPolicy() : SortPolicy(INT_MAX) {}

    std::string name() const override { return "replay"; }

    static SimTime recorded_start(const Job* j) {
        return j->submit_time + (j->recorded_wait > 0 ? j->recorded_wait : 0);
    }

    bool compare(const Job* a, const Job* b, const State&) const override {
        const SimTime sa = recorded_start(a), sb = recorded_start(b);
        if (sa != sb) return sa < sb;
        return a->id < b->id;
    }
};
