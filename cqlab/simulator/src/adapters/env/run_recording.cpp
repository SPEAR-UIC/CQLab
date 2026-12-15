#include "run_recording.h"

#include <cmath>

using nlohmann::json;

namespace {

// Four decimals are plenty for a picture and keep the text short. Times too, and
// all of them: a load noted at the instant a job ended must not seem to precede it.
double r4(double x) { return std::round(x * 1e4) / 1e4; }

json rounded(const std::vector<double>& v) {
    json out = json::array();
    for (double x : v) out.push_back(std::isfinite(x) ? json(r4(x)) : json());
    return out;
}

std::vector<std::pair<int, int>> ranges(const std::vector<int>& nodes) {
    std::vector<std::pair<int, int>> out;
    for (int n : nodes) {
        if (!out.empty() && out.back().second == n - 1) out.back().second = n;
        else out.emplace_back(n, n);
    }
    return out;
}

// A new row, or the same one again if the clock has not moved.
template <typename Cols>
bool same_instant(const Cols& c, SimTime t) { return !c.time.empty() && c.time.back() == static_cast<double>(t); }

}  // namespace

void RunRecording::on_allocation(int job_id, SimTime t, const Allocation& a, bool started, double intensity) {
    if (!started) {
        auto it = last_run_.find(job_id);
        if (it != last_run_.end()) runs_[it->second].end = t;
        return;
    }
    Run r;
    r.job = job_id;
    r.start = t;
    r.intensity = intensity;
    std::vector<int> nodes;
    for (const NodeShare& s : a) nodes.push_back(s.node);
    r.nodes = ranges(nodes);
    last_run_[job_id] = runs_.size();
    open_.push_back(runs_.size());
    runs_.push_back(std::move(r));
}

void RunRecording::on_power(SimTime t, const PowerState& state) {
    PowerColumns& c = power_;
    if (same_instant(c, t)) {
        for (auto* v : {&c.time, &c.watts, &c.cap, &c.price, &c.carbon}) v->pop_back();
        c.busy.pop_back();
        c.off.pop_back();
    }
    const PowerConfig& cfg = state.config();
    c.time.push_back(static_cast<double>(t));
    c.watts.push_back(state.watts());
    c.cap.push_back(cfg.has_cap() ? cfg.cap_at(t) : 0.0);
    c.price.push_back(cfg.facility ? cfg.facility->price_per_kwh.at(t) : cfg.price_per_kwh);
    c.carbon.push_back(cfg.facility ? cfg.facility->carbon_g_per_kwh.at(t) : 0.0);
    c.busy.push_back(state.busy_nodes());
    c.off.push_back(state.off_nodes());
}

void RunRecording::on_conditions(SimTime t, const PerfState& state) {
    for (std::size_t i : open_)
        if (const auto* links = state.uplinks_of(runs_[i].job)) {
            runs_[i].uplinks = *links;
            runs_[i].asked = true;
        }
    open_.clear();

    Columns& c = conditions_;
    if (same_instant(c, t)) {
        for (auto* v : {&c.time, &c.stretch, &c.hottest, &c.speed, &c.files, &c.supply}) v->pop_back();
        c.throttled.pop_back();
        if (links_) c.uplinks.pop_back();
    }
    const Conditions now = state.conditions(t);
    const PerformanceConfig& cfg = state.config();
    c.time.push_back(static_cast<double>(t));
    c.stretch.push_back(now.stretch_mean);
    c.hottest.push_back(now.hottest_c);
    c.speed.push_back(now.system_speed);
    c.files.push_back(now.file_system_load);
    c.supply.push_back(cfg.thermal ? cfg.supply_c.at(t) : 0.0);
    c.throttled.push_back(now.throttled_nodes);
    if (!links_) return;
    std::vector<double> links(cfg.group_uplink_gbs.size());
    for (std::size_t g = 0; g < links.size(); ++g) links[g] = state.uplink_load(static_cast<int>(g));
    c.uplinks.push_back(std::move(links));
}

void RunRecording::on_finished(const JobPerfRecord& record) {
    auto it = last_run_.find(record.job_id);
    if (it == last_run_.end()) return;
    runs_[it->second].perf = record;
    runs_[it->second].reported = true;
}

void RunRecording::on_requeue(SimTime t, int job_id, const std::string& reason) {
    requeues_.push_back({t, job_id, reason});
}

json RunRecording::machine_json() const {
    const SystemModel& s = *system_;
    json nodes;
    for (const char* k : {"rack", "group", "partition", "speed", "idle_w", "max_w", "memory_mb", "inlet_c"}) nodes[k] = json::array();
    const PerformanceConfig* perf = s.performance.get();
    const bool grouped = perf && perf->network;
    for (std::size_t i = 0; i < s.nodes.size(); ++i) {
        const SystemModel::Node& n = s.nodes[i];
        nodes["rack"].push_back(n.rack);
        nodes["group"].push_back(grouped ? perf->group_of_node[i] : n.rack);
        nodes["partition"].push_back(n.partition);
        nodes["speed"].push_back(r4(perf ? n.speed : 1.0));
        nodes["idle_w"].push_back(n.idle_watts);
        nodes["max_w"].push_back(n.max_watts);
        nodes["memory_mb"].push_back(n.total.memory_mb);
        nodes["inlet_c"].push_back(perf && !perf->inlet_offset_c.empty() ? r4(perf->inlet_offset_c[i]) : 0.0);
    }
    json m = {
        {"name", s.name}, {"total_procs", s.total_procs()}, {"shared_nodes", s.allocation == AllocationMode::Shared},
        {"racks", s.racks}, {"partitions", s.partitions}, {"nodes", std::move(nodes)},
        {"has_power", s.has_power}, {"max_watts", s.max_watts_total}, {"idle_watts", s.idle_watts_total},
        {"grouped", grouped},
    };
    if (grouped) {
        m["topology"] = perf->topology;
        m["uplink_gbs"] = rounded(perf->group_uplink_gbs);
        if (perf->detours) m["detours"] = true;
        if (perf->detours && perf->adaptive > 0) m["adaptive"] = perf->adaptive;
        if (!perf->grid.empty()) m["grid"] = {{"size", perf->grid}, {"gbs", rounded(perf->link_gbs)}};
    }
    if (perf) {
        m["file_system_gbs"] = perf->file_system_gbs;
        if (perf->thermal)
            m["thermal"] = {{"rack_c_per_kw", perf->rack_c_per_kw}, {"c_per_watt", perf->c_per_watt},
                            {"throttle_c", perf->throttle_c}};
    }
    return m;
}

json RunRecording::to_json(const std::vector<const SimJob*>& jobs, const std::vector<NodeWindow>& windows) const {
    json out;
    out["machine"] = machine_json();

    json list = json::array();
    for (const SimJob* j : jobs)
        list.push_back({
            {"id", j->id}, {"submit", r4(static_cast<double>(j->submit_time))}, {"procs", j->requested.procs},
            {"walltime", r4(static_cast<double>(j->walltime))}, {"user", j->user_id}, {"queue", j->queue_id},
            {"gpus", j->requested.gpus}, {"mem_per_node_mb", j->mem_per_node_mb}, {"power_w", r4(j->power_watts)},
            {"net_gbs", r4(j->net_gbs)}, {"comm_frac", r4(j->comm_frac)}, {"io_gbs", r4(j->io_gbs)}, {"io_frac", r4(j->io_frac)},
            {"neighbor", j->comm_pattern == CommPattern::Neighbor}, {"after", j->after}, {"think", r4(static_cast<double>(j->think_time))},
        });
    out["jobs"] = std::move(list);

    json runs = json::array();
    for (const Run& r : runs_) {
        json row = {{"job", r.job}, {"start", r4(static_cast<double>(r.start))},
                    {"end", r.end < 0 ? json() : json(r4(static_cast<double>(r.end)))},
                    {"nodes", r.nodes}, {"intensity", r4(r.intensity)}};
        json links = json::array();
        for (const auto& [g, rate] : r.uplinks) links.push_back({g, r4(rate)});
        row["uplinks"] = std::move(links);
        if (r.reported)
            row["perf"] = {{"nominal", r4(r.perf.nominal)}, {"run", r4(r.perf.run())}, {"stretch", r4(r.perf.stretch())},
                           {"groups", r.perf.groups}, {"cross", r4(r.perf.cross_share)}, {"comm", r4(r.perf.comm_stretch)},
                           {"compute", r4(r.perf.compute_stretch)}, {"io", r4(r.perf.io_stretch)},
                           {"max_c", r4(r.perf.max_temp_c)}, {"done", r4(r.perf.done)}, {"timed_out", r.perf.timed_out}};
        runs.push_back(std::move(row));
    }
    out["runs"] = std::move(runs);

    out["power"] = {{"time", rounded(power_.time)}, {"watts", rounded(power_.watts)}, {"cap", rounded(power_.cap)},
                    {"price", rounded(power_.price)}, {"carbon", rounded(power_.carbon)}, {"busy", power_.busy}, {"off", power_.off}};
    out["conditions"] = {{"time", rounded(conditions_.time)}, {"stretch", rounded(conditions_.stretch)},
                         {"hottest", rounded(conditions_.hottest)}, {"speed", rounded(conditions_.speed)},
                         {"files", rounded(conditions_.files)}, {"supply", rounded(conditions_.supply)},
                         {"throttled", conditions_.throttled}};
    if (links_) {
        json links = json::array();
        for (const auto& row : conditions_.uplinks) links.push_back(rounded(row));
        out["conditions"]["uplinks"] = std::move(links);
    }

    json down = json::array();
    for (const NodeWindow& w : windows)
        down.push_back({{"name", w.name}, {"kind", node_window_kind_name(w.kind)}, {"notice", r4(static_cast<double>(w.notice))},
                        {"start", r4(static_cast<double>(w.start))}, {"end", r4(static_cast<double>(w.end))}, {"nodes", ranges(w.nodes)}});
    out["windows"] = std::move(down);
    json back = json::array();
    for (const Requeue& q : requeues_)
        back.push_back({{"time", r4(static_cast<double>(q.time))}, {"job", q.job}, {"reason", q.reason}});
    out["requeues"] = std::move(back);
    return out;
}
