#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// OnlineEnv — a steppable, gym-style scheduling environment.
//
// Offline = trace replay under one fixed policy (JsonExperiment / Driver).
// Online  = the SAME trace/cluster, but at each scheduling decision an external
//           agent chooses which policy (from a configured pool) to apply.
//
// This class exposes reset() / step(action) so an external agent (see
// tools/cqsim_online.py) can drive it exactly like a Gym/Gymnasium environment.
// See docs/CQTwin_ONLINE_SIMULATION.md §8 for the full protocol.
// ─────────────────────────────────────────────────────────────────────────────

#include <climits>
#include <cstddef>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "../simulation/legacy_dispatch.h"
#include "../simulation/simulator.h"
#include "job_rule.h"
#include "run_recording.h"
#include "user_book.h"
#include "../../io/node_events_reader.h"
#include "../../io/job_power_reader.h"
#include "../../core/job.h"
#include "../../core/policy.h"
#include "../../core/python_random.h"

// Reward objective (the user's optimization target).
enum class RewardType {
    NegAvgWaitDelta,  // −(avg wait, in hours, of jobs that started since last step)
    NegWaitDelta,     // −(total wait, in hours, accrued by jobs that started since last step)
    Util,             // instantaneous utilization at the new decision point
    Constant          // 0.0 (use info[] to compute a custom reward externally)
};

RewardType parse_reward_type(const std::string& s);

// Workload source: the process either reads the whole trace up front (Trace) or
// receives jobs one event at a time over the wire (Stream). These are the
// "workload source" — orthogonal to SimMode (the "simulation semantics",
// Normal/Perfect). Do not conflate the two `mode` knobs.
enum class WorkloadMode { Trace, Stream };

WorkloadMode parse_workload_mode(const std::string& s);

// Result of advancing the event loop toward the next agent decision.
//   Decision — stopped at a scheduling cycle with a non-empty queue; step() next.
//   Waiting  — stream mode only: reached the client-asserted horizon frontier
//              with no more provable-complete events; feed more then advance.
//   Terminal — the simulation is fully drained (trace exhausted / stream ended).
//   Call     — the agent wants to be asked now (Calls); whether or not a job could be chosen.
enum class AdvanceResult { Decision, Waiting, Terminal, Call };

// What the agent decides at each decision point.
//   Policy — which policy of the pool orders the queue this cycle (the default).
//   Job    — which waiting job goes next (CQLab). If it fits it starts, and the
//            agent is asked again at the same instant while jobs are waiting; if
//            not, it gets the reservation and the others backfill around it.
enum class ActionSpace { Policy, Job };

// An action of ActionSpace::Job.
struct JobAction {
    int              job_id = -1;    // the job to run next; < 0 = wait for the next event
    std::string      allocator;      // places this job; empty = the run's own
    std::vector<int> nodes;          // or the exact nodes to use, in order of preference
};

// What an agent chose, in force until it chooses again (CQLab's dialogue.py).
struct Selection {
    std::vector<JobAction> first;         // these jobs before all others, in this order
    bool                   only = false;  // and nobody else
    std::optional<JobRule> rule;          // who goes after them: the lowest value; without one the oldest
    long                   lots = -1;     // or by lot, as random.Random(lots) would
    std::string            allocator;     // places whoever has no placement of its own
};

// When the agent is asked. Any of these; several at one instant are one question. It is asked once all that
// happens at that instant is known: before the next job is chosen, or, for `when`, after the instant is over.
struct Calls {
    enum Why : unsigned { Timer = 1, Sent = 2, Ended = 4, Cut = 8, Nodes = 16, When = 32, Stuck = 64 };
    double   every = 0;                   // seconds between questions at fixed times; 0: none
    double   gap = 0;                     // at least so long after the last question; what happens meanwhile waits
    unsigned kinds = 0;                   // Sent | Ended | Cut | Nodes
    std::vector<JobRule> when;            // each when it turns true
};

// One entry in the discrete action pool.
struct PoolEntry {
    std::string          type;                 // "fcfs", "sjf", "wfp3", ...
    int                  window_size = INT_MAX;
    LegacyDispatchConfig backfill{};           // { backfill, backfill_mode }
};

// One policy's bounded-horizon projection from the current decision point.
struct Projection {
    std::string policy;
    double      avg_wait       = 0.0;  // over queued jobs that started within horizon
    int         jobs_started   = 0;    // queued jobs that began running within horizon
    int         jobs_completed = 0;    // queued jobs that finished within horizon
    int         queue_measured = 0;    // queue size at the decision point
};

struct OnlineEnvConfig {
    WorkloadMode workload_mode  = WorkloadMode::Trace;  // trace replay vs event stream
    std::string swf_path;                      // required for Trace; unused for Stream
    int         total_procs     = 0;           // Trace: 0 => inferred; Stream: required
    SimMode     mode            = SimMode::Normal;
    int         max_submits     = INT_MAX;
    int         start_job_index = 0;

    std::vector<PoolEntry> pool;               // the discrete action set

    RewardType reward = RewardType::NegAvgWaitDelta;

    int     queue_window             = 32;     // max queued jobs exposed in obs
    bool    users_obs                = false;  // say of each waiting job how its user stands (user_book.h)
    double  usage_half_life          = 86400;  // seconds after which past use counts half
    bool    queue_brief              = false;  // list waiting jobs by number only
    std::optional<SimTime> clock;              // seconds after Monday, midnight, of the trace's time 0: hourly values and the hour of
                                               // the day then follow the trace's calendar. Without, every episode begins at midnight
    bool    queue_changes            = false;  // say of a waiting job what stays the same only once (docs: build_queue_changes)
    bool    running_obs              = true;   // list the running jobs in obs (their number is there anyway)
    bool    include_advisory         = false;  // include per-pool projections in obs
    SimTime advisory_horizon_seconds = 86400;
    int     advisory_interval        = 1;      // compute projections every Nth decision

    bool    randomize_start = false;           // vary trace slice per reset()

    std::string advisory_csv;                  // if set (+include_advisory): per-cycle
                                               // projection log written by the engine

    // Placement (optional): a described system ("system" / "system_path" in the
    // config) replaces the single pool; total_procs then comes from it. Rollouts
    // fork the same placement state, so projections are placement-aware too.
    std::shared_ptr<const SystemModel> system;
    std::string allocator;                     // empty = the system's own choice
    // Power (only if the system's nodes declare watts): the system's settings
    // with the config's "power_cap_watts" / "idle_shutdown_seconds" /
    // "boot_seconds" applied. Unset = the system's own.
    std::optional<PowerConfig> power;
    // Node failures, maintenance and reservations ("node_events"; system only).
    // Advisory rollouts know of announced windows but cannot foresee failures.
    NodeEvents node_events;

    // Measured power per job ("job_power_path"; trace mode, system with power).
    std::string job_power_path;

    ActionSpace action_space = ActionSpace::Policy;
    LegacyDispatchConfig job_backfill{true, 1, 0};   // Job actions: what happens around a job that has to wait
    bool performance = true;                         // use the system's performance model, if it has one
    bool exact_planning = false;                     // Simulator::set_exact_planning; and backfilled jobs are placed as the action says
    bool send_again = false;                         // Simulator::set_send_again
    long go_on = 0;                                  // > 0: of this many jobs the last is the last that counts. The episode is over when those
                                                     // that count (mark()) have ended or were turned away;
                                                     // the others only keep the machine busy. Failures then go on for longer, too
    bool feedback = false;                           // jobs that follow another wait for it (core/followers.h); trace mode
    bool machine_obs = false;                        // describe the machine (power, network, heat) in obs
    bool record_links = true;                        // and in it every link's load at every change
    bool record = false;                             // keep a recording of each episode (needs a system)

    // config_path lets a relative "system_path" resolve beside the config file.
    static OnlineEnvConfig from_json(const nlohmann::json& j,
                                     const std::string& config_path = "");
    static OnlineEnvConfig from_file(const std::string& path);
};

class OnlineEnv {
public:
    explicit OnlineEnv(OnlineEnvConfig config);

    // gym-style API. Both return JSON (see doc §8.5/§8.7). Every transition
    // return carries a "status" field: "decision" | "waiting_for_events" |
    // "terminal" (trace mode never yields "waiting_for_events").
    nlohmann::json reset();          // { "obs":..., "status":.., "info":... }
    nlohmann::json step(int action); // { "obs":.., "reward":.., "done":.., "status":.., "truncated":.., "info":.. }
    nlohmann::json step(const JobAction& action);   // ActionSpace::Job
    // Many decisions at once, made here: always the job with the lowest value of
    // `rule` (nullptr: the oldest), until the end or until `started` jobs have begun
    // (0: no such limit). Every waiting job is considered, whatever queue_window
    // says. Returns what the last step would, with info.since = the tallies of all
    // of them together and info.steps.
    // From now on, what one user may have running at once (0: no limit). Jobs held
    // back by it are not offered, and no decision is asked while all are.
    // Returns the observation; if every waiting job is held back now, the one after
    // enough has ended, with info.since = the tallies until then.
    nlohmann::json limit_users(int jobs, int procs);
    // With `arrived` >= 0 it also stops at the moment the trace sends that job (0 = the
    // first), which is the same on every machine.
    // With `lots` the job is drawn by lot instead, as Python's random.Random(lots) would.
    nlohmann::json run(const JobRule* rule, const std::string& allocator, long started, long arrived = -1, long lots = -1);
    // The same for an agent that is asked now and then (Calls) and whose selection holds in between:
    //   ask_when  from now on, at these moments; the first at fixed times is `every` from now
    //   select    from now on, this. Looks at the queue again at once if that can change anything
    //   go        on, until the next question, the end, `started` jobs have begun (0: no such limit), or the time `until`:
    //             the agent is still thinking then, questions wait. Returns what run() does, with info.call: {"why", "news"}
    void ask_when(Calls calls);
    void select(Selection s);
    nlohmann::json go(long started, std::optional<SimTime> until);
    ActionSpace action_space() const { return config_.action_space; }
    // What counts, from now on: jobs number `first` to `last` of those sent (0 is the first),
    // except what has started by now and, of the rest, the first `skip`. With `count` > 0
    // `last` moves so that exactly that many count, as far as there are jobs. outcomes() and recording() then say which these are. And
    // the machine is measured from when `first` is due, or now if that is later, until `last`
    // is due, an hour at least; or until the episode ends.
    void mark(long first, long last, long skip = 0, long count = 0);
    // Both ends of that: {"from": .., "to": ..}, each {time, energy_j, cost, co2_g, work_node_s};
    // and "turned_away", how many of the jobs up to `last` were.
    // Work is what jobs got done, in node seconds at full speed, also those still running.
    nlohmann::json marks() const;
    // How each finished job of the episode fared, in the order they ended: one
    // column per fact. Cheap enough to ask after every episode.
    nlohmann::json outcomes() const;
    // The episode so far, to play back (run_recording.h); needs "record": true.
    nlohmann::json recording() const;

    // Stream-mode ingestion (workload_mode == Stream). See docs/live-adapter.md.
    //   submit_jobs   — register one or a batch of jobs; returns
    //                   { "accepted":[ids], "rejected":[{"job_id":..,"reason":..}] }.
    //                   Never advances the clock; never throws on a bad job.
    //   stream_advance — client asserts no further events with time <= until;
    //                    advances the sim up to `until` and returns a transition.
    //   stream_end     — no more jobs ever; runs out remaining decisions to term.
    nlohmann::json submit_jobs(const nlohmann::json& msg);
    nlohmann::json stream_advance(SimTime until);
    nlohmann::json stream_end();

    int  action_count()               const { return static_cast<int>(config_.pool.size()); }
    bool done()                       const { return done_; }
    int  policy_index(const std::string& type) const;  // -1 if not in pool

    // Read-only access to the underlying simulator (e.g. per-job start times for
    // fidelity checks against the offline Driver). Valid after reset().
    const Simulator& simulator() const { return *sim_; }

    // Observe the live simulator's allocations (placement only). Applied to the
    // simulator of every episode from the next reset() on; never to rollouts.
    void set_allocation_observer(Simulator::AllocationObserverFn fn) {
        allocation_observer_ = std::move(fn);
    }
    // Likewise for the live simulator's power draw (systems with power only).
    void set_power_observer(Simulator::PowerObserverFn fn) {
        power_observer_ = std::move(fn);
    }

    // Number of this-episode jobs whose submit_time is strictly after the current
    // sim time — i.e. future arrivals that must NOT be visible to a projection
    // fork taken now. Used by the fork-visibility audit.
    int pending_arrivals() const;

private:
    void           build_sim();
    // JIT submit injection, bounded by min(next event, next pending submit, horizon).
    void           inject_due_submits(std::optional<Event> next_ev, SimTime horizon);
    AdvanceResult  advance_to_decision();      // horizon-bounded; see AdvanceResult
    SimTime        stream_horizon() const;     // +inf (trace/ended), else asserted-until
    nlohmann::json observe_after_advance(AdvanceResult r);  // sets done_/at_decision_, builds obs
    static const char* status_string(AdvanceResult r);
    void           dispatch_with(Simulator& s, SimTime t,
                                 SchedulerPolicy* policy,
                                 const LegacyDispatchConfig& bf) const;
    nlohmann::json build_obs();                // computes/caches projections if enabled
    nlohmann::json job_facts(int id) const;    // of a waiting job what stays the same while it waits
    nlohmann::json build_queue_changes(bool users, bool limited);
    nlohmann::json build_pool_json()       const;
    nlohmann::json build_machine_json()    const;
    nlohmann::json take_step(const std::string& committed);   // fires the pending cycle and reports
    struct StepFacts { SimTime before = 0, now = 0; int started = 0; double waited = 0; AdvanceResult ended = AdvanceResult::Terminal; };
    StepFacts      perform_step(bool act = true);             // ... the first half of it: delta_, totals_, done_. Without `act`: only let time pass
    nlohmann::json report_step(const StepFacts& f);           // ... the second
    void           check_action(const JobAction& action) const;
    void           check_place(const std::string& allocator) const;
    std::pair<double, double> waiting_in_all() const;
    int            lowest(const JobRule& rule);               // the waiting job `rule` puts first
    void           look_at_machine(const JobRule& rule, JobRule::Values& v) const;      // what it may name of the machine
    JobAction      selected();                                // who goes next by selection_
    SimTime        next_call() const;                         // when the agent is to be asked, as far as is known; +inf: not yet
    void           note_event(const Event& e, std::size_t refused);                     // for questions and news
    void           note_conditions();                         // has one of calls_.when turned true?
    void           due(SimTime t, unsigned why) { due_why_ |= why; due_at_ = std::min(due_at_, t); }
    int            oldest() const;                            // the first one that no limit holds back, or -1
    void           set_clock(SimTime seconds);
    void           look_at_users();                           // book_ and turns_ as of now
    void           dispatch_job(Simulator& s, SimTime t);     // the callback of ActionSpace::Job
    void           note_loss(const JobPerfRecord& record);    // into losses_
    void           meter_power(SimTime now);                  // energy, cost and carbon up to `now`
    Projection     project_policy(const PoolEntry& entry, SimTime deadline) const;
    void           compute_projections();      // fills last_projections_ for this decision
    void           write_advisory_rows(int cycle, SimTime t, const std::string& committed);
    nlohmann::json episode_summary()       const;

    OnlineEnvConfig     config_;
    std::vector<SimJob> jobs_all_;             // trace loaded once

    std::unique_ptr<Simulator>                    sim_;
    Simulator::AllocationObserverFn               allocation_observer_;
    Simulator::PowerObserverFn                    power_observer_;
    std::unique_ptr<RunRecording>                 recording_;   // only with config_.record
    std::vector<std::unique_ptr<SchedulerPolicy>> pool_policies_;

    std::vector<SimJob> episode_jobs_;   // sorted, shifted slice for this episode
    std::vector<SimTime> arrivals_;                           // when the trace sends each of them, followers included
    std::unordered_map<int, int> order_;                      // job -> its place in that list
    std::size_t         submit_cursor_ = 0;  // next job to inject (JIT)

    // Dispatch control: set just before stepping a pending SchedulingCycle so
    // the (single, persistent) callback applies the agent-chosen policy.
    SchedulerPolicy*     active_policy_ = nullptr;
    JobAction            active_job_;                 // ActionSpace::Job
    bool                 active_job_started_ = false;
    LegacyDispatchConfig active_backfill_{};

    int  step_index_    = 0;
    bool done_          = true;
    bool at_decision_   = false;               // true iff a decision is pending (step() legal)
    int  episode_count_ = 0;
    std::unordered_set<int> started_ids_;      // jobs already counted as started

    // Stream-mode frontier state (unused in Trace mode).
    //   asserted_until_ — highest T the client has proven complete (nullopt = none
    //                     asserted yet); the sim may never advance past it. Also the
    //                     rejection frontier: a submit_time <= asserted_until_ would
    //                     rewrite already-settled history and is rejected.
    //   stream_ended_   — stream_end received; horizon becomes +inf (run to term).
    //   known_ids_      — every job id ever accepted this episode (duplicate guard).
    std::optional<SimTime>  asserted_until_;
    bool                    stream_ended_ = false;
    std::unordered_set<int> known_ids_;

    // Incremental completed-job aggregation. completed_jobs_ is append-only, so
    // both the reward accounting (step) and the avg-wait metric (build_obs) fold
    // only the NEW tail each cycle instead of rescanning all completions — the
    // difference between O(N) and O(N^2) over a full trace. Folding in index
    // order keeps the running sums bit-identical to the old from-scratch loops.
    std::size_t completed_note_cursor_  = 0;   // step(): tail folded into started_ids_
    std::size_t completed_agg_cursor_   = 0;   // build_obs(): tail folded into avg wait
    double      completed_agg_wait_sum_ = 0.0; // running sum of (start - submit)
    std::size_t completed_agg_count_    = 0;   // completed jobs with a valid start

    // What a step cost and achieved, for rewards computed by the agent. Reset
    // at every step; totals_ runs over the episode.
    struct Tally {
        double wait_s = 0, bsld10 = 0, energy_j = 0, cost = 0, co2_g = 0;
        double extra_node_s = 0;      // node seconds beyond nominal (performance model)
        double redone_node_s = 0;     // node seconds of runs that a failure cut short
        long   started = 0, finished = 0, timeouts = 0, restarts = 0;
    };
    struct Mark { SimTime time = -1; double energy_j = 0, cost = 0, co2_g = 0, work_node_s = 0; };
    Mark   metered_;                                  // all that was metered since reset(); its time is not used
    double finished_work_ = 0;                        // node seconds at full speed of the jobs that ended
    Mark   from_, to_;
    std::optional<SimTime> from_at_, to_at_;          // when they are due
    std::unordered_set<int> before_;                  // jobs started when mark() was called
    long   first_counted_ = 0, last_counted_ = -1;    // -1: mark() was not called
    std::size_t counted_cursor_ = 0, counted_rejected_ = 0;
    long   to_count_ = 0, counted_over_ = 0;          // how many count, and those of them that ended or were turned away
    Mark   machine_at(SimTime t);
    void   measure_by(std::optional<SimTime> next);  // from_ and to_, if due before the next event; nullopt: the end
    bool   counts(int id) const;
    bool   all_counted();
    static nlohmann::json tally_json(const Tally& t);
    static void add(Tally& to, const Tally& t);
    Tally   delta_, totals_;
    // Node seconds each job lost, by cause: busy network, slow or hot nodes, busy
    // file system, the whole machine being slow. Over all its runs.
    struct Loss { double network = 0, nodes = 0, files = 0, machine = 0, redone = 0; int timeouts = 0, restarts = 0; };
    Selection               selection_;
    std::optional<Calls>    calls_;
    SimTime                 last_call_ = 0, tick_ = 0, due_at_ = kNever;                // tick_: the next fixed time
    unsigned                due_why_ = 0;
    std::vector<char>       was_true_, turned_;               // of each calls_.when: at the last look; since the last question
    bool                    look_again_ = false, answered_ = false, cut_now_ = false;   // conditions may have changed; a selection waits for its first cycle
    std::optional<SimTime>  until_;                           // go(): the agent thinks until then
    struct News { std::vector<int> sent, started, ended, cut; int down = 0, up = 0; bool notice = false; };
    News                    news_;                            // since the last question
    static constexpr SimTime kNever = std::numeric_limits<SimTime>::infinity();
    std::unordered_map<int, int> nodes_used_;
    std::unordered_map<int, Loss> losses_;
    UserBook book_;
    struct Turn { int user = 0, before = 0; };                // index into book_; its user's jobs waiting longer
    SimTime        clock_ = 0;                                // ... of this episode's time 0, within the week
    std::shared_ptr<const SystemModel> timeless_;             // the system as it was read, before any clock
    int            drawn();                                   // a waiting job by lot
    std::optional<PythonRandom> dice_;
    std::vector<Turn> turns_;                                 // in the order of the queue
    std::unordered_map<int, std::pair<SimTime, SimTime>> told_;   // queue_changes: the jobs the client knows, with when they were sent and the time they ask for
    SimTime metered_until_ = 0;
    double  metered_watts_ = 0;

    std::vector<Projection> last_projections_; // projections for the current decision
    std::ofstream           advisory_file_;    // per-cycle projection log (optional)
};
