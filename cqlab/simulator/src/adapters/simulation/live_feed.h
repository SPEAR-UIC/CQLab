#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../core/sim_time.h"
#include "../../core/system_model.h"

// Lets a viewer follow a run while it happens.
//
// live.csv gets one row per job submission, start and release, flushed a few
// times a second, and the run is slowed to a pace a person can watch. A viewer
// changes the pace or pauses by writing the file live_control in the run
// directory: a number (simulated seconds per wall-clock second), "max" (as fast
// as possible) or "pause".
//
// The feed only adds a file and waits; the schedule and every other output are
// the same with and without it.
//
// live.csv: time,event,job_id,procs,node_ranges
//   N  machine size (procs column = node count)        Q  job queued
//   P  pace changed (procs = pace, ranges = state)     S  job got its nodes
//   H  clock tick while nothing else happens           E  job gave them back
//   R  job rejected                                    X  run finished
//   W  nodes go down or become reserved: job_id column = window number,
//      procs column = failure | maintenance | reservation
//   V  that window is over
class LiveFeed {
public:
    // pace: simulated seconds per wall-clock second; 0 = as fast as possible.
    LiveFeed(const std::string& run_dir, double pace, int node_count);

    void queued(SimTime time, int job_id, int procs);
    void started(SimTime time, int job_id, const Allocation& allocation);
    void released(SimTime time, int job_id);
    void rejected(SimTime time, int job_id);

    // A failure, maintenance or reservation takes hold of `node_ranges`
    // ("0-15 32"), and later lets go. `window` is its number in the run.
    void window_opened(SimTime time, int window, const std::string& kind, const std::string& node_ranges);
    void window_closed(SimTime time, int window);

    // Hold the run until its clock may reach `time`. Call before each event.
    void wait_until(SimTime time);

    void finish(SimTime time);

    double pace()   const { return pace_; }
    bool   paused() const { return paused_; }

private:
    using Clock = std::chrono::steady_clock;

    void row(SimTime time, char event, const std::string& job, const std::string& procs,
             const std::string& ranges);
    void tick(Clock::time_point now);
    void read_control();
    void pace_row();
    void anchor(Clock::time_point now);

    std::ofstream file_;
    std::string   control_path_;

    double  pace_    = 0.0;
    bool    paused_  = false;
    bool    started_ = false;
    SimTime sim_now_ = 0;                 // where the run's clock is for a viewer

    Clock::time_point anchor_wall_{};     // the clock read anchor_sim_ at this moment
    SimTime           anchor_sim_ = 0;
    Clock::time_point last_tick_{};
};
