#include "node_events_reader.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

using nlohmann::json;

namespace {

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("node_events: " + what);
}

// "0-15 32" (spaces or commas) -> ids.
std::vector<int> parse_ranges(const std::string& text, const std::string& where) {
    std::string spaced = text;
    std::replace(spaced.begin(), spaced.end(), ',', ' ');
    std::istringstream in(spaced);
    std::vector<int> out;
    std::string token;
    while (in >> token) {
        try {
            const std::size_t dash = token.find('-', 1);
            const int lo = std::stoi(token.substr(0, dash));
            const int hi = dash == std::string::npos ? lo : std::stoi(token.substr(dash + 1));
            if (hi < lo) fail(where + ": bad node range '" + token + "'");
            for (int n = lo; n <= hi; ++n) out.push_back(n);
        } catch (const std::logic_error&) {
            fail(where + ": bad node range '" + token + "'");
        }
    }
    return out;
}

std::vector<std::string> names_of(const json& v) {
    if (v.is_array()) return v.get<std::vector<std::string>>();
    return {v.get<std::string>()};
}

int index_of(const std::vector<std::string>& names, const std::string& name,
             const std::string& what, const std::string& where) {
    const auto it = std::find(names.begin(), names.end(), name);
    if (it == names.end()) fail(where + ": unknown " + what + " '" + name + "'");
    return static_cast<int>(it - names.begin());
}

std::vector<int> selected_nodes(const json& w, const SystemModel& sys, const std::string& where) {
    std::vector<int> nodes;
    if (w.contains("nodes")) {
        const json& v = w["nodes"];
        nodes = v.is_string() ? parse_ranges(v.get<std::string>(), where) : v.get<std::vector<int>>();
    }
    if (w.contains("rack"))
        for (const std::string& name : names_of(w["rack"])) {
            const int rack = index_of(sys.racks, name, "rack", where);
            for (int n = 0; n < sys.node_count(); ++n)
                if (sys.nodes[static_cast<std::size_t>(n)].rack == rack) nodes.push_back(n);
        }
    if (w.contains("partition"))
        for (const std::string& name : names_of(w["partition"])) {
            const int part = index_of(sys.partitions, name, "partition", where);
            for (int n = 0; n < sys.node_count(); ++n)
                if (sys.nodes[static_cast<std::size_t>(n)].partition == part) nodes.push_back(n);
        }
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    if (nodes.empty()) fail(where + ": give 'nodes', 'rack' or 'partition'");
    if (nodes.front() < 0 || nodes.back() >= sys.node_count())
        fail(where + ": node ids must be 0.." + std::to_string(sys.node_count() - 1));
    return nodes;
}

// Uniform in (0, 1], the same on every platform.
double unit(std::mt19937_64& rng) {
    return (static_cast<double>(rng() >> 11) + 1.0) / 9007199254740992.0;
}

}  // namespace

NodeEvents node_events_from_json(const json& j, const SystemModel& sys) {
    NodeEvents events;

    if (j.contains("failures")) {
        const json& f = j["failures"];
        events.failures.mtbf_hours = f.value("mtbf_hours", 0.0);
        events.failures.mttr_hours = f.value("mttr_hours", 1.0);
        events.failures.seed       = f.value("seed", std::uint64_t{1});
        if (events.failures.mtbf_hours < 0 || events.failures.mttr_hours <= 0)
            fail("failures: mtbf_hours must not be negative and mttr_hours must be positive");
    }

    if (j.contains("windows")) {
        int count = 0;
        for (const json& w : j["windows"]) {
            NodeWindow window;
            window.name = w.value("name", "window" + std::to_string(count++));
            const std::string where = "'" + window.name + "'";

            const std::string kind = w.value("kind", "failure");
            if (kind == "failure")          window.kind = NodeWindow::Kind::Failure;
            else if (kind == "maintenance") window.kind = NodeWindow::Kind::Maintenance;
            else if (kind == "reservation") window.kind = NodeWindow::Kind::Reservation;
            else fail(where + ": kind must be failure, maintenance or reservation");

            if (!w.contains("start") || !w.contains("end")) fail(where + ": needs 'start' and 'end'");
            window.start  = w["start"].get<double>();
            window.end    = w["end"].get<double>();
            if (!(window.end > window.start)) fail(where + ": must end after it starts");
            window.notice = window.kind == NodeWindow::Kind::Failure
                ? window.start
                : std::min(window.start, w.value("notice", 0.0));
            window.nodes  = selected_nodes(w, sys, where);

            if (w.contains("queue")) {
                if (window.kind != NodeWindow::Kind::Reservation)
                    fail(where + ": only a reservation has a 'queue'");
                const std::string name = w["queue"].get<std::string>();
                for (int q = 0; q < static_cast<int>(sys.queues.size()); ++q)
                    if (sys.queues[static_cast<std::size_t>(q)].name == name) window.queue = q;
                if (window.queue < 0) fail(where + ": the system has no queue '" + name + "'");
            }
            events.windows.push_back(std::move(window));
        }
    }
    return events;
}

NodeEvents load_configured_node_events(const json& cfg, const std::string& config_path,
                                       const SystemModel* sys) {
    if (!cfg.contains("node_events")) return {};
    if (!sys) fail("needs a 'system' or 'system_path'");

    const json& v = cfg["node_events"];
    if (v.is_object()) return node_events_from_json(v, *sys);

    std::string path = v.get<std::string>();
    if (!std::filesystem::exists(path) && !config_path.empty()) {
        const auto beside = std::filesystem::path(config_path).parent_path() / path;
        if (std::filesystem::exists(beside)) path = beside.string();
    }
    std::ifstream file(path);
    if (!file.is_open()) fail("cannot open " + path);
    return node_events_from_json(json::parse(file), *sys);
}

std::vector<NodeWindow> generate_failures(const SystemModel& sys, const FailureModel& model,
                                          SimTime from, SimTime to) {
    std::vector<NodeWindow> out;
    if (!model.enabled() || sys.node_count() == 0 || !(to > from)) return out;

    // Independent failures at rate 1/MTBF per node are, taken together, one
    // stream at N/MTBF that hits a node picked at random.
    std::mt19937_64 rng(model.seed);
    const double between = model.mtbf_hours * 3600.0 / sys.node_count();
    const double repair  = model.mttr_hours * 3600.0;
    SimTime t = from;
    while (true) {
        t += -std::log(unit(rng)) * between;
        if (t >= to) break;
        NodeWindow w;
        w.kind   = NodeWindow::Kind::Failure;
        w.name   = "failure" + std::to_string(out.size());
        w.start  = w.notice = std::floor(t);
        w.end    = w.start + std::max(1.0, std::ceil(-std::log(unit(rng)) * repair));
        w.nodes  = {static_cast<int>(rng() % static_cast<std::uint64_t>(sys.node_count()))};
        out.push_back(std::move(w));
    }
    return out;
}

std::vector<NodeWindow> node_windows_for_run(const NodeEvents& events, const SystemModel& sys,
                                             SimTime first_submit, SimTime last_submit, bool long_tail) {
    std::vector<NodeWindow> windows = events.windows;
    if (events.failures.enabled()) {
        const SimTime tail = std::max<SimTime>((long_tail ? 100 : 7) * 86400.0, 0.25 * (last_submit - first_submit));
        for (NodeWindow& w : generate_failures(sys, events.failures, first_submit, last_submit + tail))
            windows.push_back(std::move(w));
    }
    return windows;
}

std::string node_ranges(const std::vector<int>& nodes) {
    std::string out;
    for (std::size_t i = 0; i < nodes.size();) {
        std::size_t j = i;
        while (j + 1 < nodes.size() && nodes[j + 1] == nodes[j] + 1) ++j;
        if (!out.empty()) out += ' ';
        out += std::to_string(nodes[i]);
        if (j > i) out += '-' + std::to_string(nodes[j]);
        i = j + 1;
    }
    return out;
}
