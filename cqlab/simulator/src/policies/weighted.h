#pragma once
#include <algorithm>
#include "sort_policy.h"

// Weighted: a job's priority is a weighted sum of simple terms, so one policy
// spans the space between the classic ones and a sweep over the weights traces
// the trade-off between objectives.
//
//   wait        hours the job has waited                    (FCFS-like)
//   slowdown    wait / walltime                             (WFP-like)
//   short       -walltime in hours                          (SJF-like)
//   small       -share of the machine's procs it asks for   (smallest first)
//   area        -procs share x walltime hours               (smallest area first)
//   low_power   -share of the machine's peak watts it draws
//   low_energy  -that share x walltime hours
//
// The job with the highest sum goes first; ties go to the earlier submission.
// A negative weight turns a term round ("small": -1 = largest first). A job's
// watts are its measured power when the trace has it, else its procs at the
// machine's average watts per proc.
class WeightedPolicy : public SortPolicy {
public:
    struct Weights {
        double wait = 0, slowdown = 0, short_job = 0, small_job = 0, area = 0,
               low_power = 0, low_energy = 0;
    };

    // `total_procs`: the machine's procs. `max_watts`: its draw fully busy (0 = power not modelled).
    WeightedPolicy(Weights weights, int window_size, double total_procs, double max_watts)
        : SortPolicy(window_size), w_(weights),
          total_procs_(total_procs > 0 ? total_procs : 1.0),
          max_watts_(max_watts > 0 ? max_watts : total_procs_) {}

    std::string name() const override { return "weighted"; }

    double score(const Job* j, const State& s) const {
        const double hour  = 3600.0;
        const double wt    = std::max(1.0, static_cast<double>(walltime_for(j, s)));
        const double wait  = std::max(0.0, static_cast<double>(s.current_time - j->submit_time));
        const double procs = j->requested.procs / total_procs_;
        const double watts = (j->power_watts >= 0 ? j->power_watts
                                                  : j->requested.procs * max_watts_ / total_procs_) / max_watts_;
        return w_.wait * (wait / hour)
             + w_.slowdown * (wait / wt)
             - w_.short_job * (wt / hour)
             - w_.small_job * procs
             - w_.area * procs * (wt / hour)
             - w_.low_power * watts
             - w_.low_energy * watts * (wt / hour);
    }

    bool compare(const Job* a, const Job* b, const State& s) const override {
        const double sa = score(a, s), sb = score(b, s);
        if (sa != sb) return sa > sb;
        if (a->submit_time != b->submit_time) return a->submit_time < b->submit_time;
        return a->id < b->id;
    }

private:
    Weights w_;
    double  total_procs_;
    double  max_watts_;
};
