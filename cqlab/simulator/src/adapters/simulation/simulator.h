#pragma once

#include <vector>
#include <deque>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <array>
#include <map>
#include <functional>
#include <optional>
#include <memory>
#include <stdexcept>
#include <string>

#include "end_times.h"
#include "event.h"
#include "maintenance.h"
#include "../../core/followers.h"
#include "../../core/job.h"
#include "../../core/node.h"
#include "../../core/node_window.h"
#include "../../core/sim_time.h"
#include "../../core/system_model.h"
#include "../../perf/performance.h"
#include "../../placement/allocator.h"
#include "../../power/power_state.h"

enum class SimMode {
    Normal,   // scheduler sees requested walltime; jobs still end at runtime
    Perfect   // scheduler sees runtime as walltime; jobs still end at runtime
};

SimMode parse_sim_mode(const std::string& raw_mode);
const char* sim_mode_name(SimMode mode);

class Simulator {
public:
    // ── Construction ─────────────────────────────────────────────────────────
    Simulator(std::vector<SimJob> jobs,
              std::vector<NodeInfo> nodes,
              SimMode mode,
              const std::string& log_dir = "");

    // ── Copy / Move ──────────────────────────────────────────────────────────
    // get_copy: creates an isolated snapshot of simulator state.
    // enable_logging=false for lightweight copies with no file I/O.
    Simulator get_copy(bool enable_logging = true) const;

    // get_projection_copy: an isolated snapshot for a bounded-horizon *rollout*
    // (advisory projection) that starts the append-only history structures
    // (completed_jobs_, first_start_times_, completed_end_times_) EMPTY instead
    // of copying them. Those are never read for pre-fork jobs during a rollout —
    // backfill reads only running jobs' end times, and the rollout writes its own
    // start/completion entries for the jobs it advances — so a rollout on this
    // copy is identical to one on a full get_copy() (guarded by
    // tests/test_online_projection_copy.cpp), but the copy is O(running) instead
    // of O(completed) = O(N). Never logs. Do NOT use where pre-fork job history
    // must be readable (e.g. scenario_preview keeps get_copy()).
    Simulator get_projection_copy() const;
    Simulator(Simulator&&) noexcept = default;
    Simulator& operator=(Simulator&&) noexcept = default;

    // ── Event injection ──────────────────────────────────────────────────────
    void create_submit_event(SimTime time, int job_id);
    void create_scheduling_cycle_event(SimTime time);

    // Register job data without creating a Submit event.
    // Used by Driver for JIT submission: job metadata must be available before
    // the corresponding Submit event fires and the scheduling callback runs.
    void register_job(const SimJob& job);

    // Jobs submitted when another one has ended (core/followers.h). They are
    // unknown to the simulation until then; rollouts never learn of them.
    void set_followers(Followers followers) { followers_ = std::move(followers); }
    // Plan by the book. Off, plans are made as CQSim and CQLab up to 0.13 made them:
    //   - after each event, not once for each instant when all that happens at it is
    //     known: a job could slip ahead on the nodes of the first of two that end together;
    //   - in conservative backfilling, where jobs ask for GPUs or the machine has
    //     partitions, with places for the first 20 waiting jobs only;
    //   - and, though not a matter of plans, a crowded link or file system could carry
    //     more than its bandwidth (PerfState::keep_to_bandwidth).
    // To be set before set_performance.
    void set_exact_planning(bool yes) { exact_planning_ = yes; }
    bool exact_planning() const { return exact_planning_; }
    // Those submitted so far, in that order.
    const std::vector<int>& submitted_followers() const { return submitted_followers_; }

    // Inject a SchedulingCycle event at the current time.
    // Useful when a scheduling policy needs to force reconsideration.
    void inject_scheduling_cycle();

    // ── Event stepping ───────────────────────────────────────────────────────
    Event                  step();
    // Let time pass until `t`, before which nothing may be due: somebody looks at the machine then.
    void                   wait_until(SimTime t);
    std::optional<Event>   peek()          const;
    std::vector<Event>     kpeek(int k)    const;
    bool                   has_events()    const;
    bool                   is_done()       const;

    // ── Job queue access / reordering ────────────────────────────────────────
    // Policies may inspect and rewrite the queue directly before calling step().
    const std::deque<int>& get_job_queue()                          const;
    void                   sort_job_queue(const std::deque<int>& new_order);

    // ── Scheduling callback ──────────────────────────────────────────────────
    // Called on every SchedulingCycle event.
    // Signature: void fn(Simulator& sim, SimTime current_time)
    // Leave unset for pure event replay / snapshot stepping.
    using SchedulingCycleFn = std::function<void(Simulator&, SimTime)>;
    void set_scheduling_callback(SchedulingCycleFn fn);

    // ── Simulator configuration ──────────────────────────────────────────────
    void set_mode(SimMode mode);
    void set_backfilling(bool enabled);
    void set_logging(bool enabled);
    bool is_logging_enabled() const;

    // ── Maintenance ──────────────────────────────────────────────────────────
    void add_maintenance_windows(const std::vector<MaintenanceWindow>& windows);
    void append_maintenance_windows(const std::vector<MaintenanceWindow>& windows);
    SimTime next_maintenance_start() const;
    bool maintenance_active()     const { return maintenance_active_; }

    // ── Helpers exposed for scheduling callbacks and MCTS ────────────────────
    // `chooser` places this one job instead of the simulator's allocator.
    bool            try_start_job(int job_id, SimTime current_time, bool is_backfill = false,
                                  const Allocator* chooser = nullptr);
    int             available_procs()            const;
    int             total_procs()                const;
    const SimJob&   get_job(int job_id)          const;
    SimTime         job_start_time(int job_id)   const;
    SimTime         job_end_time(int job_id)     const;
    SimTime         current_time()               const;
    SimMode         mode()                       const;
    int             sim_id()                     const;
    SimTime         job_duration_for(int job_id) const;
    SimTime         job_walltime_for(int job_id) const;

    // ── Backfill helpers ─────────────────────────────────────────────────────
    SimTime earliest_start_time(int procs_needed) const;
    SimTime get_job_end_time(int job_id)          const;
    int     calculate_free_procs_at(SimTime time) const;

    // ── Stats ────────────────────────────────────────────────────────────────
    const std::vector<int>& completed_jobs() const;
    const std::vector<int>& running_jobs()   const;

    // ── Node access ──────────────────────────────────────────────────────────
    const std::vector<NodeInfo>& nodes() const;

    // ── Placement (optional) ─────────────────────────────────────────────────
    // Without placement the simulator keeps the legacy model: a job must fit on
    // ONE node, and every shipped config uses a single "cluster" pool node. With
    // it, nodes_ mirrors `system` one-to-one and every start goes through the
    // allocator, so each running job holds an explicit node list.
    //
    // Call before any job starts. `system` must describe exactly the nodes this
    // simulator was constructed with (SystemModel::make_nodes()).
    void set_placement(std::shared_ptr<const SystemModel> system,
                       std::shared_ptr<const Allocator>   allocator);
    // Where jobs ran on the real machine (a replay). A job listed here starts
    // on those nodes when they are free for it; otherwise, and for every job
    // not listed, the allocator chooses as usual.
    void set_recorded_placement(std::shared_ptr<const RecordedPlacement> recorded) {
        recorded_placement_ = std::move(recorded);
    }
    // Job starts that used the job's recorded nodes.
    long recorded_placement_starts() const { return recorded_starts_; }
    bool               has_placement() const { return system_ != nullptr; }
    const SystemModel* system()        const { return system_.get(); }
    const Allocator*   allocator()     const { return allocator_.get(); }
    // Another one from here on; returns the one before.
    std::shared_ptr<const Allocator> swap_allocator(std::shared_ptr<const Allocator> other) {
        std::swap(allocator_, other);
        return other;
    }

    // Nodes a running job occupies; nullptr if it is not running (or no placement).
    const Allocation* job_allocation(int job_id) const;

    // Procs a running job ties up: its allocation's total under placement (whole
    // nodes can exceed the request), otherwise the requested procs.
    int job_footprint_procs(int job_id) const;

    // Per-node free resources as an allocator sees them right now: all zero for
    // nodes that are not Online. Requires placement.
    const std::vector<Resources>& free_view() const { return free_view_; }

    // Start a job on a specific allocation (chosen by the backfill planner).
    // Fails, changing nothing, if any share no longer fits or the job would run
    // into an announced maintenance window. Requires placement.
    bool try_start_job_on(int job_id, const Allocation& allocation,
                          SimTime current_time, bool is_backfill = false);
    // The same on the first of `nodes` that hold the job (an agent's own choice).
    bool try_start_job_on_nodes(int job_id, const std::vector<int>& nodes, SimTime current_time);

    // Times a job fit the free proc count but the allocator found no placement
    // (fragmentation, contiguity, rack or per-node limits).
    long placement_blocked_count() const { return placement_blocked_; }

    // Observer for allocation changes: fn(job_id, time, allocation, started).
    // started=true when the job begins on those nodes, false when it gives them
    // back (finished or killed). Like the scheduling callback it is not carried
    // into copies, so rollouts never report.
    using AllocationObserverFn =
        std::function<void(int, SimTime, const Allocation&, bool)>;
    void set_allocation_observer(AllocationObserverFn fn);

    // ── Power (optional) ─────────────────────────────────────────────────────
    // Needs placement and a system whose nodes declare watts. From then on the
    // simulator tracks what the machine draws, and:
    //   - with a cap, a job starts only if IT power stays at or under it;
    //   - with idle shutdown, idle nodes power off after the configured time,
    //     starts prefer nodes that are still on, and a job placed on a
    //     powered-off node begins boot_seconds later (its nodes are held, and
    //     drawing power, from the moment it is placed).
    // Call before any job starts.
    void set_power(const PowerConfig& config);
    const PowerState* power() const { return power_ ? &*power_ : nullptr; }
    bool power_capped() const { return power_ && power_->config().has_cap(); }
    // Longest a job may hold its nodes before it runs (0 unless nodes power off).
    SimTime boot_margin() const { return power_ ? power_->config().boot_margin() : 0; }

    // What a running job means for the power budget; nullptr if not running
    // (or no power model).
    struct JobPower {
        double run   = 0.0;   // watts above idle, given back when it ends
        double sleep = 0.0;   // further watts saved once its nodes power off
    };
    const JobPower* job_power(int job_id) const;
    // How hard a job drives its nodes (PowerState): 1 unless its power is known.
    double job_intensity(int job_id) const;
    double job_intensity(const SimJob& job) const;   // needs the power model

    // Times a job had a placement but starting it would have broken the cap.
    long power_blocked_count() const { return power_blocked_; }

    // Jobs turned away at submission because they could never run under the
    // cap, even alone on the machine. (Left queued they would wait forever and
    // hold up everything behind them.)
    const std::vector<int>& rejected_jobs() const { return rejected_jobs_; }
    bool fits_power_cap(const SimJob& job) const;

    // Observer for every change in power draw: fn(time, state). Not carried
    // into copies.
    using PowerObserverFn = std::function<void(SimTime, const PowerState&)>;
    void set_power_observer(PowerObserverFn fn);

    // ── Performance (optional) ───────────────────────────────────────────────
    // With the system's performance model (perf/performance.h) a job's run time
    // depends on where it runs and on what runs beside it, and is settled only
    // when it ends. Needs placement, a system with `performance`, and normal
    // mode (with perfect run-time estimates there would be no estimate left to
    // be right). Call after set_power() and before any job starts.
    void set_performance();
    const PerfState* performance() const { return perf_ ? &*perf_ : nullptr; }
    // How long the job ran: the trace's run time unless performance is modelled.
    double job_run_seconds(int job_id) const;
    // fn(record) for every run that ended (not for runs cut short by a requeue),
    // and fn(time, state) after every change of conditions. Not copied.
    void set_perf_observers(std::function<void(const JobPerfRecord&)> finished,
                            std::function<void(SimTime, const PerfState&)> changed) {
        perf_finished_ = std::move(finished);
        perf_changed_  = std::move(changed);
    }

    // ── Queues (optional; from the system's "queues") ────────────────────────
    // A job's queue decides which nodes it may use, its limits and its rank.
    // Queues tied to different partitions, and queues bound to a reservation,
    // draw on separate node pools: their jobs never compete for nodes.
    int  job_queue(int job_id) const;          // index into system()->queues; -1 without queues
    int  job_pool(int job_id) const;           // 0 when there is a single pool
    bool has_pools() const;                    // more than one pool exists
    bool queue_is_full(int job_id) const;      // its queue's max_running is reached

    // What one user may have running at once; 0 = no limit. Someone with nothing
    // running may always start a job, however large. Jobs without a user are free.
    struct UserLimits { int jobs = 0; int procs = 0; };
    void set_user_limits(UserLimits limits) { user_limits_ = limits; }
    bool user_is_at_limit(int job_id) const;
    // Held back by either: it is not started, not backfilled and gets no reservation.
    bool held_by_limit(int job_id) const { return queue_is_full(job_id) || user_is_at_limit(job_id); }
    bool has_limits() const { return user_limits_.jobs > 0 || user_limits_.procs > 0 || (system_ && !system_->queues.empty()); }

    // ── Node windows (optional): failures, maintenance, reservations ─────────
    // See core/node_window.h. Call once, before the run starts. Needs placement.
    void add_node_windows(std::vector<NodeWindow> windows);
    const std::vector<NodeWindow>& node_windows() const;
    // Nothing is running or queued and only node-window events remain: the run
    // is over (window events past the last job would only stretch it).
    bool only_node_windows_left() const;

    // Which nodes a job may use if it starts at `start`: its queue's partition
    // or reservation, minus nodes an announced maintenance or reservation needs
    // before the job's walltime is up. restricts_nodes() says whether any node
    // is ruled out at all; mask_ineligible() zeroes those in an allocator view.
    bool restricts_nodes(const SimJob& job, SimTime start) const;
    // The same for a view that already holds only the nodes of the job's
    // partition: is anything else ruled out?
    bool restricts_nodes_within_partition(const SimJob& job, SimTime start) const;
    void mask_ineligible(const SimJob& job, SimTime start, std::vector<Resources>& view) const;
    // True while nodes are not interchangeable across the queue (pools or a
    // known window), so backfilling must plan on real nodes.
    bool has_node_restrictions() const;
    // For planners: nodes that are down for maintenance come back at a known
    // time (failed nodes do not: nobody knows when a repair is done).
    struct NodeReturn { SimTime time; int node; };
    std::vector<NodeReturn> known_node_returns() const;
    // Starts and ends of the windows the scheduler knows of, after `now`.
    std::vector<SimTime> known_window_times(SimTime now) const;
    bool node_down_until_known_time(int node) const;

    // Start a job now by requeueing running jobs, if its queue preempts and
    // preemptible jobs of lower-priority queues hold enough of its nodes.
    bool try_preempt_for(int job_id, SimTime current_time);

    // Why a running job lost its nodes and went back to the queue.
    enum class RequeueReason { Failure, Maintenance, Evicted, Preempted, TimeLimit };
    static const char* requeue_reason_name(RequeueReason r);

    struct SystemStats {
        long   failed_nodes       = 0;     // node failures that happened
        double node_down_seconds  = 0.0;   // failures and maintenance, summed over nodes
        long   requeues[5]        = {0, 0, 0, 0, 0};   // by RequeueReason
        double lost_node_seconds  = 0.0;   // work thrown away by requeues
        long   limit_blocked      = 0;     // starts refused by a queue's max_running
    };
    const SystemStats& system_stats() const { return stats_; }

    // A job that its walltime ends only because the machine slowed it has no result. With this
    // its user sends it again at that moment, asking for twice the time: it goes to the end of
    // the queue, its run is reported as a requeue (TimeLimit), and it is complete when it got
    // through. Off, it counts as complete. Needs the performance model.
    void set_send_again(bool yes) { send_again_ = yes; }
    // When a waiting job was last sent: the trace's time, unless it was sent again.
    SimTime job_sent(int job_id) const {
        const auto it = sent_again_.find(job_id);
        return it == sent_again_.end() ? jobs_->at(job_id).submit_time : it->second.first;
    }
    // The walltime it asked for at first.
    SimTime job_first_asked(int job_id) const {
        const auto it = sent_again_.find(job_id);
        return it == sent_again_.end() ? jobs_->at(job_id).walltime : it->second.second;
    }

    // Observer for requeues: fn(time, job, reason, nodes, lost_node_seconds).
    // Not carried into copies.
    using RequeueObserverFn = std::function<void(SimTime, int, RequeueReason, int, double)>;
    void set_requeue_observer(RequeueObserverFn fn);

    // Why rejected_jobs()[i] was turned away: "power_cap", "queue_limit",
    // "too_large", or "missed_reservation" (its queue's reservation ended
    // while it was still waiting).
    const std::string& rejection_reason(std::size_t i) const { return rejection_reasons_[i]; }

private:
    // ── Event handlers ───────────────────────────────────────────────────────
    void handle_submit(const Event& e);
    void release_followers(int job_id, SimTime time);     // job_id is over, one way or another
    void handle_resubmit(const Event& e);
    void handle_run(const Event& e);
    void handle_end(const Event& e);
    void handle_scheduling_cycle(const Event& e);
    void handle_sma(const Event& e);
    void handle_sms(const Event& e);
    void handle_sme(const Event& e);
    void handle_ums(const Event& e);
    void handle_ume(const Event& e);
    void handle_window_notice(const Event& e);
    void handle_window_start(const Event& e);
    void handle_window_end(const Event& e);

    // ── Default FIFO scheduling ──────────────────────────────────────────────
    void default_scheduling_cycle(SimTime current_time);

    // ── Internal helpers ─────────────────────────────────────────────────────
    void push_event(Event e);
    SimTime job_duration(const SimJob& job) const;
    bool blocked_by_announced_maintenance(int job_id, SimTime current_time) const;
    void commit_start(int job_id, SimTime current_time, bool is_backfill, SimTime boot_wait = 0);
    void schedule_end(int job_id, SimTime end);      // performance model: replaces any earlier End
    void settle_performance();                       // after anything that may have changed conditions
    void drop_dead_events();                         // signal steps nobody feels
    const Event& next_event() const;                 // of the queue and the moving ends; needs has_events()
    SimTime longest_run(const SimJob& job) const;    // how long it may hold its nodes
    bool memory_restricts(const SimJob& job) const {
        return job.mem_per_node_mb > 0 && system_->tracks_memory &&
               (system_->allocation == AllocationMode::Shared ||
                job.mem_per_node_mb > system_->least_node_memory_mb);
    }
    bool power_allows(int job_id, const Allocation& allocation);
    const std::vector<Resources>& powered_on_view(const std::vector<Resources>& base);
    const std::vector<Resources>* eligible_view(const SimJob& job, SimTime start);
    bool node_eligible(const SimJob& job, SimTime start, int node) const;
    const char* why_rejected(const SimJob& job) const;
    bool fits_empty_machine(const SimJob& job) const;
    mutable std::map<std::array<long, 5>, bool> fits_empty_;     // by what is asked for: it depends on nothing else
    void requeue_job(int job_id, SimTime time, RequeueReason reason);
    void set_window_node_state(int node);
    void commit_placed_start(int job_id, Allocation allocation,
                             SimTime current_time, bool is_backfill);
    void release_job_resources(int job_id, SimTime time);
    void refresh_placement_cache();
    void sync_placement_cache(int node);
    void kill_job(int job_id, SimTime resubmit_time);

    // ── Private copy constructor (used by get_copy / get_projection_copy) ────
    // reset_history=true starts the append-only history maps/vectors empty
    // (completed_jobs_, first_start_times_, completed_end_times_) for rollouts.
    Simulator(const Simulator& other, bool enable_logging, bool reset_history = false);

    // ── State ────────────────────────────────────────────────────────────────
    SimMode mode_;
    SimTime current_time_ = 0;

    // Jobs: shared across copies — read-only after construction (MCTS safe)
    std::shared_ptr<const std::unordered_map<int, SimJob>> jobs_;

    // Nodes: copied per instance (each copy tracks its own resource state)
    std::vector<NodeInfo> nodes_;

    // Event queue (min-heap: earliest time first, ties broken by priority)
    std::priority_queue<Event, std::vector<Event>, std::greater<Event>> event_queue_;

    // Wait queue (FIFO by default; can be reordered by MXTS or heuristic function)
    std::deque<int> job_queue_;

    // Tracking
    std::vector<int>              running_jobs_;
    std::vector<int>              completed_jobs_;
    std::unordered_map<int, SimTime> first_start_times_; // job_id -> first dispatch time
    std::unordered_map<int, SimTime> completed_end_times_;
    std::unordered_map<int, SimTime> end_times_;      // job_id → scheduled end time
    std::unordered_map<int, int>  job_to_node_;    // job_id → node index in nodes_ (legacy model)

    // Placement (null = legacy model). The system and allocator are immutable
    // and shared across copies; so is each job's allocation once made, which
    // keeps a projection copy O(running) pointer copies.
    std::shared_ptr<const SystemModel> system_;
    std::shared_ptr<const Allocator>   allocator_;
    std::unordered_map<int, std::shared_ptr<const Allocation>> job_alloc_;  // running jobs
    long                 placement_blocked_ = 0;
    std::shared_ptr<const RecordedPlacement> recorded_placement_;   // shared — immutable; null = none
    long                 recorded_starts_ = 0;
    // Kept in step with nodes_ so the hot paths never rescan every node:
    std::vector<Resources> free_view_;         // per node; zero unless Online
    int                    free_online_procs_ = 0;
    AllocationObserverFn alloc_observer_;

    // Performance (empty = not modelled). An End event is the job's current one
    // only if its serial is the one on record: ends move as conditions change.
    std::optional<PerfState>             perf_;
    EndTimes                             ends_;            // of running jobs; without a performance model they are in the event queue
    bool                                 signal_step_pending_ = false;
    std::unordered_map<int, double>      run_seconds_;     // finished jobs
    std::function<void(const JobPerfRecord&)>      perf_finished_;
    std::function<void(SimTime, const PerfState&)> perf_changed_;

    // Power (empty = not modelled). Copied with the simulator, so rollouts see
    // the same node power states.
    std::optional<PowerState>         power_;
    std::unordered_map<int, JobPower> job_power_;        // running jobs
    long                              power_blocked_ = 0;
    Followers                         followers_;
    std::vector<int>                  submitted_followers_;
    std::vector<int>                  rejected_jobs_;
    SimTime                           power_wakeup_at_ = -1;   // last cycle scheduled for a shutdown
    SimTime                           cap_wakeup_at_   = -1;   // last cycle scheduled for a cap rise
    int                               cap_idle_wakeups_ = 0;   // such cycles in a row with nothing running
    static constexpr int              kMaxIdleCapWakeups = 2000;
    mutable std::unordered_map<SimTime, double> cap_window_cache_;   // run length -> best cap (not copied)
    double cap_a_job_can_count_on(const SimJob& job) const;
    std::vector<Resources>            powered_on_view_;  // scratch
    PowerObserverFn                   power_observer_;
    std::vector<std::string>          rejection_reasons_;   // parallel to rejected_jobs_

    // Queues and node windows (all empty = not used).
    std::shared_ptr<const std::vector<NodeWindow>> windows_;       // immutable, shared
    std::vector<std::vector<int>> queue_reservations_;   // per queue: its reservation windows
    std::vector<int>              known_windows_;        // announced and not yet over
    std::size_t                   window_events_left_ = 0;   // NWN / NWS / NWE still in the heap
    std::vector<char>             window_active_;        // per window: between start and end
    std::vector<int>              down_count_;           // per node: windows holding it down
    std::vector<int>              failed_count_;         // per node: failures among those
    std::vector<int>              queue_running_;        // per queue: jobs running
    UserLimits                    user_limits_;
    std::unordered_map<long long, std::pair<int, int>> user_running_;   // user -> jobs and procs running
    void count_user(int job_id, int sign);
    bool                          blind_to_failures_ = false;   // rollouts cannot foresee failures
    SystemStats                   stats_;
    std::vector<Resources>        eligible_view_;        // scratch
    mutable std::vector<char>     allowed_scratch_;      // scratch for mask_ineligible
    RequeueObserverFn             requeue_observer_;
    bool                          send_again_ = false;
    std::unordered_map<int, std::pair<SimTime, SimTime>> sent_again_;   // job -> when last, and its first walltime

    // Scheduling
    SchedulingCycleFn callback_;
    bool    exact_planning_ = false;
    SimTime plan_due_ = -1;              // the instant a plan is waiting for, or -1
    bool              backfilling_enabled_ = false;

    // Logging
    std::string log_dir_;
    int         sim_id_ = -1;
    bool        logging_ = false;

    // Maintenance
    std::vector<MaintenanceWindow>   maintenance_windows_;
    std::optional<MaintenanceWindow> announced_maintenance_;
    bool                             maintenance_active_ = false;
    // End events still in the heap for runs that were killed. A job killed
    // twice before its first stale End fires has two, hence a multiset.
    std::unordered_multiset<int>     cancelled_end_events_;
};
