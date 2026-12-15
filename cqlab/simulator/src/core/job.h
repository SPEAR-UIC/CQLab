
#pragma once

#include "resources.h"
#include "sim_time.h"

enum class JobState{
    Queued,
    Running,
    Held, // Currently not being considered for scheduler
    Completed, // Exit code 0
    Cancelled, // User Cancellation
    Failed
};

// Who a parallel job's nodes talk to.
enum class CommPattern {
    Uniform,    // every node to every other (transposes, all-to-all)
    Neighbor    // a ring over the job's nodes in order (halo exchange)
};

struct Job {

    int id;
    JobState state;
    Resources requested;
    SimTime submit_time;
    SimTime walltime;
    double requested_time;
    int priority;
    long long user_id = -1;
    long long group_id = -1;
    int queue_id = -1;
    double power_watts = -1.0;   // measured mean draw of the whole job; < 0 = unknown
    // How it uses the network at nominal speed (perf/performance.h); all zero = not at all.
    double net_gbs   = 0.0;      // GB/s each of its nodes sends, averaged over the run
    double comm_frac = 0.0;      // share of its run time spent communicating
    CommPattern comm_pattern = CommPattern::Uniform;
    double io_gbs  = 0.0;        // GB/s each of its nodes moves to and from the file system, averaged over the run
    double io_frac = 0.0;        // share of its run time spent on that
    long   mem_per_node_mb = 0;  // memory each of its nodes must have; 0 = any
    int     after = -1;          // the job of its user it follows (SWF field 17; see followers.h); < 0 = none
    SimTime think_time = 0;      // seconds between that one's end and this one's submission
    SimTime recorded_wait = -1;  // how long it waited on the real machine (the trace's wait); < 0 = unknown
    SimTime start_time = -1;
    SimTime end_time = -1;

    Job(int id, SimTime submit_time, SimTime walltime, Resources requested, int priority = 0,
        double requested_time = -1.0)
        : id(id),
        state(JobState::Queued),
        requested(requested),
        submit_time(submit_time),
        walltime(walltime),
        requested_time(requested_time > 0 ? requested_time : static_cast<double>(walltime)),
        priority(priority)
    {}
};

struct SimJob : Job {
    SimTime run_time = -1;

    SimJob(int id, SimTime submit_time, SimTime walltime, Resources requested, SimTime run_time,
           int priority = 0, double requested_time = -1.0)
        : Job(id, submit_time, walltime, requested, priority, requested_time),
          run_time(run_time)
    {}
};
