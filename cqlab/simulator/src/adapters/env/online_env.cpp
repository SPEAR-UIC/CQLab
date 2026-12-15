#include "online_env.h"

#include <utility>
#include <algorithm>
#include <cmath>
#include <deque>
#include <fstream>
#include <future>
#include <iomanip>
#include <limits>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_set>

#include "../simulation/event.h"
#include "../../core/node.h"
#include "../../io/swf_reader.h"
#include "../../io/system_reader.h"
#include "../../policies/policy_factory.h"

using json = nlohmann::json;

// ── Reward parsing ────────────────────────────────────────────────────────────

RewardType parse_reward_type(const std::string& s) {
    if (s == "neg_avg_wait_delta") return RewardType::NegAvgWaitDelta;
    if (s == "neg_wait_delta")     return RewardType::NegWaitDelta;
    if (s == "util")               return RewardType::Util;
    if (s == "constant")           return RewardType::Constant;
    throw std::runtime_error("online_env: unknown reward type '" + s +
                             "' (neg_avg_wait_delta, neg_wait_delta, util, constant)");
}

WorkloadMode parse_workload_mode(const std::string& s) {
    if (s == "trace")  return WorkloadMode::Trace;
    if (s == "stream") return WorkloadMode::Stream;
    throw std::runtime_error("online_env: unknown workload source '" + s +
                             "' (expected 'trace' or 'stream')");
}

// ── Config loading ────────────────────────────────────────────────────────────

OnlineEnvConfig OnlineEnvConfig::from_json(const json& j, const std::string& config_path) {
    OnlineEnvConfig c;

    // "workload.mode" selects the WORKLOAD SOURCE (trace replay vs event stream).
    // This is deliberately distinct from the top-level "mode" below, which is the
    // SIMULATION SEMANTICS (Normal/Perfect). Two different knobs; keep them apart.
    if (j.contains("workload") && j["workload"].contains("mode"))
        c.workload_mode = parse_workload_mode(j["workload"]["mode"].get<std::string>());

    if (j.contains("cluster") && j["cluster"].contains("total_procs"))
        c.total_procs = j["cluster"]["total_procs"].get<int>();
    else if (j.contains("total_procs"))
        c.total_procs = j["total_procs"].get<int>();

    c.system = load_configured_system(j, config_path);
    if (c.system) {
        c.total_procs = c.system->total_procs();   // the described system wins
        c.allocator   = j.value("allocator", std::string());
        const std::string name = c.allocator.empty() ? c.system->allocator : c.allocator;
        if (!make_allocator(name))
            throw std::runtime_error("online_env: unknown allocator '" + name + "'");
        c.power = apply_power_overrides(c.system->power, *c.system, j);
    }
    c.node_events = load_configured_node_events(j, config_path, c.system.get());
    c.job_power_path = configured_job_power_path(j, config_path);
    if (!c.job_power_path.empty() && (!c.system || !c.system->has_power))
        throw std::runtime_error("online_env: job_power_path needs a system whose nodes declare watts");

    if (c.workload_mode == WorkloadMode::Trace) {
        if (!j.contains("swf_path"))
            throw std::runtime_error(
                "online_env: workload source 'trace' requires 'swf_path' "
                "(set workload.mode='stream' to feed jobs over the wire instead)");
        c.swf_path = j.at("swf_path").get<std::string>();
    } else {  // Stream: no trace to read or infer the cluster from.
        c.swf_path = j.value("swf_path", std::string());  // optional, ignored
        if (c.total_procs <= 0)
            throw std::runtime_error(
                "online_env: workload source 'stream' requires an explicit "
                "'cluster.total_procs' (there is no trace to infer cluster size from)");
    }

    if (j.contains("mode"))
        c.mode = parse_sim_mode(j["mode"].get<std::string>());

    c.max_submits     = j.value("max_submits", INT_MAX);
    c.start_job_index = j.value("start_job_index", 0);

    const std::string times = j.value("backfill_times", std::string("actual"));
    if (j.contains("pool")) {
        for (const auto& p : j["pool"]) {
            PoolEntry e;
            e.type = p.at("type").get<std::string>();
            std::transform(e.type.begin(), e.type.end(), e.type.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            e.window_size = p.value("window_size", INT_MAX);
            if (e.window_size <= 0) e.window_size = 1;
            bool bf = p.value("backfilling", false);
            e.backfill = LegacyDispatchConfig{ bf, p.value("legacy_backfill_mode", bf ? 1 : 0),
                                               p.value("backfill_depth", 0), false,
                                               requested_backfill_times(p.value("backfill_times", times)) };
            c.pool.push_back(std::move(e));
        }
    }
    const std::string space = j.value("action_space", std::string("policy"));
    if (space == "job")         c.action_space = ActionSpace::Job;
    else if (space != "policy") throw std::runtime_error("online_env: unknown action_space '" + space +
                                                         "' (policy, job)");
    if (c.action_space == ActionSpace::Policy && c.pool.empty())
        throw std::runtime_error("online_env: 'pool' must contain at least one policy");
    const int job_backfill = j.value("job_backfill", 1);
    if (job_backfill < 0 || job_backfill > 2)
        throw std::runtime_error("online_env: 'job_backfill' must be 0 (off), 1 (EASY) or 2 (conservative)");
    c.job_backfill = LegacyDispatchConfig{job_backfill > 0, job_backfill, j.value("backfill_depth", 0), false,
                                           requested_backfill_times(times)};
    c.performance  = j.value("performance", true);
    c.machine_obs  = c.action_space == ActionSpace::Job;
    c.feedback     = j.value("feedback", false);
    c.go_on        = std::max(0L, j.value("go_on", 0L));
    if (j.contains("clock") && !j["clock"].is_null()) c.clock = j["clock"].get<double>();
    c.exact_planning = j.value("exact_planning", false);
    c.send_again     = j.value("send_again", false);
    c.usage_half_life = 3600.0 * j.value("usage_half_life_hours", 24.0);
    if (!(c.usage_half_life > 0)) throw std::runtime_error("online_env: 'usage_half_life_hours' must be positive");
    if (c.feedback && c.workload_mode == WorkloadMode::Stream)
        throw std::runtime_error("online_env: 'feedback' needs the trace: in a stream the client decides what comes next");
    c.record       = j.value("record", false);
    c.record_links = j.value("record_links", true);
    if (c.record && !c.system)
        throw std::runtime_error("online_env: 'record' needs a 'system' or 'system_path'");

    if (j.contains("reward"))
        c.reward = parse_reward_type(j["reward"].value("type", std::string("neg_avg_wait_delta")));

    if (j.contains("obs")) {
        c.machine_obs              = j["obs"].value("machine", c.machine_obs);
        c.queue_window             = j["obs"].value("queue_window", 32);
        c.running_obs              = j["obs"].value("running", true);
        c.queue_brief              = j["obs"].value("queue_brief", false);
        c.queue_changes            = j["obs"].value("queue_changes", false);
        c.users_obs                = j["obs"].value("users", false);
        c.include_advisory         = j["obs"].value("include_advisory", false);
        c.advisory_horizon_seconds = j["obs"].value("advisory_horizon_seconds", static_cast<SimTime>(86400));
        c.advisory_interval        = std::max(1, j["obs"].value("advisory_interval", 1));
    }
    if (j.contains("episode"))
        c.randomize_start = j["episode"].value("randomize_start", false);

    c.advisory_csv = j.value("advisory_csv", std::string());

    return c;
}

OnlineEnvConfig OnlineEnvConfig::from_file(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open())
        throw std::runtime_error("online_env: cannot open config: " + path);
    return OnlineEnvConfig::from_json(json::parse(f), path);
}

// ── Construction ──────────────────────────────────────────────────────────────

OnlineEnv::OnlineEnv(OnlineEnvConfig config) : config_(std::move(config)) {
    if (config_.workload_mode == WorkloadMode::Trace) {
        SwfReader reader(config_.swf_path);
        jobs_all_ = reader.read();
        if (!config_.system) drop_node_requirements(jobs_all_);
        apply_job_power(config_.job_power_path, jobs_all_);

        if (config_.total_procs <= 0) config_.total_procs = reader.max_procs();
        if (config_.total_procs <= 0) {
            int m = 1;
            for (const auto& j : jobs_all_) m = std::max(m, j.requested.procs);
            config_.total_procs = m;
        }
    }
    // Stream mode: jobs_all_ stays empty; jobs arrive via submit_jobs(). The
    // cluster size was validated (> 0) in from_json() since it cannot be inferred.
    if (config_.pool.empty() && config_.action_space == ActionSpace::Policy)
        throw std::runtime_error("online_env: empty policy pool");
}

// ── Dispatch (shared by the live callback and advisory rollouts) ──────────────

void OnlineEnv::dispatch_with(Simulator& s, SimTime t,
                              SchedulerPolicy* policy,
                              const LegacyDispatchConfig& bf) const {
    if (!policy) return;
    int primary = 0, backfill = 0;
    std::deque<int> remaining = dispatch_ordered_jobs(s, policy, t, primary, backfill);

    remaining = backfill_remaining_jobs(s, std::move(remaining), t, bf, backfill);
    s.sort_job_queue(remaining);
}

// ── Simulator (re)construction per episode ────────────────────────────────────

void OnlineEnv::build_sim() {
    episode_jobs_.clear();
    submit_cursor_ = 0;
    at_decision_   = false;
    metered_ = from_ = to_ = Mark{};
    finished_work_ = 0;
    from_at_.reset();
    to_at_.reset();
    before_.clear();
    first_counted_ = 0;
    last_counted_  = -1;
    counted_cursor_ = counted_rejected_ = 0;
    to_count_ = counted_over_ = 0;

    if (config_.workload_mode == WorkloadMode::Trace) {
        std::vector<SimJob> jobs = jobs_all_;
        std::stable_sort(jobs.begin(), jobs.end(),
                         [](const SimJob& a, const SimJob& b) { return a.submit_time < b.submit_time; });

        const int n = static_cast<int>(jobs.size());
        int start = std::max(0, std::min(config_.start_job_index, n));

        if (config_.randomize_start && n > 0) {
            int span = std::max(0, n - std::min(config_.max_submits, n));
            if (span > 0) {
                std::mt19937 rng(static_cast<unsigned>(episode_count_) + 1u);
                start = static_cast<int>(rng() % (static_cast<unsigned>(span) + 1u));
            }
        }

        const int remain = n - start;
        const int limit  = start + std::min(config_.max_submits, remain);

        episode_jobs_.assign(jobs.begin() + start, jobs.begin() + limit);
        if (!episode_jobs_.empty()) {
            SimTime origin = episode_jobs_.front().submit_time;   // shift so "now" origin = 0
            for (auto& j : episode_jobs_) j.submit_time -= origin;
            if (config_.clock) set_clock(*config_.clock + origin);
        }
    } else {
        // Stream mode: start with an EMPTY job set; submit_jobs() feeds the
        // sorted tail incrementally. No origin shift — stream submit_times are
        // absolute and must stay on the same clock the client asserts against
        // via stream_advance.
        //
        // TIME ORIGIN CONVENTION: the trace path above (and the offline Driver)
        // shift the timeline to origin 0; stream mode runs on ABSOLUTE time.
        // Per-job WAIT (start - submit) is therefore the quantity comparable
        // across paths (start times differ by the constant origin). This is a
        // deliberate design choice, not a discrepancy — the frontier/horizon
        // logic needs real wall-clock times. See tests/test_online_stream.cpp
        // and docs/live-adapter.md.
        //
        // Reset the frontier state for the new episode.
        asserted_until_.reset();
        stream_ended_ = false;
        known_ids_.clear();
    }

    std::vector<NodeInfo> nodes = config_.system
        ? config_.system->make_nodes()
        : std::vector<NodeInfo>{ NodeInfo(0, "cluster", Resources{ config_.total_procs, 0, 0 }) };
    // Construct empty; Submit events are injected just-in-time in submit-time
    // order by inject_due_submits() as the sim advances — exactly like the
    // offline Driver (driver.cpp:173/:185). Two properties this guarantees:
    //  (1) fidelity: push_event assigns a global incrementing serial and the heap
    //      breaks same-time/same-type ties by serial, so same-time Submits must be
    //      injected in the Driver's sorted order or FCFS queue order diverges;
    //  (2) no future visibility: at any decision point the heap holds only submits
    //      up to that time, so a get_copy() projection fork cannot see future
    //      arrivals. (Preloading all submits at construction would break (2).)
    sim_ = std::make_unique<Simulator>(std::vector<SimJob>{}, std::move(nodes), config_.mode);
    arrivals_.clear();
    order_.clear();
    for (const SimJob& j : episode_jobs_) {
        order_.emplace(j.id, static_cast<int>(arrivals_.size()));
        arrivals_.push_back(j.submit_time);
    }
    if (config_.feedback) sim_->set_followers(take_followers(episode_jobs_));
    sim_->set_exact_planning(config_.exact_planning);
    sim_->set_send_again(config_.send_again);
    if (config_.system) {
        sim_->set_placement(config_.system,
                            make_allocator(config_.allocator.empty() ? config_.system->allocator
                                                                     : config_.allocator));
        recording_ = config_.record ? std::make_unique<RunRecording>(*config_.system, config_.record_links) : nullptr;
        if (recording_) {
            sim_->set_allocation_observer([this](int job, SimTime t, const Allocation& a, bool started) {
                recording_->on_allocation(job, t, a, started, sim_->job_intensity(job));
                if (allocation_observer_) allocation_observer_(job, t, a, started);
            });
        } else if (allocation_observer_) {
            sim_->set_allocation_observer(allocation_observer_);
        }
        sim_->set_requeue_observer([this](SimTime t, int job, Simulator::RequeueReason why, int, double lost) {
            const bool limit = why == Simulator::RequeueReason::TimeLimit;
            losses_[job].redone += lost;
            if (calls_) { news_.cut.push_back(job); cut_now_ = true; }
            ++(limit ? losses_[job].timeouts : losses_[job].restarts);
            delta_.redone_node_s += lost;
            ++(limit ? delta_.timeouts : delta_.restarts);
            if (recording_) recording_->on_requeue(t, job, Simulator::requeue_reason_name(why));
        });
        if (config_.system->has_power) {
            sim_->set_power(config_.power ? config_.power->from_clock(clock_) : config_.system->power);
            metered_watts_ = sim_->power()->watts();
            sim_->set_power_observer([this](SimTime t, const PowerState& state) {
                meter_power(t);
                metered_watts_ = state.watts();
                if (recording_) recording_->on_power(t, state);
                if (power_observer_) power_observer_(t, state);
            });
        }
        if (config_.performance && config_.system->performance) {
            sim_->set_performance();
            sim_->set_perf_observers([this](const JobPerfRecord& r) {
                delta_.extra_node_s += (r.run() - r.nominal * r.done) * r.nodes;
                delta_.timeouts     += r.timed_out ? 1 : 0;
                note_loss(r);
                finished_work_ += r.nominal * r.done * r.nodes;
                if (recording_) recording_->on_finished(r);
            }, recording_ ? [this](SimTime t, const PerfState& state) { recording_->on_conditions(t, state); }
                          : std::function<void(SimTime, const PerfState&)>());
        }
        if (!config_.node_events.empty()) {
            // Random failures need the trace's time span; a stream has none,
            // so there only the windows written in the config apply.
            NodeEvents events = config_.node_events;
            if (episode_jobs_.empty()) events.failures = FailureModel{};
            const SimTime first = episode_jobs_.empty() ? 0 : episode_jobs_.front().submit_time;
            const SimTime last  = episode_jobs_.empty() ? 0 : episode_jobs_.back().submit_time;
            sim_->add_node_windows(node_windows_for_run(events, *config_.system, first, last, config_.go_on > 0));
        }
    }
    // Submits are NOT preloaded — inject_due_submits() feeds them JIT during
    // advance_to_decision(), keeping the heap (and thus every projection fork)
    // free of future arrivals. submit_cursor_ starts at 0.

    pool_policies_.clear();
    for (const auto& e : config_.pool) {
        auto p = make_heuristic_policy(e.type, e.window_size);
        if (!p)
            throw std::runtime_error("online_env: unknown policy type '" + e.type + "'");
        pool_policies_.push_back(std::move(p));
    }

    active_policy_ = nullptr;
    sim_->set_scheduling_callback([this](Simulator& s, SimTime t) {
        if (config_.action_space == ActionSpace::Job) dispatch_job(s, t);
        else dispatch_with(s, t, active_policy_, active_backfill_);
    });
}

// The agent's job goes first: it starts, or it holds the reservation.
void OnlineEnv::dispatch_job(Simulator& s, SimTime t) {
    // One action is for one cycle: those with nobody waiting fire this too.
    const JobAction action = std::exchange(active_job_, JobAction{});
    if (action.job_id < 0) return;                       // wait: the queue stays as it is
    const int id = action.job_id;
    // Whoever starts in this step is placed as the action says, backfilled jobs too.
    const bool own = !action.allocator.empty();
    auto usual = own ? s.swap_allocator(make_allocator(action.allocator)) : nullptr;
    active_job_started_ = action.nodes.empty() ? s.try_start_job(id, t, false)
                                               : s.try_start_job_on_nodes(id, action.nodes, t);
    if (own && !s.exact_planning()) s.swap_allocator(std::move(usual));      // as it was: only the job itself
    std::deque<int> rest;
    for (int other : s.get_job_queue())
        if (other != id) rest.push_back(other);
    if (!active_job_started_) {
        const bool only = calls_ && selection_.only;     // nobody but the chosen may slip in ahead
        const std::deque<int> all = only ? s.get_job_queue() : std::deque<int>{};
        if (only) {
            std::unordered_set<int> chosen;
            for (const JobAction& a : selection_.first) chosen.insert(a.job_id);
            rest.erase(std::remove_if(rest.begin(), rest.end(), [&](int other) { return !chosen.count(other); }), rest.end());
        }
        rest.push_front(id);
        int backfilled = 0;
        rest = backfill_remaining_jobs(s, std::move(rest), t, config_.job_backfill, backfilled);
        if (only) {                                      // in the order they stood in
            const std::unordered_set<int> running(s.running_jobs().begin(), s.running_jobs().end());
            rest.clear();
            for (int other : all)
                if (!running.count(other)) rest.push_back(other);
        }
    }
    if (own && s.exact_planning()) s.swap_allocator(std::move(usual));
    s.sort_job_queue(rest);
    if (active_job_started_ && !rest.empty())
        s.inject_scheduling_cycle();                     // ask again at the same instant
}

// Energy, and what it cost, since the last look. Cost and carbon count the
// static PUE; the full facility model is in offline runs only.
void OnlineEnv::meter_power(SimTime now) {
    const PowerConfig& cfg = sim_->power()->config();
    const FacilityConfig* facility = cfg.facility.get();
    SimTime t = metered_until_;
    while (t < now) {
        SimTime until = now;
        double price = cfg.price_per_kwh, carbon = 0;
        if (facility) {
            price  = facility->price_per_kwh.at(t);
            carbon = facility->carbon_g_per_kwh.at(t);
            until  = std::min({now, facility->price_per_kwh.next_change(t), facility->carbon_g_per_kwh.next_change(t)});
        }
        const double joules = metered_watts_ * static_cast<double>(until - t);
        delta_.energy_j += joules;
        delta_.cost     += joules / 3.6e6 * cfg.pue * price;
        delta_.co2_g    += joules / 3.6e6 * cfg.pue * carbon;
        metered_.energy_j += joules;
        metered_.cost     += joules / 3.6e6 * cfg.pue * price;
        metered_.co2_g    += joules / 3.6e6 * cfg.pue * carbon;
        t = until;
    }
    metered_until_ = std::max(metered_until_, now);
}

json OnlineEnv::tally_json(const Tally& t) {
    return {{"wait_s", t.wait_s}, {"bsld10", t.bsld10}, {"energy_j", t.energy_j}, {"cost", t.cost},
            {"co2_g", t.co2_g}, {"extra_node_s", t.extra_node_s}, {"started", t.started},
            {"finished", t.finished}, {"timeouts", t.timeouts},
            {"redone_node_s", t.redone_node_s}, {"restarts", t.restarts}};
}

int OnlineEnv::policy_index(const std::string& type) const {
    for (std::size_t i = 0; i < config_.pool.size(); ++i)
        if (config_.pool[i].type == type) return static_cast<int>(i);
    return -1;
}

// Where a run's extra time came from. The stretches are averages over the run, so
// their parts only nearly add up; the total is exact and is shared out by them.
void OnlineEnv::note_loss(const JobPerfRecord& r) {
    const double extra = (r.run() - r.nominal * r.done) * r.nodes;
    const SimJob& j = sim_->get_job(r.job_id);
    const PerformanceConfig& cfg = *config_.system->performance;
    const double f = std::clamp(j.comm_frac, 0.0, 1.0);
    const double h = cfg.file_system_gbs > 0 ? std::clamp(j.io_frac, 0.0, 1.0 - f) : 0.0;
    const double network = std::max(0.0, f * (r.comm_stretch - 1.0)), files = std::max(0.0, h * (r.io_stretch - 1.0));
    const double nodes = (1.0 - f - h) * (r.compute_stretch - 1.0);
    const double sum = network + files + nodes, all = r.stretch() - 1.0;
    const bool steady = cfg.system_speed.min() == 1.0 && cfg.system_speed.max() == 1.0;
    Loss& loss = losses_[r.job_id];
    loss.timeouts += r.timed_out ? 1 : 0;
    nodes_used_[r.job_id] = r.nodes;
    if (extra <= 0.0 || sum <= 0.0) {                    // faster than nominal, or slowed by nothing else
        (extra <= 0.0 || steady ? loss.nodes : loss.machine) += extra;
        return;
    }
    const double share = steady || sum > all ? 1.0 : sum / all;   // of the loss that these three explain
    loss.network += extra * share * network / sum;
    loss.files   += extra * share * files / sum;
    loss.nodes   += extra * share * nodes / sum;
    loss.machine += extra * (1.0 - share);
}

OnlineEnv::Mark OnlineEnv::machine_at(SimTime t) {
    if (sim_->power()) meter_power(t);
    Mark m = metered_;
    m.time = t;
    m.work_node_s = finished_work_;
    if (sim_->performance()) {
        m.work_node_s += sim_->performance()->work_under_way(t);
    } else {
        for (int id : sim_->completed_jobs()) m.work_node_s += sim_->job_run_seconds(id) * sim_->get_job(id).requested.procs;
        for (int id : sim_->running_jobs())
            m.work_node_s += std::max(0.0, static_cast<double>(t - sim_->job_start_time(id))) * sim_->get_job(id).requested.procs;
    }
    return m;
}

void OnlineEnv::mark(long first, long last, long skip, long count) {
    if (!sim_) throw std::runtime_error("online_env: call reset() first");
    if (first < 0 || last < first || last >= static_cast<long>(arrivals_.size()))
        throw std::runtime_error("online_env: 'first' and 'last' are not jobs of this episode");
    const SimTime now = sim_->current_time();
    before_ = started_ids_;
    const long asked = skip > 0 ? -1 : first;
    std::vector<char> gone(arrivals_.size(), 0);
    for (int id : before_)
        if (const auto place = order_.find(id); place != order_.end()) gone[static_cast<std::size_t>(place->second)] = 1;
    while (first < last && (gone[static_cast<std::size_t>(first)] || skip > 0)) skip -= gone[static_cast<std::size_t>(first++)] ? 0 : 1;
    if (count > 0) {
        long at = first - 1;
        for (long left = count; left > 0 && at + 1 < static_cast<long>(arrivals_.size());) left -= gone[static_cast<std::size_t>(++at)] ? 0 : 1;
        last = std::max(first, at);
    }
    first_counted_ = first;
    last_counted_  = last;
    counted_cursor_ = counted_rejected_ = 0;
    counted_over_ = 0;
    to_count_ = last - first + 1;
    for (int id : before_) {
        const auto place = order_.find(id);
        if (place != order_.end() && place->second >= first && place->second <= last) --to_count_;
    }
    from_at_ = std::max(arrivals_[static_cast<std::size_t>(asked < 0 ? first : asked)], now);
    to_at_   = std::max(arrivals_[static_cast<std::size_t>(last)], *from_at_ + 3600.0);
    if (*from_at_ <= now) measure_by(std::nextafter(now, std::numeric_limits<SimTime>::infinity()));
    if (done_) measure_by(std::nullopt);
}

void OnlineEnv::measure_by(std::optional<SimTime> next) {
    for (auto [due, mark] : {std::pair{&from_at_, &from_}, std::pair{&to_at_, &to_}}) {
        if (!*due || (next && !(*next > **due))) continue;
        *mark = machine_at(next ? **due : sim_->current_time());
        due->reset();
    }
}

bool OnlineEnv::counts(int id) const {
    const auto place = order_.find(id);
    return place != order_.end() && place->second >= first_counted_ && (last_counted_ < 0 || place->second <= last_counted_)
        && !before_.count(id);
}

json OnlineEnv::marks() const {
    const auto say = [](const Mark& m) -> json {
        return {{"time", m.time}, {"energy_j", m.energy_j}, {"cost", m.cost}, {"co2_g", m.co2_g}, {"work_node_s", m.work_node_s}};
    };
    long refused = 0;
    for (int id : sim_->rejected_jobs()) {
        const auto place = order_.find(id);
        refused += place != order_.end() && place->second <= last_counted_ ? 1 : 0;
    }
    return {{"from", say(from_)}, {"to", say(to_)}, {"turned_away", refused}};
}

bool OnlineEnv::all_counted() {
    if (config_.go_on <= 0 || last_counted_ < 0) return false;
    const auto look = [this](const std::vector<int>& over, std::size_t& cursor) {
        for (; cursor < over.size(); ++cursor) counted_over_ += counts(over[cursor]) ? 1 : 0;
    };
    look(sim_->completed_jobs(), counted_cursor_);
    look(sim_->rejected_jobs(), counted_rejected_);
    return counted_over_ >= to_count_;
}

json OnlineEnv::outcomes() const {
    json id = json::array(), order = id, procs = id, asked = id, user = id, nominal = id, wait = id, turnaround = id, bsld = id,
         network = id, nodes = id, files = id, machine = id, used = id,
         counted = id, timeouts = id, restarts = id, redone = id;
    const auto whole = [](double x) { return std::round(x * 10.0) / 10.0; };
    for (int i : sim_->completed_jobs()) {
        const SimJob& j = sim_->get_job(i);
        const double run = sim_->job_run_seconds(i);
        const double waited = static_cast<double>(sim_->job_start_time(i) - j.submit_time);
        id.push_back(i);
        const auto place = order_.find(i);
        order.push_back(place == order_.end() ? -1 : place->second);
        turnaround.push_back(static_cast<double>(sim_->job_end_time(i) - j.submit_time));
        procs.push_back(j.requested.procs);
        const auto held = nodes_used_.find(i);
        used.push_back(held == nodes_used_.end() ? 0 : held->second);      // 0: no performance model, nothing lost
        asked.push_back(static_cast<double>(sim_->job_first_asked(i)));
        user.push_back(j.user_id);
        nominal.push_back(static_cast<double>(j.run_time));
        wait.push_back(waited);
        bsld.push_back(std::max(1.0, (waited + run) / std::max(run, 10.0)));
        const auto it = losses_.find(i);
        const Loss loss = it == losses_.end() ? Loss{} : it->second;
        network.push_back(whole(loss.network));
        nodes.push_back(whole(loss.nodes));
        files.push_back(whole(loss.files));
        machine.push_back(whole(loss.machine));
        counted.push_back(counts(i) ? 1 : 0);
        timeouts.push_back(loss.timeouts);
        restarts.push_back(loss.restarts);
        redone.push_back(whole(loss.redone));
    }
    return {{"id", std::move(id)}, {"order", std::move(order)}, {"turnaround", std::move(turnaround)}, {"procs", std::move(procs)}, {"nodes", std::move(used)}, {"walltime", std::move(asked)}, {"user", std::move(user)},
            {"nominal", std::move(nominal)}, {"wait", std::move(wait)}, {"bsld", std::move(bsld)},
            {"lost_network", std::move(network)}, {"lost_nodes", std::move(nodes)}, {"lost_files", std::move(files)},
            {"lost_machine", std::move(machine)}, {"counted", std::move(counted)}, {"timeouts", std::move(timeouts)},
            {"restarts", std::move(restarts)}, {"redone", std::move(redone)}};
}

json OnlineEnv::recording() const {
    if (!recording_) throw std::runtime_error("online_env: nothing is recorded; set \"record\": true");
    std::vector<const SimJob*> jobs;                     // future arrivals stay unknown here too
    std::deque<SimJob> asked_first;
    for (std::size_t i = 0; i < submit_cursor_; ++i)
        if (episode_jobs_[i].submit_time <= sim_->current_time()) jobs.push_back(&episode_jobs_[i]);
    for (int id : sim_->submitted_followers())
        if (const SimJob& j = sim_->get_job(id); j.submit_time <= sim_->current_time()) {
            if (sim_->job_first_asked(id) != j.walltime) {       // sent again with more time: what it asked for at first
                asked_first.push_back(j);
                asked_first.back().walltime = sim_->job_first_asked(id);
            }
            jobs.push_back(sim_->job_first_asked(id) != j.walltime ? &asked_first.back() : &j);
        }
    json out = recording_->to_json(jobs, sim_->node_windows());
    if (config_.clock) out["clock"] = static_cast<double>(clock_);
    if (last_counted_ >= 0) {
        json aside = json::array();
        for (const SimJob* j : jobs)
            if (!counts(j->id)) aside.push_back(j->id);
        out["not_counted"] = std::move(aside);
    }
    if (!arrivals_.empty())
        out["last_arrival"] = config_.go_on > 0 ? arrivals_[std::min(arrivals_.size(), static_cast<std::size_t>(config_.go_on)) - 1] : arrivals_.back();     // how far it goes, for a picture of a match still running
    return out;
}

int OnlineEnv::pending_arrivals() const {
    if (!sim_) return 0;
    const SimTime now = sim_->current_time();
    int count = 0;
    for (const auto& j : episode_jobs_)
        if (j.submit_time > now) ++count;
    return count;
}

// Just-in-time Submit injection: inject (register + push) only the IMMINENT
// submit batch — those whose submit_time is <= min(next heap event, next pending
// submit). Bounding by the *minimum* is what keeps the heap clean: injecting up
// to a far-future End event would pull in every submit before that End, leaking
// future arrivals into projection forks. Same-time ties (a submit and a heap
// event at the same instant) are injected together and ordered by the heap's own
// event priority, so this matches the offline Driver's schedule exactly.
void OnlineEnv::inject_due_submits(std::optional<Event> next_ev, SimTime horizon) {
    if (submit_cursor_ >= episode_jobs_.size()) return;
    const SimTime next_submit_time = episode_jobs_[submit_cursor_].submit_time;
    SimTime bound = next_ev ? std::min(next_ev->time, next_submit_time)
                            : next_submit_time;
    // Never inject past the client-asserted horizon: a delivered submit beyond it
    // could still be preceded by an as-yet-undelivered earlier arrival. In trace
    // mode horizon is +inf, so this cap is a no-op and injection is bit-identical.
    if (bound > horizon) bound = horizon;
    while (submit_cursor_ < episode_jobs_.size() &&
           episode_jobs_[submit_cursor_].submit_time <= bound) {
        const SimJob& j = episode_jobs_[submit_cursor_++];
        sim_->register_job(j);
        sim_->create_submit_event(j.submit_time, j.id);
    }
}

// The largest time the env may simulate to. Trace mode and a stream that has
// ended are unbounded (+inf); an open stream is bounded by the client's latest
// asserted-complete horizon (or -inf before any assertion — cannot advance yet).
SimTime OnlineEnv::stream_horizon() const {
    if (config_.workload_mode == WorkloadMode::Trace || stream_ended_)
        return std::numeric_limits<SimTime>::infinity();
    return asserted_until_.value_or(-std::numeric_limits<SimTime>::infinity());
}

const char* OnlineEnv::status_string(AdvanceResult r) {
    switch (r) {
        case AdvanceResult::Decision: return "decision";
        case AdvanceResult::Call:     return "call";
        case AdvanceResult::Waiting:  return "waiting_for_events";
        case AdvanceResult::Terminal: return "terminal";
    }
    return "terminal";
}

// ── Event advancement ─────────────────────────────────────────────────────────
// Advance until the next decision point (a SchedulingCycle with a non-empty
// queue). SchedulingCycles with an empty queue are auto-consumed (nothing to
// decide). Returns false when the simulation is fully drained.

AdvanceResult OnlineEnv::advance_to_decision() {
    const SimTime horizon = stream_horizon();
    while (true) {
        inject_due_submits(sim_->peek(), horizon);  // JIT submits, capped at horizon
        auto next_ev = sim_->peek();
        const SimTime now = sim_->current_time();
        if (calls_ && look_again_ && next_ev && next_ev->time > now) note_conditions();
        const SimTime at = calls_ ? std::max(until_ ? *until_ : next_call(), now) : kNever;      // when the agent is to be heard
        if (to_at_ && next_ev) measure_by(std::min(next_ev->time, at));                         // it may change what comes after
        const bool over = all_counted();
        const bool no_more_jobs = submit_cursor_ >= episode_jobs_.size() &&
            (config_.workload_mode == WorkloadMode::Trace || stream_ended_);
        if (!next_ev || over || (no_more_jobs && sim_->only_node_windows_left())) {
            if (to_at_ && (over || config_.workload_mode == WorkloadMode::Trace)) measure_by(std::nullopt);
            // Nothing runs, nothing comes, and somebody waits: an agent that lets nobody start is asked why.
            if (calls_ && !over && selection_.only && oldest() >= 0) {
                if (!until_) due(now, Calls::Stuck);
                return AdvanceResult::Call;
            }
            // Heap drained. In an open stream more events may still arrive, so
            // this is the frontier (wait), not the end. Trace mode / ended stream
            // has nothing more coming -> terminal.
            if (config_.workload_mode == WorkloadMode::Stream && !stream_ended_)
                return AdvanceResult::Waiting;
            return AdvanceResult::Terminal;
        }
        // The next event lies beyond the proven-complete horizon. Stop here and
        // wait rather than consuming it — this is what bounds EVENT processing
        // (e.g. an End at 1500) by the asserted horizon T, not just submit
        // injection: a submit at 1200 could still legitimately arrive. Never
        // triggers in trace mode (horizon is +inf).
        if (next_ev->time > horizon)
            return AdvanceResult::Waiting;
        if (calls_) {
            // A question comes before the choice at its instant, but not between an answer and the choice it is for.
            const bool choosing = next_ev->type == EventType::SchedulingCycle;
            if (at < next_ev->time || (at == next_ev->time && choosing && !(answered_ && at == now))) {
                sim_->wait_until(at);
                return AdvanceResult::Call;
            }
        }
        if (next_ev->type == EventType::SchedulingCycle && !sim_->get_job_queue().empty() &&
            (config_.action_space != ActionSpace::Job || oldest() >= 0))
            return AdvanceResult::Decision;
        const std::size_t refused = sim_->rejected_jobs().size();
        const Event e = sim_->step();
        if (calls_) note_event(e, refused);
    }
}

// ── Asking an agent now and then ──────────────────────────────────────────────

void OnlineEnv::ask_when(Calls calls) {
    if (!sim_) throw std::runtime_error("online_env: call reset() first");
    if (!(calls.every >= 0) || !(calls.gap >= 0)) throw std::runtime_error("online_env: 'every' and 'gap' are seconds, 0 or more");
    for (const JobRule& r : calls.when)
        if (r.uses_jobs()) throw std::runtime_error("online_env: a condition looks at the machine, not at a job");
    last_call_ = sim_->current_time();
    tick_      = calls.every > 0 ? last_call_ + calls.every : kNever;
    due_at_    = kNever;
    due_why_   = 0;
    news_      = News{};
    was_true_.assign(calls.when.size(), 0);
    turned_    = was_true_;
    calls_     = std::move(calls);
    note_conditions();                                   // what is true already does not turn true
    due_at_ = kNever;
    due_why_ = 0;
    turned_.assign(calls_->when.size(), 0);
}

SimTime OnlineEnv::next_call() const {
    const SimTime at = std::min(tick_, due_at_);
    return at == kNever ? at : std::max(at, last_call_ + calls_->gap);
}

void OnlineEnv::note_event(const Event& e, std::size_t refused) {
    look_again_ = true;
    if (e.type == EventType::SchedulingCycle) answered_ = false;
    unsigned why = 0;
    if (std::exchange(cut_now_, false)) why |= Calls::Cut;
    else if (e.type == EventType::End) { why |= Calls::Ended; news_.ended.push_back(e.job_id); }
    if (e.type == EventType::Submit && sim_->rejected_jobs().size() == refused) { why |= Calls::Sent; news_.sent.push_back(e.job_id); }
    if (e.type == EventType::NodeWindowStart || e.type == EventType::NodeWindowEnd || e.type == EventType::NodeWindowNotice) {
        why |= Calls::Nodes;
        (e.type == EventType::NodeWindowStart ? news_.down : news_.up) += e.type == EventType::NodeWindowNotice ? 0
            : static_cast<int>(sim_->node_windows()[static_cast<std::size_t>(e.job_id)].nodes.size());
        news_.notice = news_.notice || e.type == EventType::NodeWindowNotice;
    }
    if (why &= calls_->kinds) due(e.time, why);
}

void OnlineEnv::note_conditions() {
    look_again_ = false;
    for (std::size_t i = 0; i < calls_->when.size(); ++i) {
        JobRule::Values v{};
        look_at_machine(calls_->when[i], v);
        const double x = calls_->when[i](v);
        const char yes = x != 0.0 && !std::isnan(x) ? 1 : 0;
        if (yes && !was_true_[i]) {
            turned_[i] = 1;
            due(sim_->current_time(), Calls::When);
        }
        was_true_[i] = yes;
    }
}

void OnlineEnv::select(Selection s) {
    for (const JobAction& a : s.first) check_place(a.allocator);
    check_place(s.allocator);
    if (s.lots >= 0 && !dice_) dice_.emplace(static_cast<std::uint32_t>(s.lots));
    selection_ = std::move(s);
    if (done_ || sim_->get_job_queue().empty() || oldest() < 0) return;
    sim_->inject_scheduling_cycle();
    answered_ = at_decision_ = true;
}

JobAction OnlineEnv::selected() {
    const auto& queue = sim_->get_job_queue();
    auto& first = selection_.first;
    if (!first.empty()) {                                    // those that have started are done with
        const std::unordered_set<int> waiting(queue.begin(), queue.end());
        first.erase(std::remove_if(first.begin(), first.end(), [&](const JobAction& a) { return !waiting.count(a.job_id); }), first.end());
    }
    for (const JobAction& a : first) {
        if (sim_->held_by_limit(a.job_id)) continue;
        JobAction out = a;
        if (out.allocator.empty()) out.allocator = selection_.allocator;
        return out;
    }
    if (selection_.only) return JobAction{};
    return JobAction{selection_.lots >= 0 ? drawn() : selection_.rule ? lowest(*selection_.rule) : oldest(), selection_.allocator, {}};
}

json OnlineEnv::go(long started, std::optional<SimTime> until) {
    if (!calls_) throw std::runtime_error("online_env: say ask_when first");
    if (done_) throw std::runtime_error("online_env: go() after the end; call reset()");
    until_ = until;
    Tally since;
    StepFacts f;
    long steps = 0;
    do {
        const bool act = at_decision_;
        if (act) {
            active_job_ = selected();
            active_job_started_ = false;
        }
        f = perform_step(act);
        add(since, delta_);
        steps += act ? 1 : 0;
    } while (f.ended == AdvanceResult::Decision && (started <= 0 || since.started < started));
    const SimTime now = sim_->current_time();
    json call;
    if (f.ended == AdvanceResult::Call && !until_) {
        json why = json::array();
        if (tick_ <= now) {
            due_why_ |= Calls::Timer;
            tick_ += calls_->every * (std::floor((now - tick_) / calls_->every) + 1.0);
        }
        for (const auto& [bit, name] : {std::pair{Calls::Timer, "timer"}, {Calls::Sent, "sent"}, {Calls::Ended, "ended"}, {Calls::Cut, "cut"},
                                        {Calls::Nodes, "nodes"}, {Calls::Stuck, "stuck"}})
            if (due_why_ & bit) why.push_back(name);
        for (std::size_t i = 0; i < turned_.size(); ++i)
            if (turned_[i]) why.push_back(static_cast<int>(i));          // the number of the condition
        call["why"] = std::move(why);
        last_call_ = now;
        due_at_ = kNever;
        due_why_ = 0;
        turned_.assign(turned_.size(), 0);
    }
    if (done_ || call.contains("why")) {
        call["news"] = {{"sent", news_.sent}, {"started", news_.started}, {"ended", news_.ended}, {"cut", news_.cut},
                        {"nodes_down", news_.down}, {"nodes_up", news_.up}, {"notice", news_.notice}};
        news_ = News{};
    }
    until_.reset();
    json out = report_step(f);
    out["info"]["since"] = tally_json(since);
    out["info"]["steps"] = steps;
    out["info"]["call"] = std::move(call);
    return out;
}

// Set terminal/decision flags from an advance result and build the transition
// return shared by reset()/stream_advance()/stream_end(). step() builds its own
// (it also carries reward/info) but sets the same flags + status.
json OnlineEnv::observe_after_advance(AdvanceResult r) {
    at_decision_ = (r == AdvanceResult::Decision);
    done_        = (r == AdvanceResult::Terminal);

    json out;
    out["obs"]    = build_obs();
    out["status"] = status_string(r);
    out["done"]   = done_;
    out["info"]   = { { "episode", episode_count_ }, { "action_count", action_count() } };
    if (r == AdvanceResult::Waiting) {
        out["info"]["frontier"] = {
            { "current_time",      static_cast<double>(sim_->current_time()) },
            { "asserted_until",    asserted_until_ ? json(static_cast<double>(*asserted_until_)) : json() },
            { "pending_delivered", static_cast<int>(episode_jobs_.size() - submit_cursor_) },
            { "stream_ended",      stream_ended_ },
        };
    }
    if (done_) out["info"]["summary"] = episode_summary();
    return out;
}

// ── reset ─────────────────────────────────────────────────────────────────────

json OnlineEnv::reset() {
    ++episode_count_;
    build_sim();
    step_index_ = 0;
    started_ids_.clear();
    delta_ = totals_ = Tally{};
    losses_.clear();
    nodes_used_.clear();
    book_ = UserBook(config_.usage_half_life);
    told_.clear();
    dice_.reset();
    selection_ = Selection{};
    calls_.reset();
    metered_until_ = 0;
    completed_note_cursor_  = 0;
    completed_agg_cursor_   = 0;
    completed_agg_wait_sum_ = 0.0;
    completed_agg_count_    = 0;

    if (!config_.advisory_csv.empty() && config_.include_advisory && !advisory_file_.is_open()) {
        advisory_file_.open(config_.advisory_csv, std::ios::trunc);
        advisory_file_ << "cycle,sim_time,committed_policy,policy,"
                          "proj_avg_wait,proj_jobs_completed,queue_measured\n";
    }

    // Trace mode: advances straight to the first decision (or terminal). Stream
    // mode: starts empty, so this returns waiting_for_events until the client
    // feeds jobs and calls stream_advance.
    return observe_after_advance(advance_to_decision());
}

// ── step ──────────────────────────────────────────────────────────────────────

void OnlineEnv::check_action(const JobAction& action) const {
    if (config_.action_space != ActionSpace::Job)
        throw std::runtime_error("online_env: job actions need \"action_space\": \"job\"");
    if (calls_)
        throw std::runtime_error("online_env: this agent is asked now and then; use go()");
    if (done_)
        throw std::runtime_error("online_env: step() after episode end; call reset()");
    if (!at_decision_)
        throw std::runtime_error("online_env: step() with no decision pending");
    check_place(action.allocator);
    if (!action.nodes.empty() && !config_.system)
        throw std::runtime_error("online_env: placing a job needs a 'system'");
    if (action.job_id >= 0) {
        const auto& queue = sim_->get_job_queue();
        if (std::find(queue.begin(), queue.end(), action.job_id) == queue.end())
            throw std::runtime_error("online_env: job " + std::to_string(action.job_id) + " is not waiting");
        if (sim_->held_by_limit(action.job_id))
            throw std::runtime_error("online_env: job " + std::to_string(action.job_id) + " is held back by a limit");
    }
}

void OnlineEnv::check_place(const std::string& allocator) const {
    if (allocator.empty()) return;
    if (!make_allocator(allocator)) throw std::runtime_error("online_env: unknown allocator '" + allocator + "'");
    if (!config_.system) throw std::runtime_error("online_env: placing a job needs a 'system'");
}

json OnlineEnv::step(const JobAction& action) {
    check_action(action);
    active_job_ = action;
    active_job_started_ = false;
    json out = take_step("job");
    out["info"]["job_started"] = active_job_started_;
    return out;
}

json OnlineEnv::limit_users(int jobs, int procs) {
    if (!sim_) throw std::runtime_error("online_env: call reset() first");
    sim_->set_user_limits({jobs, procs});
    Tally since;
    while (at_decision_ && oldest() < 0) {
        active_job_ = JobAction{};
        perform_step();
        add(since, delta_);
    }
    return {{"obs", build_obs()}, {"done", done_}, {"info", {{"since", tally_json(since)}}}};
}

json OnlineEnv::run(const JobRule* rule, const std::string& allocator, long started, long arrived, long lots) {
    check_action(JobAction{-1, allocator, {}});
    if (arrived >= static_cast<long>(arrivals_.size()))
        throw std::runtime_error("online_env: 'arrived' is beyond the last job");
    const SimTime until = arrived < 0 ? std::numeric_limits<SimTime>::max() : arrivals_[static_cast<std::size_t>(arrived)];
    Tally since;
    if (sim_->current_time() >= until)
        return {{"obs", build_obs()}, {"done", done_}, {"info", {{"since", tally_json(since)}, {"steps", 0}}}};
    if (lots >= 0 && !dice_) dice_.emplace(static_cast<std::uint32_t>(lots));      // a match played in parts goes on with the same
    StepFacts f;
    long steps = 0;
    do {
        active_job_ = JobAction{lots >= 0 ? drawn() : rule ? lowest(*rule) : oldest(), allocator, {}};
        active_job_started_ = false;
        f = perform_step();
        add(since, delta_);
        ++steps;
    } while (at_decision_ && (started <= 0 || since.started < started) && sim_->current_time() < until);
    json out = report_step(f);
    out["info"]["job_started"] = active_job_started_;
    out["info"]["since"] = tally_json(since);
    out["info"]["steps"] = steps;
    return out;
}

// This episode begins `seconds` after some Monday, midnight.
void OnlineEnv::set_clock(SimTime seconds) {
    constexpr SimTime week = 7 * 86400.0;
    clock_ = std::fmod(std::fmod(seconds, week) + week, week);
    if (!config_.system) return;
    if (!timeless_) timeless_ = config_.system;
    auto now = std::make_shared<SystemModel>(*timeless_);
    now->power = timeless_->power.from_clock(clock_);
    if (timeless_->performance) {
        auto perf = std::make_shared<PerformanceConfig>(*timeless_->performance);
        perf->system_speed = perf->system_speed.from_clock(clock_);
        perf->supply_c     = perf->supply_c.from_clock(clock_);
        now->performance = std::move(perf);
    }
    config_.system = std::move(now);
}

// The names mean here what CQLab gives its own formulas (formula.py, job_values and
// machine_values); those that cost something are worked out only if they are used.
void OnlineEnv::look_at_machine(const JobRule& rule, JobRule::Values& v) const {
    const SimTime now = sim_->current_time();
    v[JobRule::Free]    = sim_->available_procs();
    v[JobRule::Total]   = sim_->total_procs();
    v[JobRule::Queue]   = static_cast<double>(sim_->get_job_queue().size());
    v[JobRule::Running] = static_cast<double>(sim_->running_jobs().size());
    const double day = std::fmod(static_cast<double>(now + clock_), 86400.0);
    v[JobRule::Hour]    = (day < 0 ? day + 86400.0 : day) / 3600.0;
    v[JobRule::Headroom] = std::numeric_limits<double>::infinity();
    v[JobRule::Stretch]  = 1.0;
    if (config_.system && sim_->power()) {
        const PowerState& power = *sim_->power();
        const PowerConfig& cfg = power.config();
        v[JobRule::Draw] = power.watts();
        const double cap = cfg.has_cap() ? cfg.cap_at(now) : 0.0;
        if (cap != 0.0) v[JobRule::Headroom] = cap - power.watts();
        v[JobRule::Price]  = cfg.facility ? cfg.facility->price_per_kwh.at(now) : cfg.price_per_kwh;
        v[JobRule::Carbon] = cfg.facility ? cfg.facility->carbon_g_per_kwh.at(now) : 0.0;
    }
    if (config_.system && sim_->performance()) {
        const PerfState& perf = *sim_->performance();
        if (rule.uses(JobRule::NetworkLoad) && config_.system->performance->network) {
            const int groups = static_cast<int>(config_.system->performance->group_uplink_gbs.size());
            double most = groups > 0 ? perf.uplink_load(0) : 0.0;
            for (int g = 1; g < groups; ++g) most = std::max(most, perf.uplink_load(g));
            v[JobRule::NetworkLoad] = most;
        }
        if (rule.uses(JobRule::FileLoad) || rule.uses(JobRule::Heat) || rule.uses(JobRule::Stretch)) {
            const Conditions c = perf.conditions(now);
            v[JobRule::FileLoad] = c.file_system_load;
            v[JobRule::Heat]     = c.hottest_c;
            v[JobRule::Stretch]  = c.stretch_mean;
        }
    }
    if (rule.uses(JobRule::Longest) || rule.uses(JobRule::Demand)) {
        const auto [longest, demand] = waiting_in_all();
        v[JobRule::Longest] = longest;
        v[JobRule::Demand]  = demand;
    }
}

// How long somebody has waited at most, and the processors that all who wait ask for.
std::pair<double, double> OnlineEnv::waiting_in_all() const {
    double longest = 0.0, demand = 0.0;
    for (int id : sim_->get_job_queue()) {
        longest = std::max(longest, static_cast<double>(sim_->current_time() - sim_->job_sent(id)));
        demand += sim_->get_job(id).requested.procs;
    }
    return {longest, demand};
}

int OnlineEnv::lowest(const JobRule& rule) {
    JobRule::Values v{};
    const SimTime now = sim_->current_time();
    const int free = sim_->available_procs();
    look_at_machine(rule, v);
    const bool limited = sim_->has_limits(), users = rule.uses_users();
    if (users) look_at_users();
    int best = -1;
    double best_value = 0.0;
    std::size_t at = 0;
    for (int id : sim_->get_job_queue()) {
        const std::size_t row = at++;
        if (limited && sim_->held_by_limit(id)) continue;
        const SimJob& j = sim_->get_job(id);
        if (users) {
            const Turn& turn = turns_[row];
            v[JobRule::Used]        = book_.used(turn.user);
            v[JobRule::Share]       = book_.share();
            v[JobRule::UserJobs]    = book_.jobs(turn.user);
            v[JobRule::UserProcs]   = book_.procs(turn.user);
            v[JobRule::UserWaiting] = book_.waiting(turn.user);
            v[JobRule::Turn]        = turn.before;
        }
        v[JobRule::Procs]    = j.requested.procs;
        v[JobRule::Walltime] = static_cast<double>(sim_->job_walltime_for(id));
        v[JobRule::Waited]   = static_cast<double>(now - sim_->job_sent(id));
        v[JobRule::Fits]     = j.requested.procs <= free ? 1.0 : 0.0;
        v[JobRule::Power]    = std::max(0.0, j.power_watts);
        v[JobRule::Memory]   = static_cast<double>(j.mem_per_node_mb);
        v[JobRule::Net]      = j.net_gbs;
        v[JobRule::Comm]     = j.comm_frac;
        v[JobRule::Neighbor] = j.comm_pattern == CommPattern::Neighbor ? 1.0 : 0.0;
        v[JobRule::Files]    = j.io_gbs * j.requested.procs;
        v[JobRule::Io]       = j.io_frac;
        v[JobRule::Gpus]     = j.requested.gpus;
        v[JobRule::User]     = static_cast<double>(j.user_id);
        const double x = rule(v);
        if (!std::isnan(x) && (best < 0 || x < best_value)) {
            best = id;
            best_value = x;
        }
    }
    return best >= 0 ? best : oldest();
}

int OnlineEnv::drawn() {
    const auto& queue = sim_->get_job_queue();
    const bool limited = sim_->has_limits();
    std::uint32_t n = 0;
    for (int id : queue) n += !(limited && sim_->held_by_limit(id));
    n = std::min(n, static_cast<std::uint32_t>(std::max(0, config_.queue_window)));      // no more than a client could see
    if (n == 0) return -1;
    std::uint32_t k = dice_->below(n);
    for (int id : queue)
        if (!(limited && sim_->held_by_limit(id)) && k-- == 0) return id;
    return -1;
}

int OnlineEnv::oldest() const {
    const auto& queue = sim_->get_job_queue();
    if (!sim_->has_limits()) return queue.empty() ? -1 : queue.front();
    for (int id : queue)
        if (!sim_->held_by_limit(id)) return id;
    return -1;
}

void OnlineEnv::look_at_users() {
    book_.look(*sim_, sim_->current_time());
    turns_.clear();
    std::vector<int> seen(static_cast<std::size_t>(book_.users()), 0);
    for (int id : sim_->get_job_queue()) {
        const int user = book_.meet(sim_->get_job(id).user_id);
        turns_.push_back({user, seen[static_cast<std::size_t>(user)]++});
    }
}

void OnlineEnv::add(Tally& to, const Tally& t) {
    to.wait_s += t.wait_s;       to.bsld10 += t.bsld10;
    to.energy_j += t.energy_j;   to.cost += t.cost;
    to.co2_g += t.co2_g;         to.extra_node_s += t.extra_node_s;
    to.started += t.started;     to.finished += t.finished;
    to.timeouts += t.timeouts;   to.restarts += t.restarts;
    to.redone_node_s += t.redone_node_s;
}

json OnlineEnv::step(int action) {
    if (config_.action_space != ActionSpace::Policy)
        throw std::runtime_error("online_env: this environment takes job actions (\"action_space\": \"job\")");
    if (done_)
        throw std::runtime_error("online_env: step() after episode end; call reset()");
    if (!at_decision_)
        throw std::runtime_error("online_env: step() with no decision pending "
            "(status is waiting_for_events); feed jobs then call stream_advance/stream_end");
    if (action < 0 || action >= static_cast<int>(pool_policies_.size()))
        throw std::runtime_error("online_env: action out of range: " + std::to_string(action));

    // Per-cycle projection log: uses the projections cached for THIS decision
    // (computed in the preceding build_obs) plus the committed policy = the
    // action being applied now. Written before dispatch.
    if (advisory_file_.is_open())
        write_advisory_rows(step_index_, sim_->current_time(), config_.pool[action].type);

    // Apply the chosen policy at the pending decision point.
    active_policy_   = pool_policies_[action].get();
    active_backfill_ = config_.pool[action].backfill;
    return take_step(config_.pool[action].type);
}

json OnlineEnv::take_step(const std::string& /*committed*/) { return report_step(perform_step()); }

OnlineEnv::StepFacts OnlineEnv::perform_step(bool act) {
    const SimTime prev_time = sim_->current_time();
    delta_ = Tally{};
    if (act) {
        const Event e = sim_->step();  // fires the callback -> dispatch_with(active_policy_) or dispatch_job()
        if (calls_) note_event(e, sim_->rejected_jobs().size());
    }

    const AdvanceResult adv = advance_to_decision();
    const SimTime cur    = sim_->current_time();
    ++step_index_;

    // Credit newly started jobs since the last observation.
    double wait_sum = 0.0;
    int    newly    = 0;
    auto note = [&](int id) {
        if (started_ids_.count(id)) return;
        SimTime st = sim_->job_start_time(id);
        if (st < 0) return;
        started_ids_.insert(id);
        wait_sum += static_cast<double>(st - sim_->get_job(id).submit_time);
        ++newly;
        if (calls_) news_.started.push_back(id);
    };
    for (int id : sim_->running_jobs()) note(id);   // bounded by concurrent jobs
    // Only the newly-completed tail can hold a job that started AND completed
    // within this interval without ever being observed in running_jobs_; every
    // older completion was already noted when it first appeared. Equivalent to
    // scanning all completions, without the per-cycle O(N) rescan.
    const std::vector<int>& done_jobs = sim_->completed_jobs();
    for (std::size_t i = completed_note_cursor_; i < done_jobs.size(); ++i) {
        note(done_jobs[i]);
        const double run  = sim_->job_run_seconds(done_jobs[i]);
        const double wait = static_cast<double>(sim_->job_start_time(done_jobs[i])
                                                - sim_->get_job(done_jobs[i]).submit_time);
        delta_.bsld10 += std::max(1.0, (wait + run) / std::max(run, 10.0));
        ++delta_.finished;
    }
    completed_note_cursor_ = done_jobs.size();

    if (sim_->power()) meter_power(cur);
    delta_.wait_s  = wait_sum;
    delta_.started = newly;
    add(totals_, delta_);
    done_        = (adv == AdvanceResult::Terminal);
    at_decision_ = (adv == AdvanceResult::Decision);
    if (adv == AdvanceResult::Call) {                    // a choice may be pending at this very instant
        const auto next = sim_->peek();
        at_decision_ = next && next->time == cur && next->type == EventType::SchedulingCycle && oldest() >= 0;
    }
    return {prev_time, cur, newly, wait_sum, adv};
}

json OnlineEnv::report_step(const StepFacts& f) {
    const int newly = f.started;
    const double wait_sum = f.waited;
    const AdvanceResult adv = f.ended;
    const int total = sim_->total_procs();
    const double util = total > 0
        ? static_cast<double>(total - sim_->available_procs()) / total
        : 0.0;

    double reward = 0.0;
    switch (config_.reward) {
        case RewardType::NegAvgWaitDelta: reward = newly > 0 ? -(wait_sum / newly) / 3600.0 : 0.0; break;
        case RewardType::NegWaitDelta:    reward = -wait_sum / 3600.0; break;
        case RewardType::Util:            reward = util; break;
        case RewardType::Constant:        reward = 0.0; break;
    }

    json out;
    out["obs"]       = build_obs();
    out["reward"]    = reward;
    out["done"]      = done_;
    out["status"]    = status_string(adv);
    out["truncated"] = false;
    out["info"] = {
        { "jobs_started",     newly },
        { "wait_delta",       wait_sum },
        { "interval_seconds", static_cast<double>(f.now - f.before) },
        { "util",             util },
        { "completed",        static_cast<int>(sim_->completed_jobs().size()) },
        { "rejected",         static_cast<int>(sim_->rejected_jobs().size()) },
        { "delta",            tally_json(delta_) },
    };
    if (sim_->power())
        out["info"]["power_watts"] = sim_->power()->watts();
    if (adv == AdvanceResult::Waiting) {
        out["info"]["frontier"] = {
            { "current_time",      static_cast<double>(sim_->current_time()) },
            { "asserted_until",    asserted_until_ ? json(static_cast<double>(*asserted_until_)) : json() },
            { "pending_delivered", static_cast<int>(episode_jobs_.size() - submit_cursor_) },
            { "stream_ended",      stream_ended_ },
        };
    }
    if (done_) {
        out["info"]["summary"] = episode_summary();
        if (advisory_file_.is_open()) advisory_file_.flush();
    }
    return out;
}

// ── Stream ingestion ──────────────────────────────────────────────────────────
// submit_jobs registers delivered jobs into the sorted, un-injected tail; it
// never advances the clock and never throws on a bad job (bad jobs come back as
// structured rejections so a live adapter can log-and-skip). stream_advance /
// stream_end move the asserted-complete horizon and then advance the sim.

json OnlineEnv::submit_jobs(const json& msg) {
    if (config_.workload_mode != WorkloadMode::Stream)
        throw std::runtime_error("online_env: submit_job requires workload.mode='stream'");

    std::vector<json> items;
    if (msg.contains("jobs") && msg["jobs"].is_array()) {
        for (const auto& jj : msg["jobs"]) items.push_back(jj);
    } else if (msg.contains("job")) {
        items.push_back(msg["job"]);
    }

    json accepted = json::array();
    json rejected = json::array();
    const std::size_t tail_start = submit_cursor_;
    const std::size_t before     = episode_jobs_.size();

    auto reject = [&](const json& src, const char* reason, json extra = json::object()) {
        json r = extra;
        r["job_id"] = (src.is_object() && src.contains("id")) ? src["id"] : json();
        r["reason"] = reason;
        rejected.push_back(std::move(r));
    };

    for (const auto& jj : items) {
        if (!jj.is_object() || !jj.contains("id") || !jj.contains("submit_time")
            || !jj.contains("requested_walltime") || !jj.contains("runtime")
            || !jj.contains("requested_procs")) {
            reject(jj, "malformed");
            continue;
        }

        long long id = 0, procs = 0;
        double submit_time = 0.0, req_wall = 0.0, runtime = 0.0;
        try {
            id          = jj["id"].get<long long>();
            submit_time = jj["submit_time"].get<double>();
            req_wall    = jj["requested_walltime"].get<double>();
            runtime     = jj["runtime"].get<double>();
            procs       = jj["requested_procs"].get<long long>();
        } catch (const std::exception&) {
            reject(jj, "malformed");
            continue;
        }

        if (stream_ended_) { reject(jj, "stream_ended"); continue; }
        if (known_ids_.count(static_cast<int>(id))) { reject(jj, "duplicate_id"); continue; }

        // Accepting a job at or behind the asserted-complete frontier would
        // rewrite already-settled simulated history — reject it, naming the
        // frontier so the adapter can see it advanced its window too aggressively.
        const SimTime frontier = asserted_until_.value_or(-std::numeric_limits<SimTime>::infinity());
        if (submit_time <= frontier) {
            reject(jj, "behind_frontier",
                   { { "frontier_time", static_cast<double>(frontier) },
                     { "submit_time", submit_time } });
            continue;
        }

        std::string why;
        auto rec = make_swf_job_record(
            id, submit_time, req_wall, runtime, procs,
            jj.value("allocated_procs", 0LL), jj.value("requested_memory", 0LL),
            jj.value("user_id", -1LL), jj.value("group_id", -1LL),
            jj.value("queue_id", -1LL), &why);
        if (!rec) { reject(jj, why.c_str()); continue; }
        if (!config_.system) rec->requested.memory_mb = 0;   // the single pool has no nodes to check it against

        episode_jobs_.push_back(*rec);
        known_ids_.insert(static_cast<int>(id));
        accepted.push_back(static_cast<int>(id));
    }

    // Keep the un-injected tail sorted by submit_time; stable so same-time ties
    // preserve delivery order — the same tie rule the trace path gets from its
    // stable_sort, which the stream==trace equivalence test depends on. Only the
    // tail beyond the cursor is reordered; injected jobs are settled.
    if (episode_jobs_.size() != before) {
        std::stable_sort(episode_jobs_.begin() + static_cast<std::ptrdiff_t>(tail_start),
                         episode_jobs_.end(),
                         [](const SimJob& a, const SimJob& b) { return a.submit_time < b.submit_time; });
    }

    return { { "accepted", accepted }, { "rejected", rejected } };
}

json OnlineEnv::stream_advance(SimTime until) {
    if (config_.workload_mode != WorkloadMode::Stream)
        throw std::runtime_error("online_env: stream_advance requires workload.mode='stream'");
    if (stream_ended_)
        throw std::runtime_error("online_env: stream_advance after stream_end");
    if (asserted_until_ && until < *asserted_until_)
        throw std::runtime_error("online_env: stream_advance 'until' must be monotonic (got "
            + std::to_string(until) + " < asserted " + std::to_string(*asserted_until_) + ")");
    asserted_until_ = until;
    return observe_after_advance(advance_to_decision());
}

json OnlineEnv::stream_end() {
    if (config_.workload_mode != WorkloadMode::Stream)
        throw std::runtime_error("online_env: stream_end requires workload.mode='stream'");
    stream_ended_ = true;   // horizon becomes +inf; run out remaining decisions
    return observe_after_advance(advance_to_decision());
}

// ── Observation ───────────────────────────────────────────────────────────────

json OnlineEnv::build_pool_json() const {
    json p = json::array();
    for (const auto& e : config_.pool) p.push_back(e.type);
    return p;
}

json OnlineEnv::job_facts(int id) const {
    const SimJob& j = sim_->get_job(id);
    json row = {
        { "id",       id },
        { "procs",    j.requested.procs },
        { "walltime", static_cast<double>(sim_->job_walltime_for(id)) },
    };
    if (config_.machine_obs) {   // what is known of the job before it runs; never its run time
        row["user"]            = j.user_id;
        row["queue"]           = j.queue_id;
        row["gpus"]            = j.requested.gpus;
        row["mem_per_node_mb"] = j.mem_per_node_mb;
        row["power_w"]         = j.power_watts;
        row["net_gbs"]         = j.net_gbs;
        row["comm_frac"]       = j.comm_frac;
        row["io_gbs"]          = j.io_gbs;
        row["io_frac"]         = j.io_frac;
        row["neighbor"]        = j.comm_pattern == CommPattern::Neighbor;
        row["priority"]        = j.priority;
    }
    return row;
}

// The same queue in few words, for a client that remembers: most of a long queue is the same from one
// decision to the next.
//   "new"     job_facts() and "sent" of those it does not know yet, or that were sent again
//   "ids"     who waits, in order, and "turns", how many of the same user wait before each
//   "users"   [user, used, jobs, procs, waiting] of everybody with a waiting job; "share" is the same for all
json OnlineEnv::build_queue_changes(bool users, bool limited) {
    json fresh = json::array(), ids = json::array(), turns = json::array(), people = json::array();
    std::vector<char> met(users ? static_cast<std::size_t>(book_.users()) : 0, 0);
    std::size_t at = 0;
    int k = 0;
    for (int id : sim_->get_job_queue()) {
        const std::size_t row = at++;
        if (limited && sim_->held_by_limit(id)) continue;      // it could not be picked
        if (k++ >= config_.queue_window) break;
        const std::pair<SimTime, SimTime> now_is{sim_->job_sent(id), sim_->job_walltime_for(id)};
        const auto known = told_.find(id);
        if (known == told_.end() || known->second != now_is) {
            told_[id] = now_is;
            fresh.push_back(job_facts(id));
            fresh.back()["sent"] = static_cast<double>(now_is.first);
        }
        ids.push_back(id);
        if (!users) continue;
        const Turn& turn = turns_[row];
        turns.push_back(turn.before);
        if (char& here = met[static_cast<std::size_t>(turn.user)]; !here) {
            here = 1;
            people.push_back({ sim_->get_job(id).user_id, book_.used(turn.user), book_.jobs(turn.user), book_.procs(turn.user), book_.waiting(turn.user) });
        }
    }
    json q = { { "new", std::move(fresh) }, { "ids", std::move(ids) } };
    if (users) {
        q["turns"] = std::move(turns);
        q["users"] = std::move(people);
        q["share"] = book_.share();
    }
    return q;
}

json OnlineEnv::build_obs() {
    json o;
    o["step"] = step_index_;
    o["time"] = static_cast<double>(sim_->current_time());
    if (config_.clock) o["clock"] = static_cast<double>(clock_);

    const int total = sim_->total_procs();
    const int free  = sim_->available_procs();
    o["system"] = {
        { "total_procs",   total },
        { "free_procs",    free },
        { "util",          total > 0 ? static_cast<double>(total - free) / total : 0.0 },
        { "running_count", static_cast<int>(sim_->running_jobs().size()) },
        { "queue_len",     static_cast<int>(sim_->get_job_queue().size()) },
        { "rejected",      static_cast<int>(sim_->rejected_jobs().size()) },
    };
    if (config_.action_space == ActionSpace::Job) {
        const auto [longest, demand] = waiting_in_all();
        o["system"]["longest_wait"] = longest;
        o["system"]["demand_procs"] = demand;
    }

    // Fold only newly-completed jobs into the running wait sum (completed_jobs_ is
    // append-only). Bit-identical to summing all completions from scratch each
    // cycle, since the fold order matches the vector's index order.
    const std::vector<int>& completed = sim_->completed_jobs();
    for (std::size_t i = completed_agg_cursor_; i < completed.size(); ++i) {
        SimTime st = sim_->job_start_time(completed[i]);
        if (st >= 0) {
            completed_agg_wait_sum_ +=
                static_cast<double>(st - sim_->get_job(completed[i]).submit_time);
            ++completed_agg_count_;
        }
    }
    completed_agg_cursor_ = completed.size();
    o["metrics"] = {
        { "avg_wait_so_far", completed_agg_count_ > 0
                                 ? completed_agg_wait_sum_ / completed_agg_count_ : 0.0 },
        { "completed",       static_cast<int>(completed_agg_count_) },
    };

    const SimTime now = sim_->current_time();
    json q = json::array();
    int k = 0;
    const bool users = config_.users_obs && config_.action_space == ActionSpace::Job, limited = sim_->has_limits() && config_.action_space == ActionSpace::Job;
    if (users) look_at_users();
    std::size_t at = 0;
    if (!config_.queue_changes) for (int id : sim_->get_job_queue()) {
        const std::size_t row_number = at++;
        if (limited && sim_->held_by_limit(id)) continue;      // it could not be picked
        if (k++ >= config_.queue_window) break;
        if (config_.queue_brief) {
            q.push_back({{ "id", id }});
            continue;
        }
        q.push_back(job_facts(id));
        json& row = q.back();
        row["waited"] = static_cast<double>(now - sim_->job_sent(id));
        if (config_.machine_obs && users) {
            const Turn& turn = turns_[row_number];
            row["used"]         = book_.used(turn.user);
            row["share"]        = book_.share();
            row["user_jobs"]    = book_.jobs(turn.user);
            row["user_procs"]   = book_.procs(turn.user);
            row["user_waiting"] = book_.waiting(turn.user);
            row["turn"]         = turn.before;
        }
    }
    o["queue"] = config_.queue_changes ? build_queue_changes(users, limited) : std::move(q);

    json r = json::array();
    if (config_.running_obs) for (int id : sim_->running_jobs()) {
        const SimJob& j = sim_->get_job(id);
        SimTime end = sim_->get_job_end_time(id);
        r.push_back({
            { "id",        id },
            { "procs",     j.requested.procs },
            { "walltime",  static_cast<double>(sim_->job_walltime_for(id)) },
            { "remaining", static_cast<double>(std::max<SimTime>(0, end - now)) },
        });
        if (config_.machine_obs && sim_->performance())
            r.back()["stretch"] = sim_->performance()->stretch_of(id);
    }
    o["running"] = r;
    if (config_.machine_obs && config_.system) o["machine"] = build_machine_json();

    o["pool"] = build_pool_json();
    const bool project_now = config_.include_advisory &&
        (config_.advisory_interval <= 1 || step_index_ % config_.advisory_interval == 0);
    if (project_now) {
        compute_projections();
        json arr = json::array();
        for (const auto& p : last_projections_) {
            arr.push_back({
                { "policy",            p.policy },
                { "proj_avg_wait",     p.avg_wait },
                { "proj_jobs_started", p.jobs_started },
                { "queue_measured",    p.queue_measured },
            });
        }
        o["advisory"] = arr;
    } else {
        last_projections_.clear();  // no projection this cycle (interval skip)
    }
    return o;
}

// The machine as an agent can see it: free nodes by group, power, network, heat.
json OnlineEnv::build_machine_json() const {
    json m;
    const SystemModel& sys = *config_.system;
    const SimTime now = sim_->current_time();
    const PerformanceConfig* perf = sys.performance.get();
    const auto& groups = perf && perf->network ? perf->group_nodes : sys.rack_nodes;
    const std::vector<Resources>& free = sim_->free_view();
    json free_procs = json::array();
    for (const auto& members : groups) {
        int n = 0;
        for (int node : members) n += free[static_cast<std::size_t>(node)].procs;
        free_procs.push_back(n);
    }
    m["group_kind"]       = perf && perf->network ? "network_group" : "rack";
    m["free_procs_by_group"] = std::move(free_procs);
    if (const PowerState* power = sim_->power()) {
        const PowerConfig& cfg = power->config();
        m["power_w"]      = power->watts();
        m["power_max_w"]  = sys.max_watts_total;
        m["power_cap_w"]  = cfg.has_cap() ? cfg.cap_at(now) : 0.0;
        m["price_per_kwh"]    = cfg.facility ? cfg.facility->price_per_kwh.at(now) : cfg.price_per_kwh;
        m["carbon_g_per_kwh"] = cfg.facility ? cfg.facility->carbon_g_per_kwh.at(now) : 0.0;
    }
    if (const PerfState* state = sim_->performance()) {
        const Conditions c = state->conditions(now);
        json load = json::array();
        if (perf->network)
            for (int g = 0; g < static_cast<int>(perf->group_uplink_gbs.size()); ++g)
                load.push_back(state->uplink_load(g));
        m["uplink_load"]     = std::move(load);
        m["file_system_load"] = c.file_system_load;
        m["stretch_mean"]    = c.stretch_mean;
        m["system_speed"]    = c.system_speed;
        m["hottest_c"]       = c.hottest_c;
        m["throttled_nodes"] = c.throttled_nodes;
    }
    return m;
}

// ── Advisory projections ──────────────────────────────────────────────────────
// For each pool policy, snapshot the live sim, roll it forward a bounded horizon
// under that policy, and measure the currently queued jobs. Rollout copies see
// no future arrivals (online-consistent). `avg_wait` is over jobs that STARTED
// within the horizon (wait is a start-time quantity); `jobs_completed` counts
// queued jobs whose End fired within the horizon.

Projection OnlineEnv::project_policy(const PoolEntry& entry, SimTime deadline) const {
    auto policy = make_heuristic_policy(entry.type, entry.window_size);
    SchedulerPolicy* pol = policy.get();
    LegacyDispatchConfig bf = entry.backfill;

    // Projection copy: starts append-only history empty (O(running), not O(N)).
    // A bounded rollout never reads pre-fork history, so this is behaviour-
    // identical to get_copy(false) here — see tests/test_online_projection_copy.cpp.
    Simulator copy = sim_->get_projection_copy();
    copy.set_scheduling_callback([this, pol, bf](Simulator& s, SimTime t) {
        dispatch_with(s, t, pol, bf);
    });

    std::vector<int> queued(copy.get_job_queue().begin(), copy.get_job_queue().end());

    auto nx = copy.peek();
    if (!nx || nx->type != EventType::SchedulingCycle)
        copy.inject_scheduling_cycle();

    // Roll the fork forward under this policy up to the bounded horizon. (An early
    // stop once all queued jobs have started was tried and reverted: it can't help
    // the case that matters — under heavy congestion the queue doesn't drain within
    // the horizon, so there's no tail to skip, and the per-start bookkeeping only
    // added overhead. Measured neutral/slightly slower; see git history / notes.)
    while (copy.has_events()) {
        auto e = copy.peek();
        if (!e || e->time > deadline) break;
        copy.step();
    }

    std::unordered_set<int> completed(copy.completed_jobs().begin(), copy.completed_jobs().end());

    Projection p;
    p.policy         = entry.type;
    p.queue_measured = static_cast<int>(queued.size());
    double wsum = 0.0;
    for (int id : queued) {
        SimTime st = copy.job_start_time(id);
        if (st >= 0 && st <= deadline) {
            wsum += static_cast<double>(st - copy.get_job(id).submit_time);
            ++p.jobs_started;
        }
        if (completed.count(id)) ++p.jobs_completed;
    }
    p.avg_wait = p.jobs_started > 0 ? wsum / p.jobs_started : 0.0;
    return p;
}

void OnlineEnv::compute_projections() {
    last_projections_.clear();
    SimTime t0 = sim_->current_time();
    if (auto nx = sim_->peek(); nx && nx->type == EventType::SchedulingCycle)
        t0 = nx->time;
    const SimTime deadline = t0 + config_.advisory_horizon_seconds;

    const std::size_t n = config_.pool.size();
    last_projections_.assign(n, Projection{});

    // Each pool policy's projection is independent — it rolls its OWN
    // get_projection_copy() forward under one policy, and the job table is
    // shared-const, so concurrent reads are safe. These rollouts dominate the
    // online-advisory cost, so fan them out across cores. Results are written by
    // index, preserving pool order (advisory.csv output is unchanged).
    if (n <= 1) {
        for (std::size_t i = 0; i < n; ++i)
            last_projections_[i] = project_policy(config_.pool[i], deadline);
        return;
    }
    std::vector<std::future<Projection>> futs;
    futs.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const PoolEntry* e = &config_.pool[i];   // stable address into config_.pool
        futs.push_back(std::async(std::launch::async,
            [this, e, deadline] { return project_policy(*e, deadline); }));
    }
    for (std::size_t i = 0; i < n; ++i)
        last_projections_[i] = futs[i].get();
}

void OnlineEnv::write_advisory_rows(int cycle, SimTime t, const std::string& committed) {
    if (!advisory_file_.is_open()) return;
    for (const auto& p : last_projections_) {
        advisory_file_ << cycle << ",";
        advisory_file_ << std::defaultfloat << std::setprecision(17) << t << ",";
        advisory_file_ << committed << "," << p.policy << ",";
        advisory_file_ << std::fixed << std::setprecision(4) << p.avg_wait << ",";
        advisory_file_ << p.jobs_completed << "," << p.queue_measured << "\n";
    }
}

// ── Episode summary ───────────────────────────────────────────────────────────

json OnlineEnv::episode_summary() const {
    std::vector<double> waits;
    SimTime earliest = std::numeric_limits<SimTime>::max();
    for (int id : sim_->completed_jobs()) {
        const SimJob& j = sim_->get_job(id);
        SimTime st = sim_->job_start_time(id);
        if (st >= 0) waits.push_back(static_cast<double>(st - j.submit_time));
        earliest = std::min(earliest, j.submit_time);
    }

    double avg = 0.0;
    for (double w : waits) avg += w;
    avg = waits.empty() ? 0.0 : avg / waits.size();

    auto pct = [](std::vector<double> v, double q) -> double {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        std::size_t idx = static_cast<std::size_t>(std::ceil(q * v.size()));
        if (idx > 0) --idx;
        if (idx >= v.size()) idx = v.size() - 1;
        return v[idx];
    };
    double p90 = pct(waits, 0.90);
    double p99 = pct(waits, 0.99);

    SimTime makespan = waits.empty() ? 0 : sim_->current_time() -
                       (earliest == std::numeric_limits<SimTime>::max() ? 0 : earliest);

    return {
        { "avg_wait",  avg },
        { "p90_wait",  p90 },
        { "p99_wait",  p99 },
        { "makespan",  static_cast<double>(makespan) },
        { "completed", static_cast<int>(waits.size()) },
        { "rejected",  static_cast<int>(sim_->rejected_jobs().size()) },
        { "unfinished", static_cast<int>(sim_->get_job_queue().size() + sim_->running_jobs().size()) },
        { "totals",    tally_json(totals_) },
    };
}
