#include "simulator.h"
#include "power_budget.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cctype>
#include <limits>
#include <atomic>

static std::atomic<int> next_sim_id_{0};
static std::atomic<long long> next_event_serial_{0};

SimMode parse_sim_mode(const std::string& raw_mode) {
    std::string mode = raw_mode;
    std::transform(mode.begin(), mode.end(), mode.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (mode == "perfect")
        return SimMode::Perfect;
    if (mode == "real" || mode == "prediction")
        return SimMode::Normal;
    return SimMode::Normal;
}

const char* sim_mode_name(SimMode mode) {
    switch (mode) {
        case SimMode::Normal:
            return "normal";
        case SimMode::Perfect:
            return "perfect";
    }
    return "normal";
}

// ── Public constructor ────────────────────────────────────────────────────────

Simulator::Simulator(std::vector<SimJob> jobs, std::vector<NodeInfo> nodes,
                     SimMode mode, const std::string& log_dir)
    : mode_(mode),
      nodes_(std::move(nodes)),
      log_dir_(log_dir),
      sim_id_(next_sim_id_.fetch_add(1)),
      logging_(!log_dir.empty())
{
    auto job_map = std::make_shared<std::unordered_map<int, SimJob>>();
    for (auto& j : jobs)
        job_map->emplace(j.id, std::move(j));
    jobs_ = std::move(job_map);

    for (const auto& [id, job] : *jobs_)
        push_event({EventType::Submit, job.submit_time, id});
}

// ── Private copy constructor (used by get_copy) ───────────────────────────────

Simulator::Simulator(const Simulator& other, bool enable_logging, bool reset_history)
    : mode_(other.mode_),
      current_time_(other.current_time_),
      jobs_(other.jobs_),               // shared — no deep copy
      nodes_(other.nodes_),             // copied — independent resource state
      event_queue_(other.event_queue_),
      job_queue_(other.job_queue_),
      running_jobs_(other.running_jobs_),
      // completed_jobs_, first_start_times_, completed_end_times_ are the only
      // append-only (O(N)) structures; they are assigned in the body so a
      // projection copy (reset_history=true) can skip the O(N) copy entirely.
      end_times_(other.end_times_),         // O(running): erased on job End
      job_to_node_(other.job_to_node_),     // O(running): erased on job End
      system_(other.system_),               // shared — immutable
      allocator_(other.allocator_),         // shared — stateless
      job_alloc_(other.job_alloc_),         // O(running) shared_ptr copies
      placement_blocked_(other.placement_blocked_),
      recorded_placement_(other.recorded_placement_),
      recorded_starts_(other.recorded_starts_),
      free_view_(other.free_view_),
      free_online_procs_(other.free_online_procs_),
      perf_(other.perf_),
      ends_(other.ends_),
      signal_step_pending_(other.signal_step_pending_),
      power_(other.power_),
      job_power_(other.job_power_),
      power_blocked_(other.power_blocked_),
      rejected_jobs_(other.rejected_jobs_),
      exact_planning_(other.exact_planning_),
      plan_due_(other.plan_due_),
      power_wakeup_at_(other.power_wakeup_at_),
      cap_wakeup_at_(other.cap_wakeup_at_),
      cap_idle_wakeups_(other.cap_idle_wakeups_),
      rejection_reasons_(other.rejection_reasons_),
      windows_(other.windows_),
      queue_reservations_(other.queue_reservations_),
      known_windows_(other.known_windows_),
      window_events_left_(other.window_events_left_),
      window_active_(other.window_active_),
      down_count_(other.down_count_),
      failed_count_(other.failed_count_),
      queue_running_(other.queue_running_),
      user_limits_(other.user_limits_),
      user_running_(other.user_running_),
      // A rollout must not know when nodes will fail.
      blind_to_failures_(other.blind_to_failures_ || reset_history),
      stats_(other.stats_),
      // power_observer_ deliberately not copied either.
      // alloc_observer_ deliberately not copied (same reason as callback_).
      // Search / rollout snapshots must not retain the driver's scheduling
      // callback, otherwise stepping a SchedulingCycle inside MCTS re-enters
      // policy scheduling recursively.
      callback_(),
      backfilling_enabled_(other.backfilling_enabled_),
      log_dir_(enable_logging ? other.log_dir_ : ""),
      sim_id_(next_sim_id_.fetch_add(1)),
      logging_(enable_logging && !other.log_dir_.empty()),
      maintenance_windows_(other.maintenance_windows_),
      announced_maintenance_(other.announced_maintenance_),
      maintenance_active_(other.maintenance_active_),
      cancelled_end_events_(other.cancelled_end_events_),
      send_again_(other.send_again_),
      sent_again_(other.sent_again_)
{
    // Full copy: replicate the append-only history so callers that read past
    // job start/end times (e.g. scenario_preview) see the complete record.
    // Projection copy: leave them empty — a bounded rollout never reads pre-fork
    // history (it writes its own for the jobs it advances), so this is behaviour-
    // identical for the projection while making the copy O(running) not O(N).
    // Nor does a rollout know what users will send next.
    if (!reset_history) {
        followers_           = other.followers_;
        submitted_followers_ = other.submitted_followers_;
        completed_jobs_      = other.completed_jobs_;
        first_start_times_   = other.first_start_times_;
        completed_end_times_ = other.completed_end_times_;
        run_seconds_         = other.run_seconds_;
    }
}

// ── get_copy ──────────────────────────────────────────────────────────────────

Simulator Simulator::get_copy(bool enable_logging) const {
    return Simulator(*this, enable_logging);
}

Simulator Simulator::get_projection_copy() const {
    return Simulator(*this, /*enable_logging=*/false, /*reset_history=*/true);
}

// ── Event injection ───────────────────────────────────────────────────────────

void Simulator::create_submit_event(SimTime time, int job_id) {
    push_event({EventType::Submit, time, job_id});
}

void Simulator::create_scheduling_cycle_event(SimTime time) {
    push_event({EventType::SchedulingCycle, time, -1});
}

void Simulator::register_job(const SimJob& job) {
    const_cast<std::unordered_map<int,SimJob>&>(*jobs_).emplace(job.id, job);
}

void Simulator::inject_scheduling_cycle() {
    create_scheduling_cycle_event(current_time_);
}

// ── Event stepping ────────────────────────────────────────────────────────────

Event Simulator::step() {
    if (!has_events())
        throw std::runtime_error("Simulator::step() called with no events");

    const Event e = next_event();
    if (!ends_.empty() && e.serial == ends_.top().serial) ends_.erase(e.job_id);
    else                                                  event_queue_.pop();
    current_time_ = e.time;

    // Idle shutdowns are not events: catch the power state up to this instant.
    if (power_) {
        power_->advance(current_time_, [this](SimTime when) {
            if (power_observer_) power_observer_(when, *power_);
        });
    }

    switch (e.type) {
        case EventType::Submit:                        handle_submit(e);   break;
        case EventType::Resubmit:                      handle_resubmit(e); break;
        case EventType::Run:                           handle_run(e);      break;
        case EventType::Backfill:                      handle_run(e);      break;
        case EventType::End:                           handle_end(e);      break;
        case EventType::SchedulingCycle:               handle_scheduling_cycle(e); break;
        case EventType::ScheduledMaintenanceAnnounced: handle_sma(e); break;
        case EventType::ScheduledMaintenanceStart:     handle_sms(e); break;
        case EventType::ScheduledMaintenanceEnd:       handle_sme(e); break;
        case EventType::UnscheduledMaintenanceStart:   handle_ums(e); break;
        case EventType::UnscheduledMaintenanceEnd:     handle_ume(e); break;
        case EventType::NodeWindowNotice: --window_events_left_; handle_window_notice(e); break;
        case EventType::NodeWindowStart:  --window_events_left_; handle_window_start(e);  break;
        case EventType::NodeWindowEnd:    --window_events_left_; handle_window_end(e);    break;
        case EventType::ConditionsChange:
            signal_step_pending_ = false;
            if (perf_) perf_->conditions_changed();
            break;
    }
    if (perf_) settle_performance();

    return e;
}

void Simulator::wait_until(SimTime t) {
    if (t <= current_time_) return;
    if (has_events() && next_event().time < t)
        throw std::runtime_error("Simulator::wait_until() would pass over an event");
    current_time_ = t;
    if (power_) {
        power_->advance(current_time_, [this](SimTime when) {
            if (power_observer_) power_observer_(when, *power_);
        });
    }
}

std::optional<Event> Simulator::peek() const {
    if (!has_events()) return std::nullopt;
    return next_event();
}

const Event& Simulator::next_event() const {
    if (ends_.empty()) return event_queue_.top();
    if (event_queue_.empty()) return ends_.top();
    return event_queue_.top() > ends_.top() ? ends_.top() : event_queue_.top();
}

std::vector<Event> Simulator::kpeek(int k) const {
    auto pq = event_queue_;
    for (const Event& e : ends_.all()) pq.push(e);
    std::vector<Event> result;
    for (int i = 0; i < k && !pq.empty(); ++i) {
        result.push_back(pq.top());
        pq.pop();
    }
    return result;
}

bool Simulator::has_events() const { return !event_queue_.empty() || !ends_.empty(); }
bool Simulator::is_done()    const { return !has_events(); }

// ── Job queue ────────────────────────────────────────────────────────────────

const std::deque<int>& Simulator::get_job_queue() const { return job_queue_; }

void Simulator::sort_job_queue(const std::deque<int>& new_order) {
    job_queue_ = new_order;
}

// ── Configuration ─────────────────────────────────────────────────────────────

void Simulator::set_scheduling_callback(SchedulingCycleFn fn) {
    callback_ = std::move(fn);
}

void Simulator::set_mode(SimMode mode)          { mode_ = mode; }
void Simulator::set_backfilling(bool enabled)   { backfilling_enabled_ = enabled; }

void Simulator::set_logging(bool enabled) {
    logging_ = enabled && !log_dir_.empty();
}

bool Simulator::is_logging_enabled() const { return logging_; }

// ── Maintenance ───────────────────────────────────────────────────────────────

void Simulator::add_maintenance_windows(const std::vector<MaintenanceWindow>& windows) {
    maintenance_windows_ = windows;
    std::sort(maintenance_windows_.begin(), maintenance_windows_.end(),
              [](const MaintenanceWindow& a, const MaintenanceWindow& b) {
                  return a.start_time < b.start_time;
              });

    for (int i = 0; i < static_cast<int>(maintenance_windows_.size()); ++i) {
        const auto& w = maintenance_windows_[i];
        if (w.scheduled)
            push_event({EventType::ScheduledMaintenanceAnnounced, w.notice_time, i});
        else
            push_event({EventType::UnscheduledMaintenanceStart, w.start_time, i});
    }
}

void Simulator::append_maintenance_windows(const std::vector<MaintenanceWindow>& windows) {
    if (windows.empty())
        return;

    std::vector<MaintenanceWindow> incoming = windows;
    std::sort(incoming.begin(), incoming.end(),
              [](const MaintenanceWindow& a, const MaintenanceWindow& b) {
                  if (a.start_time != b.start_time)
                      return a.start_time < b.start_time;
                  return a.notice_time < b.notice_time;
              });

    for (const auto& window : incoming) {
        maintenance_windows_.push_back(window);
        int index = static_cast<int>(maintenance_windows_.size()) - 1;
        if (window.scheduled)
            push_event({EventType::ScheduledMaintenanceAnnounced, window.notice_time, index});
        else
            push_event({EventType::UnscheduledMaintenanceStart, window.start_time, index});
    }
}

SimTime Simulator::next_maintenance_start() const {
    return announced_maintenance_
        ? announced_maintenance_->start_time
        : std::numeric_limits<SimTime>::max();
}

// ── Accessors ─────────────────────────────────────────────────────────────────

int  Simulator::available_procs() const {
    if (system_) return free_online_procs_;
    int free = 0;
    for (const auto& n : nodes_)
        if (n.state == NodeState::Online)
            free += n.available.procs;
    return free;
}

int Simulator::total_procs() const {
    if (system_) return system_->total_procs();
    int total = 0;
    for (const auto& n : nodes_)
        total += n.total.procs;
    return total;
}

const SimJob& Simulator::get_job(int job_id) const {
    return jobs_->at(job_id);
}

SimTime Simulator::job_start_time(int job_id) const {
    auto it = first_start_times_.find(job_id);
    return it != first_start_times_.end() ? it->second : -1;
}

SimTime Simulator::job_end_time(int job_id) const {
    auto done = completed_end_times_.find(job_id);
    if (done != completed_end_times_.end()) return done->second;
    auto live = end_times_.find(job_id);
    return live != end_times_.end() ? live->second : -1;
}

SimTime Simulator::current_time()               const { return current_time_; }
SimMode Simulator::mode()                       const { return mode_; }
int     Simulator::sim_id()                     const { return sim_id_; }

SimTime Simulator::job_duration_for(int job_id) const {
    return job_walltime_for(job_id);
}

SimTime Simulator::job_walltime_for(int job_id) const {
    const SimJob& j = jobs_->at(job_id);
    if (mode_ == SimMode::Perfect)
        return j.run_time > 0 ? j.run_time : j.walltime;
    return j.walltime > 0 ? j.walltime : j.run_time;
}

const std::vector<int>&      Simulator::completed_jobs() const { return completed_jobs_; }
const std::vector<int>&      Simulator::running_jobs()   const { return running_jobs_; }
const std::vector<NodeInfo>& Simulator::nodes()          const { return nodes_; }

// ── try_start_job ─────────────────────────────────────────────────────────────

bool Simulator::try_start_job(int job_id, SimTime current_time, bool is_backfill,
                              const Allocator* chooser) {
    auto it = jobs_->find(job_id);
    if (it == jobs_->end()) return false;
    if (end_times_.count(job_id)) return false;   // already running

    const SimJob& job = it->second;
    const Resources& req = job.requested;

    if (system_) {
        // Placement model: the allocator picks the node list.
        if (req.procs > free_online_procs_) return false;
        if (held_by_limit(job_id)) {
            ++stats_.limit_blocked;
            return false;
        }
        // The nodes this job may use right now (all free nodes unless queues
        // or node windows rule some out); null if they hold too few procs.
        const std::vector<Resources>* view = eligible_view(job, current_time);
        if (!view) return false;
        Allocation allocation;
        const Allocator& allocator = chooser ? *chooser : *allocator_;
        // A replay with recorded node lists: the job's own nodes, if it can have them.
        bool as_recorded = false;
        if (recorded_placement_) {
            const auto rec = recorded_placement_->find(job_id);
            as_recorded = rec != recorded_placement_->end() &&
                          select_on_nodes(*system_, *view, req, rec->second, allocation);
        }
        // Prefer nodes that are already powered on; wake others only if needed.
        const bool on_awake = !as_recorded && power_ && power_->off_nodes() > 0 &&
                              allocator.select(*system_, powered_on_view(*view), req, allocation);
        if (!as_recorded && !on_awake && !allocator.select(*system_, *view, req, allocation)) {
            ++placement_blocked_;   // enough procs free, but no placement
            return false;
        }
        if (blocked_by_announced_maintenance(job_id, current_time))
            return false;
        if (!power_allows(job_id, allocation))
            return false;
        commit_placed_start(job_id, std::move(allocation), current_time, is_backfill);
        if (as_recorded) ++recorded_starts_;
        return true;
    }

    // Find the first online node that can fit this job
    NodeInfo* target = nullptr;
    int target_idx = -1;
    for (int i = 0; i < static_cast<int>(nodes_.size()); ++i) {
        if (nodes_[i].can_fit(req)) { target = &nodes_[i]; target_idx = i; break; }
    }
    if (!target) return false;

    // Block jobs that would spill past an announced maintenance window
    if (blocked_by_announced_maintenance(job_id, current_time))
        return false;

    target->allocate(req);
    job_to_node_[job_id] = target_idx;
    commit_start(job_id, current_time, is_backfill);

    return true;
}

bool Simulator::blocked_by_announced_maintenance(int job_id, SimTime current_time) const {
    return announced_maintenance_ &&
           current_time + job_walltime_for(job_id) > announced_maintenance_->start_time;
}

// Bookkeeping shared by every start, once the job's resources are allocated.
// `boot_wait` (power model only) is how long the job holds its nodes before it
// runs: it is in running_jobs_ at once, but its start time is that much later.
void Simulator::commit_start(int job_id, SimTime current_time, bool is_backfill, SimTime boot_wait) {
    const SimJob& job = jobs_->at(job_id);
    const SimTime start = current_time + boot_wait;
    first_start_times_.emplace(job_id, start);
    running_jobs_.push_back(job_id);
    count_user(job_id, +1);
    end_times_[job_id] = start + job_walltime_for(job_id);

    SimTime actual_end = start + job_duration(job);
    EventType run_type = is_backfill ? EventType::Backfill : EventType::Run;
    push_event({run_type,          start,        job_id});
    if (perf_) {
        const std::shared_ptr<const Allocation>& held = job_alloc_.at(job_id);
        std::vector<double> watts;   // above idle, on each node
        if (perf_->config().thermal) {
            const double intensity = job_intensity(job_id);
            for (const NodeShare& share : *held) {
                const SystemModel::Node& n = system_->nodes[static_cast<std::size_t>(share.node)];
                watts.push_back(n.watts_per_proc() * share.res.procs * intensity);
            }
        }
        perf_->start(job, held, current_time, start, job_walltime_for(job_id), watts);
        schedule_end(job_id, std::min(actual_end, start + job_walltime_for(job_id)));
        return;   // its real end follows once the conditions are settled
    }
    push_event({EventType::End,    actual_end,   job_id});
}

// ── Performance ───────────────────────────────────────────────────────────────

void Simulator::set_performance() {
    if (!system_ || !system_->performance)
        throw std::logic_error("Simulator::set_performance: the system has no performance model");
    if (mode_ == SimMode::Perfect)
        throw std::invalid_argument("a performance model needs mode 'real': with it run times are not "
                                    "known in advance, so they cannot be perfect estimates");
    if (!running_jobs_.empty())
        throw std::logic_error("Simulator::set_performance: jobs are already running");
    perf_.emplace(system_);
    perf_->keep_to_bandwidth(exact_planning_);
}

void Simulator::schedule_end(int job_id, SimTime end) {
    Event e{EventType::End, end, job_id};
    e.serial = next_event_serial_.fetch_add(1);
    ends_.set(e);
}

void Simulator::settle_performance() {
    if (perf_->dirty()) {
        perf_->refresh(current_time_, [this](int job_id, SimTime end) { schedule_end(job_id, end); });
        if (perf_changed_) perf_changed_(current_time_, *perf_);
    }
    if (!signal_step_pending_ && !running_jobs_.empty()) {
        const SimTime next = perf_->next_signal_change(current_time_);
        if (std::isfinite(next)) {
            signal_step_pending_ = true;
            push_event({EventType::ConditionsChange, next, -1});
        }
    }
    drop_dead_events();
}

// The event at the head of the queue is always one that will really happen, so
// nobody peeking at it sees a time that means nothing.
void Simulator::drop_dead_events() {
    while (running_jobs_.empty() && !event_queue_.empty() && event_queue_.top().type == EventType::ConditionsChange) {
        signal_step_pending_ = false;
        event_queue_.pop();
    }
}

double Simulator::job_run_seconds(int job_id) const {
    if (auto it = run_seconds_.find(job_id); it != run_seconds_.end()) return it->second;
    return static_cast<double>(jobs_->at(job_id).run_time);
}

// How long a job may hold its nodes once it runs. Where the run time itself is
// in play only the walltime is a safe bound.
SimTime Simulator::longest_run(const SimJob& job) const {
    if (perf_ && job.walltime > 0) return job.walltime;
    return job.run_time > 0 ? job.run_time : job.walltime;
}

// ── Power ─────────────────────────────────────────────────────────────────────

void Simulator::set_power(const PowerConfig& config) {
    if (!system_)
        throw std::logic_error("Simulator::set_power: placement must be set first");
    if (!system_->has_power)
        throw std::invalid_argument("Simulator::set_power: the system's nodes declare no watts");
    if (!running_jobs_.empty())
        throw std::logic_error("Simulator::set_power: jobs are already running");
    power_.emplace(system_, config);
}

void Simulator::set_power_observer(PowerObserverFn fn) {
    power_observer_ = std::move(fn);
}

const Simulator::JobPower* Simulator::job_power(int job_id) const {
    auto it = job_power_.find(job_id);
    return it != job_power_.end() ? &it->second : nullptr;
}

double Simulator::job_intensity(int job_id) const {
    if (!power_) return 1.0;
    return job_intensity(get_job(job_id));
}

// Measured watts are spread over the nodes the job can land on: its queue's
// partition if it has one, since GPU and CPU nodes draw very differently.
double Simulator::job_intensity(const SimJob& job) const {
    if (job.power_watts < 0) return 1.0;
    const int q = system_->queue_for(job);
    return power_->intensity_of(job.requested.procs, job.power_watts,
                                q >= 0 ? system_->queues[static_cast<std::size_t>(q)].partition : -1);
}

bool Simulator::fits_power_cap(const SimJob& job) const {
    if (!power_capped()) return true;
    const double intensity = job_intensity(job);
    const int q = system_->queue_for(job);     // on the nodes it may use: where others draw less is no help
    const int partition = q >= 0 ? system_->queues[static_cast<std::size_t>(q)].partition : -1;
    return power_->least_watts_running(job.requested.procs, intensity, partition) <=
           cap_a_job_can_count_on(job) + 1e-6;
}

// The cap a job must fit under to ever start. With a schedule a job has to fit
// for its whole run, so it is the best stretch of that length the schedule has.
double Simulator::cap_a_job_can_count_on(const SimJob& job) const {
    const PowerConfig& cfg = power_->config();
    if (!cfg.cap_schedule) return cfg.cap_watts;
    const SimTime length = longest_run(job) + cfg.boot_margin();
    auto it = cap_window_cache_.find(length);
    if (it == cap_window_cache_.end())
        it = cap_window_cache_.emplace(length, cfg.cap_schedule->best_window_min(length)).first;
    return it->second;
}

bool Simulator::power_allows(int job_id, const Allocation& allocation) {
    if (!power_capped()) return true;
    bool fits = power_->watts() + power_->start_cost(allocation, job_intensity(job_id)) <=
                power_->config().cap_at(current_time_) + 1e-6;
    if (fits && power_->config().cap_schedule) {
        // A cap that changes: the job must stay under it for its whole run,
        // counting the watts the jobs running now give back as they end.
        const SimJob& job = get_job(job_id);
        const SimTime duration = longest_run(job) + boot_margin();
        const PowerBudget budget(*this, current_time_);
        fits = budget.fits(current_time_, current_time_ + duration,
                           budget.for_allocation(allocation, job_intensity(job_id)));
    }
    if (fits) return true;
    ++power_blocked_;
    return false;
}

// free_view_ with powered-off nodes hidden.
const std::vector<Resources>& Simulator::powered_on_view(const std::vector<Resources>& base) {
    powered_on_view_ = base;
    for (std::size_t i = 0; i < powered_on_view_.size(); ++i)
        if (power_->is_off(static_cast<int>(i))) powered_on_view_[i] = Resources{};
    return powered_on_view_;
}

// ── Placement ─────────────────────────────────────────────────────────────────

void Simulator::set_placement(std::shared_ptr<const SystemModel> system,
                              std::shared_ptr<const Allocator>   allocator) {
    if (!system || !allocator)
        throw std::invalid_argument("Simulator::set_placement: system and allocator are required");
    if (system->node_count() != static_cast<int>(nodes_.size()))
        throw std::invalid_argument(
            "Simulator::set_placement: system describes " + std::to_string(system->node_count()) +
            " nodes but the simulator has " + std::to_string(nodes_.size()));
    if (!running_jobs_.empty())
        throw std::logic_error("Simulator::set_placement: jobs are already running");
    system_    = std::move(system);
    allocator_ = std::move(allocator);
    queue_running_.assign(system_->queues.size(), 0);
    queue_reservations_.assign(system_->queues.size(), {});
    refresh_placement_cache();
}

void Simulator::refresh_placement_cache() {
    if (!system_) return;
    free_view_.resize(nodes_.size());
    free_online_procs_ = 0;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        free_view_[i] = nodes_[i].state == NodeState::Online ? nodes_[i].available : Resources{};
        free_online_procs_ += free_view_[i].procs;
    }
}

// Re-derive one node's cache entry after its available resources changed.
void Simulator::sync_placement_cache(int node) {
    const NodeInfo& n = nodes_[static_cast<std::size_t>(node)];
    Resources& cached = free_view_[static_cast<std::size_t>(node)];
    free_online_procs_ -= cached.procs;
    cached = n.state == NodeState::Online ? n.available : Resources{};
    free_online_procs_ += cached.procs;
}

void Simulator::set_allocation_observer(AllocationObserverFn fn) {
    alloc_observer_ = std::move(fn);
}

const Allocation* Simulator::job_allocation(int job_id) const {
    auto it = job_alloc_.find(job_id);
    return it != job_alloc_.end() ? it->second.get() : nullptr;
}

int Simulator::job_footprint_procs(int job_id) const {
    if (const Allocation* a = job_allocation(job_id))
        return allocation_procs(*a);
    return jobs_->at(job_id).requested.procs;
}

bool Simulator::try_start_job_on(int job_id, const Allocation& allocation,
                                 SimTime current_time, bool is_backfill) {
    if (!system_ || allocation.empty()) return false;
    if (jobs_->find(job_id) == jobs_->end()) return false;
    if (end_times_.count(job_id)) return false;   // already running

    const SimJob& job = jobs_->at(job_id);
    if (held_by_limit(job_id)) {
        ++stats_.limit_blocked;
        return false;
    }
    const bool restricted = restricts_nodes(job, current_time);
    for (const NodeShare& share : allocation) {
        if (share.node < 0 || share.node >= static_cast<int>(nodes_.size())) return false;
        if (!nodes_[static_cast<std::size_t>(share.node)].can_fit(share.res)) return false;
        if (restricted && !node_eligible(job, current_time, share.node)) return false;
    }
    if (blocked_by_announced_maintenance(job_id, current_time))
        return false;
    if (!power_allows(job_id, allocation))
        return false;

    commit_placed_start(job_id, allocation, current_time, is_backfill);
    return true;
}

bool Simulator::try_start_job_on_nodes(int job_id, const std::vector<int>& nodes, SimTime current_time) {
    auto it = jobs_->find(job_id);
    if (!system_ || it == jobs_->end()) return false;
    Allocation allocation;
    if (!select_on_nodes(*system_, free_view_, it->second.requested, nodes, allocation)) return false;
    return try_start_job_on(job_id, allocation, current_time, false);
}

void Simulator::commit_placed_start(int job_id, Allocation allocation,
                                    SimTime current_time, bool is_backfill) {
    for (const NodeShare& share : allocation) {
        nodes_[static_cast<std::size_t>(share.node)].allocate(share.res);
        sync_placement_cache(share.node);
    }
    auto held = std::make_shared<const Allocation>(std::move(allocation));
    job_alloc_[job_id] = held;
    if (const int q = job_queue(job_id); q >= 0)
        ++queue_running_[static_cast<std::size_t>(q)];
    SimTime boot_wait = 0;
    if (power_) {
        const double intensity = job_intensity(job_id);
        job_power_[job_id] = JobPower{power_->run_watts(*held, intensity), power_->sleep_watts(*held)};
        boot_wait = power_->allocate(*held, current_time, intensity);
        if (power_observer_) power_observer_(current_time, *power_);
    }
    commit_start(job_id, current_time, is_backfill, boot_wait);
    if (alloc_observer_)
        alloc_observer_(job_id, current_time, *held, true);
}

void Simulator::count_user(int job_id, int sign) {
    const SimJob& job = jobs_->at(job_id);
    auto& [jobs, procs] = user_running_[job.user_id];
    jobs  += sign;
    procs += sign * job.requested.procs;
}

bool Simulator::user_is_at_limit(int job_id) const {
    if (user_limits_.jobs <= 0 && user_limits_.procs <= 0) return false;
    const SimJob& job = jobs_->at(job_id);
    const auto it = job.user_id < 0 ? user_running_.end() : user_running_.find(job.user_id);
    if (it == user_running_.end() || it->second.first <= 0) return false;
    return (user_limits_.jobs > 0 && it->second.first >= user_limits_.jobs) ||
           (user_limits_.procs > 0 && it->second.second + job.requested.procs > user_limits_.procs);
}

// Give back whatever a running job holds (either model).
void Simulator::release_job_resources(int job_id, SimTime time) {
    count_user(job_id, -1);
    auto alloc_it = job_alloc_.find(job_id);
    if (alloc_it != job_alloc_.end()) {
        std::shared_ptr<const Allocation> held = std::move(alloc_it->second);
        job_alloc_.erase(alloc_it);
        for (const NodeShare& share : *held) {
            nodes_[static_cast<std::size_t>(share.node)].release(share.res);
            sync_placement_cache(share.node);
        }
        if (const int q = job_queue(job_id); q >= 0)
            --queue_running_[static_cast<std::size_t>(q)];
        if (power_) {
            job_power_.erase(job_id);
            power_->release(*held, time, job_intensity(job_id));
            if (power_observer_) power_observer_(time, *power_);
        }
        if (alloc_observer_)
            alloc_observer_(job_id, time, *held, false);
        return;
    }

    auto node_it = job_to_node_.find(job_id);
    if (node_it != job_to_node_.end()) {
        nodes_[node_it->second].release(jobs_->at(job_id).requested);
        job_to_node_.erase(node_it);
    }
}

// ── Backfill helpers ──────────────────────────────────────────────────────────

SimTime Simulator::get_job_end_time(int job_id) const {
    auto it = end_times_.find(job_id);
    return (it != end_times_.end()) ? it->second : -1;
}

SimTime Simulator::earliest_start_time(int procs_needed) const {
    if (procs_needed <= available_procs()) return current_time_;

    std::vector<std::pair<SimTime, int>> timeline;
    for (int jid : running_jobs_) {
        auto et = end_times_.find(jid);
        if (et == end_times_.end()) continue;
        timeline.push_back({et->second, job_footprint_procs(jid)});
    }
    std::sort(timeline.begin(), timeline.end());

    int free = available_procs();
    for (const auto& [time, procs] : timeline) {
        free += procs;
        if (free >= procs_needed) return time;
    }
    return std::numeric_limits<SimTime>::max();
}

int Simulator::calculate_free_procs_at(SimTime time) const {
    int used = 0;
    for (int jid : running_jobs_) {
        if (get_job_end_time(jid) > time)
            used += job_footprint_procs(jid);
    }
    return total_procs() - used;
}

// ── Event handlers ────────────────────────────────────────────────────────────

void Simulator::handle_submit(const Event& e) {
    if (system_) {
        // A job that could never run is turned away rather than left to stall
        // the queue behind it.
        auto it = jobs_->find(e.job_id);
        if (const char* reason = it != jobs_->end() ? why_rejected(it->second) : nullptr) {
            rejected_jobs_.push_back(e.job_id);
            rejection_reasons_.push_back(reason);
            release_followers(e.job_id, e.time);
            return;
        }
    }
    job_queue_.push_back(e.job_id);
    if (!maintenance_active_)
        push_event({EventType::SchedulingCycle, e.time, -1});
}

void Simulator::handle_resubmit(const Event& e) {
    job_queue_.push_front(e.job_id);
    if (!maintenance_active_)
        push_event({EventType::SchedulingCycle, current_time_, -1});
}

void Simulator::handle_run(const Event& /*e*/) {
    // Informational — dispatch already happened in try_start_job
}

void Simulator::handle_end(const Event& e) {
    if (auto stale = cancelled_end_events_.find(e.job_id); stale != cancelled_end_events_.end()) {
        cancelled_end_events_.erase(stale);   // one stale End per killed run
        return;
    }

    if (perf_) {
        JobPerfRecord record = perf_->remove(e.job_id, e.time);
        // Rounding can leave the last millionth of a job undone; only one that reached its limit was killed.
        if (send_again_ && record.timed_out && record.run() < static_cast<double>(jobs_->at(e.job_id).walltime) - 1e-3) {
            record.timed_out = false;
            record.done = 1.0;
        }
        if (send_again_ && record.timed_out) {
            const double lost = record.run() * record.nodes;
            ++stats_.requeues[static_cast<int>(RequeueReason::TimeLimit)];
            stats_.lost_node_seconds += lost;
            if (requeue_observer_) requeue_observer_(e.time, e.job_id, RequeueReason::TimeLimit, record.nodes, lost);
            first_start_times_.erase(e.job_id);   // the run that counts is the one that gets through
            release_job_resources(e.job_id, e.time);
            end_times_.erase(e.job_id);
            running_jobs_.erase(std::remove(running_jobs_.begin(), running_jobs_.end(), e.job_id), running_jobs_.end());
            SimJob& job = const_cast<std::unordered_map<int, SimJob>&>(*jobs_).at(e.job_id);
            sent_again_.emplace(e.job_id, std::pair{e.time, job.walltime}).first->second.first = e.time;
            job.walltime *= 2;
            push_event({EventType::Submit, e.time, e.job_id});
            return;
        }
        run_seconds_[e.job_id] = record.run();
        if (perf_finished_) perf_finished_(record);
    }
    release_job_resources(e.job_id, e.time);

    running_jobs_.erase(
        std::remove(running_jobs_.begin(), running_jobs_.end(), e.job_id),
        running_jobs_.end());
    completed_jobs_.push_back(e.job_id);
    completed_end_times_[e.job_id] = e.time;
    end_times_.erase(e.job_id);
    release_followers(e.job_id, e.time);

    push_event({EventType::SchedulingCycle, e.time, -1});
}

void Simulator::release_followers(int job_id, SimTime time) {
    if (followers_.empty()) return;
    auto it = followers_.find(job_id);
    if (it == followers_.end()) return;
    const std::vector<SimJob> next = std::move(it->second);
    followers_.erase(it);
    for (SimJob job : next) {
        job.submit_time = time + job.think_time;
        register_job(job);
        submitted_followers_.push_back(job.id);
        push_event({EventType::Submit, job.submit_time, job.id});
    }
}

void Simulator::handle_scheduling_cycle(const Event& e) {
    if (plan_due_ == e.time) plan_due_ = -1;
    const long blocked_before = power_blocked_;

    if (callback_)
        callback_(*this, e.time);
    else
        default_scheduling_cycle(e.time);

    // A start refused for power becomes possible when idle nodes power off,
    // and that is not an event: schedule a cycle for the next shutdown.
    if (power_ && power_blocked_ > blocked_before) {
        const SimTime next = power_->next_shutdown_after(e.time);
        if (next > e.time && next != power_wakeup_at_) {
            power_wakeup_at_ = next;
            push_event({EventType::SchedulingCycle, next, -1});
        }
    }

    // Nor is a rise of a scheduled cap, which may let a waiting job start.
    if (power_ && power_->config().cap_schedule && !job_queue_.empty()) {
        // Jobs that wait on an empty machine through rise after rise will never
        // start; stop waking for them so the run can end.
        if (!running_jobs_.empty())           cap_idle_wakeups_ = 0;
        else if (e.time == cap_wakeup_at_)    ++cap_idle_wakeups_;
        const SimTime next = power_->config().cap_schedule->next_rise(e.time);
        if (std::isfinite(next) && next != cap_wakeup_at_ && cap_idle_wakeups_ < kMaxIdleCapWakeups) {
            cap_wakeup_at_ = next;
            push_event({EventType::SchedulingCycle, next, -1});
        }
    }
}

// ── Default FIFO + optional EASY backfill ─────────────────────────────────────

void Simulator::default_scheduling_cycle(SimTime current_time) {
    if (maintenance_active_) return;

    while (!job_queue_.empty()) {
        int job_id = job_queue_.front();
        if (!try_start_job(job_id, current_time)) break;
        job_queue_.pop_front();
    }

    if (!backfilling_enabled_ || job_queue_.empty()) return;

    int head_procs = jobs_->at(job_queue_.front()).requested.procs;
    SimTime shadow_time = earliest_start_time(head_procs);
    if (announced_maintenance_)
        shadow_time = std::min(shadow_time, announced_maintenance_->start_time);

    auto it = std::next(job_queue_.begin());
    while (it != job_queue_.end()) {
        int jid = *it;
        const SimJob& job = jobs_->at(jid);
        int procs = job.requested.procs;
        SimTime duration = job_walltime_for(jid);

        if (procs <= available_procs()) {
            if ((current_time + duration <= shadow_time) ||
                (calculate_free_procs_at(shadow_time) - procs >= head_procs)) {
                if (try_start_job(jid, current_time, true)) {
                    it = job_queue_.erase(it);
                    continue;
                }
            }
        }
        ++it;
    }
}

// ── Maintenance handlers ──────────────────────────────────────────────────────

void Simulator::kill_job(int jid, SimTime resubmit_time) {
    release_job_resources(jid, current_time_);

    if (perf_) {
        perf_->remove(jid, current_time_);   // its work is lost
        ends_.erase(jid);
    } else {
        cancelled_end_events_.insert(jid);
    }
    end_times_.erase(jid);
    running_jobs_.erase(std::remove(running_jobs_.begin(), running_jobs_.end(), jid),
                        running_jobs_.end());
    event_queue_.push({EventType::Resubmit, resubmit_time, jid});
}

void Simulator::handle_sma(const Event& e) {
    int idx = e.job_id;
    const MaintenanceWindow& w = maintenance_windows_[idx];
    announced_maintenance_ = w;

    // Kill any job whose walltime spills past the maintenance start
    std::vector<int> spillers;
    for (int jid : running_jobs_) {
        auto it = end_times_.find(jid);
        if (it != end_times_.end() && it->second > w.start_time)
            spillers.push_back(jid);
    }
    for (int jid : spillers)
        kill_job(jid, e.time);

    push_event({EventType::ScheduledMaintenanceStart, w.start_time, idx});
    push_event({EventType::SchedulingCycle,           e.time,        -1});
}

void Simulator::handle_sms(const Event& e) {
    int idx = e.job_id;
    const MaintenanceWindow& w = maintenance_windows_[idx];
    maintenance_active_      = true;
    announced_maintenance_   = std::nullopt;

    // Set affected nodes to Maintenance state
    if (w.node_ids.empty()) {
        for (auto& n : nodes_) n.state = NodeState::Maintenance;
    } else {
        for (int nid : w.node_ids)
            if (nid < static_cast<int>(nodes_.size()))
                nodes_[nid].state = NodeState::Maintenance;
    }

    refresh_placement_cache();

    // Safety net: kill any residual running jobs
    std::vector<int> residual(running_jobs_);
    for (int jid : residual)
        kill_job(jid, e.time);

    push_event({EventType::ScheduledMaintenanceEnd, w.end_time, idx});
}

void Simulator::handle_sme(const Event& e) {
    int idx = e.job_id;
    const MaintenanceWindow& w = maintenance_windows_[idx];
    maintenance_active_ = false;

    // Restore affected nodes
    if (w.node_ids.empty()) {
        for (auto& n : nodes_) n.state = NodeState::Online;
    } else {
        for (int nid : w.node_ids)
            if (nid < static_cast<int>(nodes_.size()))
                nodes_[nid].state = NodeState::Online;
    }

    refresh_placement_cache();

    push_event({EventType::SchedulingCycle, e.time, -1});
}

void Simulator::handle_ums(const Event& e) {
    int idx = e.job_id;
    const MaintenanceWindow& w = maintenance_windows_[idx];
    maintenance_active_ = true;

    if (w.node_ids.empty()) {
        for (auto& n : nodes_) n.state = NodeState::Maintenance;
    } else {
        for (int nid : w.node_ids)
            if (nid < static_cast<int>(nodes_.size()))
                nodes_[nid].state = NodeState::Maintenance;
    }

    refresh_placement_cache();

    std::vector<int> all_running(running_jobs_);
    for (int jid : all_running)
        kill_job(jid, w.end_time);

    push_event({EventType::UnscheduledMaintenanceEnd, w.end_time, idx});
}

void Simulator::handle_ume(const Event& e) {
    int idx = e.job_id;
    const MaintenanceWindow& w = maintenance_windows_[idx];
    maintenance_active_ = false;

    if (w.node_ids.empty()) {
        for (auto& n : nodes_) n.state = NodeState::Online;
    } else {
        for (int nid : w.node_ids)
            if (nid < static_cast<int>(nodes_.size()))
                nodes_[nid].state = NodeState::Online;
    }

    refresh_placement_cache();

    push_event({EventType::SchedulingCycle, e.time, -1});
}

// ── Internal helpers ──────────────────────────────────────────────────────────

void Simulator::push_event(Event e) {
    if (exact_planning_ && e.type == EventType::SchedulingCycle) {
        if (plan_due_ == e.time) return;
        plan_due_ = e.time;
        e.last = true;
    }
    if (e.serial < 0)
        e.serial = next_event_serial_.fetch_add(1);
    event_queue_.push(std::move(e));
}

SimTime Simulator::job_duration(const SimJob& job) const {
    return job.run_time > 0 ? job.run_time : job.walltime;
}
