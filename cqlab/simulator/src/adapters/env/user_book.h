#pragma once

// UserBook — what each user has had of the machine lately, and has now.
//
// "Lately" fades: a processor-second counts half as much after every half-life, as
// in the fair-share of Slurm and other resource managers. Only this episode is known.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_map>
#include <vector>

#include "../simulation/simulator.h"

class UserBook {
public:
    explicit UserBook(double half_life_seconds = 86400.0) : rate_(std::log(2.0) / half_life_seconds) {}

    // Forget everything: a new episode.
    void clear() { index_.clear(); users_.clear(); cursor_ = 0; total_ = 0.0; }

    // A user has sent a job: from now on they have a share.
    int meet(long long user) {
        const auto [it, fresh] = index_.try_emplace(user, static_cast<int>(users_.size()));
        if (fresh) users_.emplace_back();
        return it->second;
    }

    // Bring everything up to `now`. Call before reading.
    void look(const Simulator& sim, SimTime now) {
        for (int id : sim.get_job_queue()) meet(sim.get_job(id).user_id);
        const std::vector<int>& done = sim.completed_jobs();
        for (; cursor_ < done.size(); ++cursor_) {
            const SimJob& j = sim.get_job(done[cursor_]);
            const double end = static_cast<double>(sim.job_end_time(j.id)), ran = sim.job_run_seconds(j.id);
            User& u = users_[static_cast<std::size_t>(meet(j.user_id))];
            // Its whole run as it counts at its end, beside what there was, faded until then.
            if (end > u.at) { u.past *= std::exp(-rate_ * (end - u.at)); u.at = end; }
            u.past += j.requested.procs * (1.0 - std::exp(-rate_ * ran)) / rate_ * std::exp(-rate_ * (u.at - end));
        }
        for (User& u : users_) {
            u.used = u.past * std::exp(-rate_ * (static_cast<double>(now) - u.at));
            u.jobs = 0;
            u.procs = 0;
            u.waiting = 0;
        }
        for (int id : sim.running_jobs()) {
            const SimJob& j = sim.get_job(id);
            User& u = users_[static_cast<std::size_t>(meet(j.user_id))];
            const double ran = std::max(0.0, static_cast<double>(now - sim.job_start_time(id)));
            u.used += j.requested.procs * (1.0 - std::exp(-rate_ * ran)) / rate_;
            ++u.jobs;
            u.procs += j.requested.procs;
        }
        for (int id : sim.get_job_queue()) ++users_[static_cast<std::size_t>(meet(sim.get_job(id).user_id))].waiting;
        total_ = 0.0;
        for (const User& u : users_) total_ += u.used;
    }

    // ── As of the last look ──
    double used(int user) const { return total_ > 0 ? at(user).used / total_ : 0.0; }   // part of all recent use
    double share() const { return users_.empty() ? 1.0 : 1.0 / static_cast<double>(users_.size()); }
    int    jobs(int user) const { return at(user).jobs; }
    int    procs(int user) const { return at(user).procs; }
    int    waiting(int user) const { return at(user).waiting; }
    int    users() const { return static_cast<int>(users_.size()); }

private:
    struct User { double past = 0, at = 0, used = 0; int jobs = 0, procs = 0, waiting = 0; };
    const User& at(int user) const { return users_[static_cast<std::size_t>(user)]; }

    double rate_;
    std::unordered_map<long long, int> index_;
    std::vector<User> users_;
    std::size_t cursor_ = 0;        // into the simulation's finished jobs
    double total_ = 0.0;
};
