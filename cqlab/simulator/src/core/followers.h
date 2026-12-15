#pragma once

// Jobs that wait for another job of their user.
//
// A trace is usually replayed with every job submitted when it was submitted
// then, whatever the scheduler does now. Real users react: many send a job when
// an earlier one has ended and they have looked at the result. SWF can say so:
// field 17 names the job a job follows, field 18 the seconds in between. With
// "feedback": true such a job is submitted when its predecessor has ended in
// THIS run, plus those seconds; a faster schedule then brings work sooner, a
// slow one holds it back.
//
// A job whose predecessor is not part of the run, or is not an earlier one,
// keeps the trace's time.

#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "job.h"

using Followers = std::unordered_map<int, std::vector<SimJob>>;   // predecessor -> who follows it, in trace order

// Takes the followers out of `jobs`, which are in order of submission.
inline Followers take_followers(std::vector<SimJob>& jobs) {
    Followers out;
    std::unordered_set<int> seen;
    std::vector<SimJob> open;
    open.reserve(jobs.size());
    for (SimJob& j : jobs) {
        const bool follows = j.after >= 0 && j.after != j.id && seen.count(j.after) > 0;
        if (!seen.insert(j.id).second) continue;      // a number used twice: the first job keeps it
        if (follows) out[j.after].push_back(std::move(j));
        else         open.push_back(std::move(j));
    }
    jobs = std::move(open);
    return out;
}
