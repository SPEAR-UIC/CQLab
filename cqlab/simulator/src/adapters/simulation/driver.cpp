#include "driver.h"
#include "legacy_dispatch.h"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <iomanip>
#include <filesystem>
#include <chrono>
#include <limits>
#include <cmath>
#include <stdexcept>

// ── Constructor ───────────────────────────────────────────────────────────────

Driver::Driver(std::vector<SimJob>   jobs,
               std::vector<NodeInfo> nodes,
               SchedulerPolicy*      policy,
               DriverConfig          config)
    : config_(std::move(config)),
      run_dir_(config_.output_dir + "/" + config_.tag),
      sim_(std::vector<SimJob>{}, std::move(nodes), config_.mode, run_dir_),
      policy_(policy)
{
    // Sort jobs by submit_time for deterministic JIT insertion
    jobs_sorted_ = std::move(jobs);
    std::stable_sort(jobs_sorted_.begin(), jobs_sorted_.end(),
                     [](const SimJob& a, const SimJob& b) {
                         return a.submit_time < b.submit_time;
                     });

    int start  = std::max(0, std::min(config_.start_job,
                                      static_cast<int>(jobs_sorted_.size())));
    int remain = static_cast<int>(jobs_sorted_.size()) - start;

    if ((config_.replay || config_.telemetry) && config_.submit_scale != 1.0)
        throw std::invalid_argument("Driver: a replay or a telemetry comparison needs the trace's own "
                                    "clock (no legacy_cluster_fraction)");
    if (config_.telemetry && !(config_.system && config_.system->has_power))
        throw std::invalid_argument("Driver: 'telemetry' needs a system whose nodes declare watts");

    if (start < static_cast<int>(jobs_sorted_.size())) {
        SimTime submit_origin = jobs_sorted_[start].submit_time;
        for (auto& job : jobs_sorted_) {
            SimTime shifted = job.submit_time - submit_origin;
            job.submit_time = config_.submit_shift + (shifted * config_.submit_scale);
        }
        trace_zero_ = config_.submit_shift - submit_origin;
    }

    submit_cursor_ = start;
    submit_limit_  = start + std::min(config_.max_jobs, remain);
    total_jobs_    = submit_limit_ - start;

    if (config_.feedback) {
        if (config_.replay || config_.telemetry)
            throw std::invalid_argument("Driver: 'feedback' moves submissions; a replay or a telemetry comparison needs the trace's own");
        std::vector<SimJob> mine(jobs_sorted_.begin() + submit_cursor_, jobs_sorted_.begin() + submit_limit_);
        sim_.set_followers(take_followers(mine));
        jobs_sorted_   = std::move(mine);
        submit_cursor_ = 0;
        submit_limit_  = static_cast<int>(jobs_sorted_.size());
    }

    // A replay hands jobs over in the order they really started.
    if (config_.replay)
        std::stable_sort(jobs_sorted_.begin() + submit_cursor_, jobs_sorted_.begin() + submit_limit_,
                         [this](const SimJob& a, const SimJob& b) { return release_time(a) < release_time(b); });

    sim_.set_mode(config_.mode);
    sim_.set_backfilling(config_.backfill);

    if (!config_.maintenance.empty())
        sim_.add_maintenance_windows(config_.maintenance);

    if (config_.live_pace >= 0 && !config_.system)
        throw std::invalid_argument("Driver: a live run needs a 'system' or 'system_path'");

    if (config_.system) {
        const std::string name = allocator_name();
        auto allocator = make_allocator(name);
        if (!allocator)
            throw std::invalid_argument("Driver: unknown allocator '" + name + "'");
        sim_.set_placement(config_.system, std::move(allocator));
        if (config_.replay && config_.recorded_placement)
            sim_.set_recorded_placement(config_.recorded_placement);

        placement_ = std::make_unique<PlacementRecorder>(config_.system);
        if (config_.system->has_power) {
            const PowerConfig power = config_.power.value_or(config_.system->power);
            sim_.set_power(power);
            power_ = std::make_unique<PowerRecorder>(config_.system, power);
            if (config_.telemetry)
                power_->set_telemetry(config_.telemetry, trace_zero_, run_dir_ + "/telemetry.csv");
            warn_about_jobs_over_cap(power);
            PowerRecorder* meter = power_.get();
            sim_.set_power_observer(
                [meter](SimTime t, const PowerState& state) { meter->on_power(t, state); });
        }
        if (config_.performance && config_.system->performance) {
            sim_.set_performance();
            perf_ = std::make_unique<PerfRecorder>(config_.system);
            PerfRecorder* watcher = perf_.get();
            sim_.set_perf_observers(
                [this, watcher](const JobPerfRecord& r) { watcher->on_finished(r, sim_.get_job(r.job_id)); },
                [watcher](SimTime t, const PerfState& state) { watcher->on_change(t, state); });
        }
        PlacementRecorder* recorder = placement_.get();
        PowerRecorder*     meter    = power_.get();
        sim_.set_allocation_observer(
            [this, recorder, meter](int job_id, SimTime t, const Allocation& a, bool started) {
                recorder->on_change(job_id, t, a, started);
                if (meter) meter->on_change(job_id, t, a, started, sim_.job_intensity(job_id));
                if (live_) {
                    if (started) live_->started(t, job_id, a);
                    else         live_->released(t, job_id);
                }
            });

        if (!config_.node_events.empty() && submit_cursor_ < submit_limit_)
            sim_.add_node_windows(node_windows_for_run(
                config_.node_events, *config_.system,
                jobs_sorted_[static_cast<std::size_t>(submit_cursor_)].submit_time,
                jobs_sorted_[static_cast<std::size_t>(submit_limit_ - 1)].submit_time));
        sim_.set_requeue_observer(
            [this](SimTime t, int job_id, Simulator::RequeueReason reason, int nodes, double lost) {
                requeues_.push_back(RequeueRecord{t, job_id, reason, nodes, lost});
            });
    }

    if (policy_) {
        install_legacy_scheduling_callback(
            sim_,
            policy_,
            LegacyDispatchConfig{config_.backfill, config_.backfill_mode, config_.backfill_depth,
                                 config_.replay, config_.requested_backfill_times},
            &cycle_primary_started_,
            &cycle_backfill_started_
        );
    }
}

// The simulator turns away a job that could never run under the cap. Say how
// many up front rather than leave it to be found in the completed count.
void Driver::warn_about_jobs_over_cap(const PowerConfig& power) const {
    if (!power.has_cap()) return;
    int over = 0;
    for (int i = submit_cursor_; i < submit_limit_; ++i)
        if (!sim_.fits_power_cap(jobs_sorted_[i]))
            ++over;
    if (over > 0)
        std::cerr << "warning: [" << config_.tag << "] " << over << " of " << total_jobs_
                  << " job(s) need more power than the cap allows even alone on the machine;"
                     " they are rejected at submission\n";
}

// ── run ───────────────────────────────────────────────────────────────────────

void Driver::run() {
    std::filesystem::create_directories(run_dir_);
    open_output_files();
    if (config_.live_pace >= 0)
        live_ = std::make_unique<LiveFeed>(run_dir_, config_.live_pace, config_.system->node_count());

    auto run_start = std::chrono::steady_clock::now();

    auto pending = next_submit_event();
    insert_pending_submits(std::nullopt, pending);

    while (true) {
        auto next_ev = sim_.peek();

        insert_pending_submits(next_ev, pending);

        if (!has_pending_ && (!sim_.has_events() || sim_.only_node_windows_left())) break;

        next_ev = sim_.peek();
        if (!next_ev) break;
        if (live_) live_->wait_until(next_ev->time);

        if (next_ev->type == EventType::SchedulingCycle) {
            process_scheduling_cycle_event();

        } else {
            Event e = sim_.step();
            log_event(e);
            if (live_) report_to_live(e);
            if (e.type == EventType::Submit ||
                e.type == EventType::End ||
                e.type == EventType::Resubmit) {
                char event_code = (e.type == EventType::End) ? 'E' : 'S';

                while (true) {
                    auto internal = sim_.peek();
                    if (!internal || internal->time != e.time || internal->type != EventType::SchedulingCycle)
                        break;
                    process_scheduling_cycle_event();
                }

                log_legacy_snapshot(event_code, e.time);

                while (true) {
                    auto info = sim_.peek();
                    if (!info || info->time != e.time ||
                        (info->type != EventType::Run && info->type != EventType::Backfill))
                        break;
                    log_event(sim_.step());
                }

                auto next_visible = sim_.peek();
                std::optional<SimTime> next_time;
                if (next_visible)
                    next_time = next_visible->time;
                if (pending) {
                    if (!next_time || pending->first < *next_time)
                        next_time = pending->first;
                }
                log_legacy_monitors(
                    e.time,
                    next_time
                );
            }
            if (e.type == EventType::End)
                print_progress();
        }
    }

    // Final progress line
    {
        double secs = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - run_start).count();
        print_progress();
        if (!quiet_progress_)
            std::cout << " done (" << std::fixed << std::setprecision(2) << secs << "s)\n";
    }

    compute_stats();
    write_job_results();

    perf_file_.flush();
    event_file_.flush();
    legacy_sys_file_.flush();
    if (placement_)
        placement_->finish(sim_.current_time());
    if (power_)
        power_->finish(sim_.current_time());
    if (perf_)
        perf_->finish(sim_.current_time());
    if (live_)
        live_->finish(sim_.current_time());
    write_system_events();
}

// Tell the live view about a job entering the queue or being turned away, and
// about nodes going down, being reserved, and coming back.
void Driver::report_to_live(const Event& e) {
    if (e.type == EventType::NodeWindowStart || e.type == EventType::NodeWindowEnd) {
        const auto& windows = sim_.node_windows();
        if (e.job_id >= 0 && static_cast<std::size_t>(e.job_id) < windows.size()) {
            const NodeWindow& w = windows[static_cast<std::size_t>(e.job_id)];
            if (e.type == EventType::NodeWindowStart)
                live_->window_opened(e.time, e.job_id, node_window_kind_name(w.kind), node_ranges(w.nodes));
            else
                live_->window_closed(e.time, e.job_id);
        }
    }
    const bool submit = e.type == EventType::Submit || e.type == EventType::Resubmit;
    bool turned_away = false;
    const auto& rejected = sim_.rejected_jobs();
    for (; live_rejected_ < rejected.size(); ++live_rejected_) {
        live_->rejected(e.time, rejected[live_rejected_]);
        if (submit && rejected[live_rejected_] == e.job_id) turned_away = true;
    }
    if (submit && !turned_away)
        live_->queued(e.time, e.job_id, sim_.get_job(e.job_id).requested.procs);
}

// node_events.csv (the windows that were in force), requeues.csv, rejected.csv
// and job_queues.csv, for runs that have node events or queues.
void Driver::write_system_events() const {
    if (!config_.system) return;
    const auto& windows = sim_.node_windows();
    if (windows.empty() && config_.system->queues.empty()) return;

    if (!windows.empty()) {
        std::ofstream f(run_dir_ + "/node_events.csv", std::ios::trunc);
        f << "name,kind,notice,start,end,nodes,queue,node_ranges\n";
        for (const NodeWindow& w : windows) {
            if (w.start > sim_.current_time()) continue;   // never happened in this run
            f << w.name << "," << node_window_kind_name(w.kind) << ","
              << std::setprecision(17) << w.notice << "," << w.start << "," << w.end << ","
              << w.nodes.size() << ","
              << (w.queue >= 0 ? config_.system->queues[static_cast<std::size_t>(w.queue)].name : "")
              << "," << node_ranges(w.nodes) << "\n";
        }
    }

    std::ofstream f(run_dir_ + "/requeues.csv", std::ios::trunc);
    f << "time,job_id,reason,queue,nodes,lost_node_seconds\n";
    for (const RequeueRecord& r : requeues_) {
        const int q = sim_.job_queue(r.job_id);
        f << std::setprecision(17) << r.time << "," << r.job_id << ","
          << Simulator::requeue_reason_name(r.reason) << ","
          << (q >= 0 ? config_.system->queues[static_cast<std::size_t>(q)].name : "") << ","
          << r.nodes << "," << r.lost_node_seconds << "\n";
    }

    const auto queue_name = [&](int job_id) -> std::string {
        const int q = sim_.job_queue(job_id);
        return q >= 0 ? config_.system->queues[static_cast<std::size_t>(q)].name : "";
    };

    // rejected.csv: the jobs that were turned away, and why.
    std::ofstream rej(run_dir_ + "/rejected.csv", std::ios::trunc);
    rej << "job_id,submit,req_proc,req_time,queue,reason\n";
    const auto& rejected = sim_.rejected_jobs();
    for (std::size_t i = 0; i < rejected.size(); ++i) {
        const SimJob& job = sim_.get_job(rejected[i]);
        rej << std::setprecision(17) << job.id << "," << job.submit_time << ","
            << job.requested.procs << "," << job.walltime << ","
            << queue_name(job.id) << "," << sim_.rejection_reason(i) << "\n";
    }

    // job_queues.csv: which queue each finished job ran in (jobs.csv order).
    if (!config_.system->queues.empty()) {
        std::ofstream jq(run_dir_ + "/job_queues.csv", std::ios::trunc);
        jq << "job_id,queue\n";
        for (int id : sim_.completed_jobs())
            jq << id << "," << queue_name(id) << "\n";
    }
}

std::string Driver::allocator_name() const {
    if (!config_.system) return "";
    return config_.allocator.empty() ? config_.system->allocator : config_.allocator;
}

std::string Driver::placement_label() const {
    const bool recorded = config_.system && config_.replay && config_.recorded_placement &&
                          !config_.recorded_placement->empty();
    return (recorded ? "recorded+" : "") + allocator_name();
}

// ── Stats ─────────────────────────────────────────────────────────────────────

int Driver::jobs_completed() const {
    return static_cast<int>(sim_.completed_jobs().size());
}

void Driver::compute_stats() {
    const auto& completed = sim_.completed_jobs();
    if (completed.empty()) return;

    double total_wait   = 0;
    SimTime earliest_sub = std::numeric_limits<SimTime>::max();

    for (int id : completed) {
        const SimJob& j = sim_.get_job(id);
        SimTime start = sim_.job_start_time(id);
        SimTime wait = (start >= 0) ? start - j.submit_time : 0;
        total_wait   += wait;
        earliest_sub  = std::min(earliest_sub, j.submit_time);
    }

    makespan_       = sim_.current_time() - earliest_sub;
    avg_wait_time_  = total_wait / completed.size();
}

SimTime Driver::release_time(const SimJob& job) const {
    return config_.replay && job.recorded_wait > 0 ? job.submit_time + job.recorded_wait : job.submit_time;
}

ReplayStats Driver::replay_stats() const {
    ReplayStats s;
    if (!config_.replay) return s;
    for (int id : sim_.completed_jobs()) {
        const SimJob& job = sim_.get_job(id);
        ++s.jobs;
        if (config_.system && config_.recorded_placement && config_.recorded_placement->count(id))
            ++s.with_nodes;
        if (job.recorded_wait < 0) continue;
        ++s.recorded;
        const double late = static_cast<double>(sim_.job_start_time(id) - release_time(job));
        if (late > 0) {
            ++s.late;
            s.late_total += late;
            s.late_max = std::max(s.late_max, late);
        }
    }
    s.on_nodes = sim_.recorded_placement_starts();
    return s;
}

// ── JIT submit insertion ──────────────────────────────────────────────────────

std::optional<std::pair<SimTime,int>> Driver::next_submit_event() {
    if (submit_cursor_ >= submit_limit_) {
        has_pending_ = false;
        return std::nullopt;
    }
    const SimJob& j = jobs_sorted_[submit_cursor_++];
    // Register job data in the Simulator before we create the Submit event;
    // the scheduling callback calls get_job() which needs it in jobs_ map.
    sim_.register_job(j);
    return std::make_pair(release_time(j), j.id);
}

void Driver::insert_pending_submits(std::optional<Event>                  next_ev,
                                    std::optional<std::pair<SimTime,int>>& pending)
{
    if (!has_pending_ || !pending) return;

    if (!next_ev) {
        SimTime first_time = pending->first;
        while (pending && pending->first <= first_time) {
            sim_.create_submit_event(pending->first, pending->second);
            pending = next_submit_event();
        }
        return;
    }

    while (pending && pending->first <= next_ev->time) {
        sim_.create_submit_event(pending->first, pending->second);
        pending = next_submit_event();
    }
}

// ── Output ────────────────────────────────────────────────────────────────────

void Driver::open_output_files() {
    perf_file_.open(run_dir_ + "/performance.csv", std::ios::trunc);
    perf_file_ << "cycle,sim_time,jobs_finished,queue_len,queue_size,utilization,"
                  "jobs_running,cycle_ms,selected_policy,jobs_run\n";

    event_file_.open(run_dir_ + "/events.csv", std::ios::trunc);
    event_file_ << "sim_time,event,id\n";

    legacy_sys_file_.open(run_dir_ + "/legacy_sys.csv", std::ios::trunc);
    legacy_sys_file_ << "time,event_code,utilization,wait_num,wait_size\n";

    if (placement_)
        placement_->open(run_dir_ + "/placement.csv", run_dir_ + "/fragmentation.csv");
    if (power_)
        power_->open(run_dir_ + "/power.csv", run_dir_ + "/job_energy.csv", run_dir_ + "/facility.csv");
    if (perf_)
        perf_->open(run_dir_ + "/job_perf.csv", run_dir_ + "/conditions.csv");
}

void Driver::log_event(const Event& e) {
    if (!event_file_.is_open()) return;
    event_file_ << std::setprecision(17) << e.time << "," << e.type_str() << ",";
    if (e.type == EventType::SchedulingCycle)
        event_file_ << cycle_number_;
    else
        event_file_ << e.job_id;
    event_file_ << "\n";
}

void Driver::log_legacy_snapshot(char event_code, SimTime sim_time) {
    if (!legacy_sys_file_.is_open()) return;

    int running_procs = 0;
    for (int id : sim_.running_jobs())
        running_procs += sim_.get_job(id).requested.procs;

    int wait_num = static_cast<int>(sim_.get_job_queue().size());
    int wait_size = 0;
    for (int id : sim_.get_job_queue())
        wait_size += sim_.get_job(id).requested.procs;

    double util = sim_.total_procs() > 0
        ? static_cast<double>(running_procs) / sim_.total_procs()
        : 0.0;

    legacy_sys_file_ << std::setprecision(17) << sim_time << ","
                     << event_code << ","
                     << std::setprecision(17) << util << ","
                     << wait_num << ","
                     << wait_size << "\n";
}

void Driver::log_legacy_monitors(SimTime start_time, std::optional<SimTime> next_time) {
    if (config_.monitor_interval <= 0 || !next_time || *next_time <= start_time)
        return;

    SimTime mark = std::floor(start_time / config_.monitor_interval) * config_.monitor_interval;
    while (mark < *next_time) {
        if (mark >= start_time)
            log_legacy_snapshot('Q', mark);
        mark += config_.monitor_interval;
    }
}

void Driver::process_scheduling_cycle_event() {
    int free_before    = sim_.available_procs();
    int q_len          = static_cast<int>(sim_.get_job_queue().size());
    int q_size         = 0;
    for (int id : sim_.get_job_queue())
        q_size += sim_.get_job(id).requested.procs;
    int running_before = static_cast<int>(sim_.running_jobs().size());
    int finished_before = static_cast<int>(sim_.completed_jobs().size());
    int total_p        = sim_.total_procs();
    double util        = total_p > 0
        ? static_cast<double>(total_p - free_before) / total_p
        : 0.0;
    SimTime sim_time   = sim_.current_time();
    auto t0            = std::chrono::steady_clock::now();

    Event e = sim_.step();
    log_event(e);

    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();

    int q_after = static_cast<int>(sim_.get_job_queue().size());
    int jobs_scheduled = q_len - q_after;
    std::string selected_policy;
    std::string pname = policy_ ? policy_->name() : "unknown";
    std::transform(pname.begin(), pname.end(), pname.begin(), ::toupper);
    if (q_len == 0) {
        selected_policy = "NONE";
    } else if (jobs_scheduled == 0) {
        selected_policy = "DRAIN";
    } else if (cycle_primary_started_ > 0 && cycle_backfill_started_ > 0) {
        selected_policy = pname + "+BACKFILL";
    } else if (cycle_primary_started_ == 0) {
        selected_policy = "BACKFILL";
    } else {
        selected_policy = pname;
    }
    log_cycle(++cycle_number_, sim_time,
              finished_before, q_len, q_size, util,
              running_before, ms,
              selected_policy, jobs_scheduled);
}

void Driver::log_cycle(int cycle, SimTime sim_time,
                        int jobs_finished, int q_len, int q_size, double util,
                        int jobs_running, double ms,
                        const std::string& selected_policy,
                        int jobs_run) {
    if (!perf_file_.is_open()) return;
    perf_file_ << cycle << ","
               << std::setprecision(17) << sim_time << ","
               << jobs_finished << ","
               << q_len << ","
               << q_size << ","
               << std::fixed << std::setprecision(4) << util << ","
               << jobs_running << ","
               << ms << ","
               << selected_policy << ","
               << jobs_run << "\n";
}

void write_job_results_csv(const Simulator& sim, const std::string& path) {
    std::ofstream jobs_file(path, std::ios::trunc);
    jobs_file << "job_id,req_proc,req_time,run,wait,submit,start,end\n";

    for (int id : sim.completed_jobs()) {
        const SimJob& job = sim.get_job(id);
        SimTime start = sim.job_start_time(id);
        SimTime end = sim.job_end_time(id);
        SimTime run = (start >= 0 && end >= start)
            ? (end - start)
            : (job.run_time > 0 ? job.run_time : job.walltime);
        SimTime wait = start >= 0 ? start - job.submit_time : 0;

        jobs_file << id << ","
                  << job.requested.procs << ","
                  << std::setprecision(17) << job.walltime << ","
                  << run << ","
                  << wait << ","
                  << job.submit_time << ","
                  << start << ","
                  << end << "\n";
    }
}

void Driver::write_job_results() {
    write_job_results_csv(sim_, run_dir_ + "/jobs.csv");
}

void Driver::print_progress() {
    int done  = jobs_completed();
    progress_jobs_.store(done, std::memory_order_relaxed);
    if (quiet_progress_) return;
    int pct   = total_jobs_ > 0 ? (done * 100 / total_jobs_) : 0;
    int filled = 30 * done / std::max(total_jobs_, 1);

    std::cout << "\r" << std::left << std::setw(14) << config_.tag << " [";
    for (int i = 0; i < 30; ++i)
        std::cout << (i < filled ? '#' : '.');
    std::cout << "] " << std::right << std::setw(3) << pct
              << "% (" << done << "/" << total_jobs_ << ")" << std::flush;
}
