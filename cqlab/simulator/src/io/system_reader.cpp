#include "system_reader.h"

#include <cmath>
#include <numeric>
#include <random>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

using json = nlohmann::json;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("system model: " + what);
}

// Names -> dense indices, in first-seen order.
class NameIndex {
public:
    explicit NameIndex(std::vector<std::string>& names) : names_(names) {}
    int get(const std::string& name) {
        auto it = index_.find(name);
        if (it != index_.end()) return it->second;
        const int id = static_cast<int>(names_.size());
        names_.push_back(name);
        index_.emplace(name, id);
        return id;
    }
private:
    std::vector<std::string>&            names_;
    std::unordered_map<std::string, int> index_;
};

Resources read_resources(const json& j, const std::string& where) {
    Resources r;
    r.procs     = j.value("procs", 1);
    r.memory_mb = j.value("memory_mb", 0L);
    r.gpus      = j.value("gpus", 0);
    if (r.procs <= 0)     fail(where + ": 'procs' must be positive");
    if (r.memory_mb < 0)  fail(where + ": 'memory_mb' must not be negative");
    if (r.gpus < 0)       fail(where + ": 'gpus' must not be negative");
    return r;
}

// A node's watts: its own keys, else the defaults from the system's "power" block.
struct NodeWatts { double idle = 0.0, max = 0.0, off = 0.0; };

NodeWatts read_watts(const json& j, const NodeWatts& defaults, const std::string& where) {
    NodeWatts w;
    w.idle = j.value("idle_watts", defaults.idle);
    w.max  = j.value("max_watts",  defaults.max);
    w.off  = j.value("off_watts",  defaults.off);
    if (w.idle < 0 || w.max < 0 || w.off < 0) fail(where + ": watts must not be negative");
    if (w.max > 0 && w.idle > w.max) fail(where + ": 'idle_watts' exceeds 'max_watts'");
    if (w.max > 0 && w.off > w.idle) fail(where + ": 'off_watts' exceeds 'idle_watts'");
    if (w.max <= 0 && (w.idle > 0 || w.off > 0)) fail(where + ": 'max_watts' is required with other watts");
    return w;
}

SystemModel::Node make_node(const std::string& name, const Resources& total, int rack,
                            int partition, const NodeWatts& w) {
    SystemModel::Node n{name, total, rack, partition};
    n.idle_watts = w.idle;
    n.max_watts  = w.max;
    n.off_watts  = w.off;
    return n;
}

// More than any machine has; a slip of the pen should not eat all memory.
constexpr double kMostNodes = 2e6;

void add_group(SystemModel& sys, NameIndex& racks, NameIndex& partitions,
               const json& g, std::size_t group_index, const NodeWatts& defaults) {
    const std::string name  = g.value("name", "g" + std::to_string(group_index));
    const std::string where = "node group '" + name + "'";
    const double asked = g.value("count", 0.0);
    if (!(asked >= 1)) fail(where + ": 'count' must be positive");
    if (asked + static_cast<double>(sys.nodes.size()) > kMostNodes)
        fail(where + ": more than " + std::to_string(static_cast<int>(kMostNodes)) + " nodes");
    const int count = static_cast<int>(asked);

    const Resources total   = read_resources(g, where);
    const int per_rack      = g.value("nodes_per_rack", 0);
    if (per_rack < 0) fail(where + ": 'nodes_per_rack' must not be negative");
    const int partition     = partitions.get(g.value("partition", std::string("default")));
    const NodeWatts watts   = read_watts(g, defaults, where);

    for (int i = 0; i < count; ++i) {
        const int rack_no = per_rack > 0 ? i / per_rack : 0;
        const int rack    = racks.get(name + "-r" + std::to_string(rack_no));
        sys.nodes.push_back(make_node(name + "-" + std::to_string(i), total, rack, partition, watts));
    }
}

void check_power_config(const PowerConfig& p, const SystemModel& sys) {
    if (p.pue < 1.0)          fail("power: 'pue' must be at least 1");
    if (p.cap_watts < 0)      fail("power: 'cap_watts' must not be negative");
    if (p.boot_seconds < 0)   fail("power: 'boot_seconds' must not be negative");
    if (p.price_per_kwh < 0)  fail("power: 'price_per_kwh' must not be negative");
    if (!sys.has_power) {
        if (p.facility) fail("power: a 'facility' block needs 'max_watts' on every node");
        if (p.has_cap() || p.shuts_down())
            fail("power: a cap or idle shutdown needs 'max_watts' on every node");
        return;
    }
    // The least the machine can draw: everything off, or idle if nodes never power off.
    const double floor_watts = p.shuts_down() ? sys.off_watts_total : sys.idle_watts_total;
    if (p.has_cap() && p.lowest_cap() < floor_watts)
        fail(std::string("power: ") + (p.cap_schedule ? "the lowest cap of the schedule" : "'cap_watts'") +
             " (" + std::to_string(p.lowest_cap()) +
             ") is below what the machine draws with no jobs (" + std::to_string(floor_watts) + ")");
}

std::string find_beside(const std::string& path, const std::string& base_dir) {
    if (std::filesystem::exists(path) || base_dir.empty()) return path;
    const auto beside = std::filesystem::path(base_dir) / path;
    return std::filesystem::exists(beside) ? beside.string() : path;
}

// "time,value" rows; a header line, blank lines and # comments are skipped.
Signal signal_from_csv(const std::string& path, const std::string& what) {
    std::ifstream f(path);
    if (!f.is_open()) fail(what + ": cannot open " + path);
    std::vector<SimTime> times;
    std::vector<double>  values;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const std::size_t comma = line.find(',');
        if (comma == std::string::npos) continue;
        try {
            const double t = std::stod(line.substr(0, comma));
            const double v = std::stod(line.substr(comma + 1));
            times.push_back(t);
            values.push_back(v);
        } catch (const std::exception&) {
            if (!times.empty()) fail(what + ": bad row in " + path + ": " + line);
        }
    }
    if (values.empty()) fail(what + ": no rows in " + path);
    try {
        return Signal::series(std::move(times), std::move(values));
    } catch (const std::exception& e) {
        fail(what + ": " + path + ": " + e.what());
    }
}

// A signal: a number, a list of hourly values that repeats, an object
// { "values": [...], "step_seconds": 3600, "start_hour": 0 }, or a CSV file
// ("path" or { "file": "path" }) of time,value rows in simulation seconds.
// `start_hour` is the hour the repeating list is at when the run starts.
Signal read_signal(const json& j, const std::string& what, const std::string& base_dir,
                   double start_hour) {
    try {
        if (j.is_number()) return Signal::constant(j.get<double>());
        if (j.is_string()) return signal_from_csv(find_beside(j.get<std::string>(), base_dir), what);
        if (j.is_array())
            return Signal::periodic(j.get<std::vector<double>>(), 3600.0, -start_hour * 3600.0);
        if (j.is_object()) {
            if (j.contains("file"))
                return signal_from_csv(find_beside(j["file"].get<std::string>(), base_dir), what);
            const double step = j.value("step_seconds", 3600.0);
            const double hour = j.value("start_hour", start_hour);
            return Signal::periodic(j.at("values").get<std::vector<double>>(), step, -hour * 3600.0);
        }
    } catch (const json::exception& e) {
        fail(what + ": " + e.what());
    } catch (const std::invalid_argument& e) {
        fail(what + ": " + e.what());
    }
    fail(what + ": expected a number, a list of values, an object or a CSV path");
}

std::shared_ptr<const FacilityConfig> read_facility(const json& j, const PowerConfig& power,
                                                    const std::string& base_dir) {
    if (!j.is_object()) fail("'facility' must be an object");
    FacilityConfig f;
    const double start_hour = j.value("start_hour", power.start_hour);

    if (j.contains("conversion")) {
        const json& c = j["conversion"];
        const json eff = c.is_object() ? c.value("efficiency", json(1.0)) : c;
        if (eff.is_number()) {
            f.efficiency = {{0.0, eff.get<double>()}};
        } else if (eff.is_array()) {
            for (const auto& point : eff) {
                if (!point.is_array() || point.size() != 2)
                    fail("facility: 'efficiency' must be a number or a list of [load, efficiency] pairs");
                f.efficiency.emplace_back(point[0].get<double>(), point[1].get<double>());
            }
            std::sort(f.efficiency.begin(), f.efficiency.end());
        } else {
            fail("facility: 'efficiency' must be a number or a list of [load, efficiency] pairs");
        }
        for (const auto& point : f.efficiency)
            if (!(point.second > 0.0 && point.second <= 1.0))
                fail("facility: an efficiency must be above 0 and at most 1");
    }

    if (j.contains("cooling")) {
        const json& c = j["cooling"];
        if (!c.is_object()) fail("facility: 'cooling' must be an object");
        f.cooling_modelled     = true;
        f.cop                  = c.value("cop", f.cop);
        f.cop_per_degree       = c.value("cop_per_degree", 0.0);
        f.reference_c          = c.value("reference_c", 20.0);
        f.min_cop              = c.value("min_cop", 1.0);
        f.fan_pump_fraction    = c.value("fan_pump_fraction", 0.0);
        f.cooling_fixed_watts  = c.value("fixed_watts", 0.0);
        if (c.contains("free_cooling_below_c")) f.free_cooling_below_c = c["free_cooling_below_c"].get<double>();
        if (!(f.cop > 0) || !(f.min_cop > 0)) fail("facility: 'cop' and 'min_cop' must be positive");
        if (f.fan_pump_fraction < 0 || f.cooling_fixed_watts < 0)
            fail("facility: cooling overheads must not be negative");
    }

    f.other_watts = j.value("other_watts", 0.0);
    if (f.other_watts < 0) fail("facility: 'other_watts' must not be negative");
    f.sample_seconds = j.value("sample_seconds", 900.0);
    if (!(f.sample_seconds > 0)) fail("facility: 'sample_seconds' must be positive");

    if (j.contains("temperature_c"))
        f.temperature_c = read_signal(j["temperature_c"], "facility: temperature_c", base_dir, start_hour);
    f.price_per_kwh = j.contains("price_per_kwh")
        ? read_signal(j["price_per_kwh"], "facility: price_per_kwh", base_dir, start_hour)
        : Signal::constant(power.price_per_kwh);
    if (j.contains("carbon_g_per_kwh"))
        f.carbon_g_per_kwh = read_signal(j["carbon_g_per_kwh"], "facility: carbon_g_per_kwh", base_dir, start_hour);
    if (f.price_per_kwh.min() < 0 || f.carbon_g_per_kwh.min() < 0)
        fail("facility: price and carbon intensity must not be negative");
    return std::make_shared<const FacilityConfig>(std::move(f));
}

// A cap over time. Either a signal of watts (0 = no cap then), or a rule tied
// to one of the facility's signals:
//   { "follow": "carbon_g_per_kwh", "above": 300, "cap_watts": 700000, "otherwise": 0 }
std::shared_ptr<const Signal> read_cap_schedule(const json& j, const PowerConfig& power,
                                                const SystemModel& sys, const std::string& base_dir) {
    Signal cap;
    if (j.is_object() && j.contains("follow")) {
        const std::string name = j["follow"].get<std::string>();
        if (!power.facility) fail("power: a cap that follows '" + name + "' needs a 'facility' block");
        const Signal* source = name == "price_per_kwh"    ? &power.facility->price_per_kwh
                             : name == "carbon_g_per_kwh" ? &power.facility->carbon_g_per_kwh
                             : name == "temperature_c"    ? &power.facility->temperature_c
                             : nullptr;
        if (!source) fail("power: a cap can follow price_per_kwh, carbon_g_per_kwh or temperature_c, not '" + name + "'");
        if (!j.contains("above") || !j.contains("cap_watts"))
            fail("power: a cap that follows a signal needs 'above' and 'cap_watts'");
        const double above = j["above"].get<double>();
        const double low   = j["cap_watts"].get<double>();
        const double high  = j.value("otherwise", 0.0);
        cap = source->mapped([=](double v) { return v > above ? low : high; });
    } else {
        cap = read_signal(j, "power: cap_schedule", base_dir, power.start_hour);
    }
    // 0 = no cap for that stretch: the machine cannot draw more than its maximum.
    cap = cap.mapped([&](double v) { return v > 0 ? v : sys.max_watts_total; });
    return std::make_shared<const Signal>(std::move(cap));
}

void set_cap_schedule(PowerConfig& p, const json& j, const SystemModel& sys, const std::string& base_dir) {
    if (j.is_null() || (j.is_boolean() && !j.get<bool>())) {
        if (p.cap_schedule) p.cap_watts = 0.0;
        p.cap_schedule = nullptr;
        return;
    }
    if (!sys.has_power) fail("power: a cap schedule needs 'max_watts' on every node");
    p.cap_schedule = read_cap_schedule(j, p, sys, base_dir);
    if (p.cap_schedule->is_constant()) {      // nothing varies: an ordinary cap
        const double cap = p.cap_schedule->at(0);
        p.cap_schedule = nullptr;
        p.cap_watts = cap >= sys.max_watts_total ? 0.0 : cap;
        return;
    }
    p.cap_watts = p.cap_schedule->max();
}

// A standard normal value that is the same on every platform (the library's
// normal_distribution is not).
double standard_normal(std::mt19937_64& rng) {
    const double scale = 1.0 / 18446744073709551616.0;   // 2^-64
    const double u = (static_cast<double>(rng()) + 0.5) * scale;
    const double v = (static_cast<double>(rng()) + 0.5) * scale;
    return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * 3.14159265358979323846 * v);
}

double number(const json& j, const char* key, double fallback, double low, double high, const std::string& what) {
    const double v = j.value(key, fallback);
    if (!(v >= low && v <= high))
        fail(what + ": '" + key + "' must be between " + std::to_string(low) + " and " + std::to_string(high));
    return v;
}

// "performance": { "network": {...}, "node_speed": {...}, "system_speed": signal,
//                  "thermal": {...} }, each part optional (docs/PERFORMANCE_MODEL.md).
void read_performance(SystemModel& sys, const json& j, const std::string& base_dir) {
    const json& p = j["performance"];
    if (!p.is_object()) fail("'performance' must be an object");
    for (const auto& [key, value] : p.items())
        if (key != "network" && key != "node_speed" && key != "system_speed" && key != "thermal" &&
            key != "file_system" && key != "note")
            fail("performance: unknown key '" + key + "' (network, file_system, node_speed, system_speed, thermal)");
    PerformanceConfig c;
    const std::size_t n = sys.nodes.size();

    if (p.contains("network")) {
        const json& net = p["network"];
        c.network  = true;
        c.topology = net.value("topology", std::string("groups"));
        const double node_gbs = number(net, "node_gbs", 25.0, 1e-9, 1e9, "performance: network");
        const double taper    = number(net, "taper", 1.0, 1e-9, 1e3, "performance: network");
        const int    size     = net.value("nodes_per_group", 0);
        if (size < 0) fail("performance: network: 'nodes_per_group' must not be negative");
        c.network_burst_cv = number(net, "burst_cv", 0.0, 0.0, 10.0, "performance: network");
        c.detours = net.value("detours", false);
        c.adaptive = number(net, "adaptive", 0.0, 0.0, 1.0, "performance: network");
        c.cross_group_penalty = number(net, "cross_group_penalty", 0.0, 0.0, 100.0, "performance: network");
        // Groups are cut from the nodes in order and never span two node_groups,
        // each of which may set its own nodes_per_network_group, node_gbs and taper.
        auto cut = [&](std::size_t first, std::size_t count, int per_group, double gbs, double t) {
            const std::size_t step = per_group > 0 ? static_cast<std::size_t>(per_group) : count;
            for (std::size_t at = 0; at < count; at += step) {
                const std::size_t here = std::min(step, count - at);
                const int g = static_cast<int>(c.group_uplink_gbs.size());
                c.group_uplink_gbs.push_back(t * gbs * static_cast<double>(here));
                c.group_of_node.insert(c.group_of_node.end(), here, g);
            }
            (void)first;
        };
        std::size_t done = 0;
        if (j.contains("node_groups"))
            for (const auto& g : j["node_groups"]) {
                const std::size_t count = static_cast<std::size_t>(g.value("count", 0));
                cut(done, count, g.value("nodes_per_network_group", size),
                    g.value("node_gbs", node_gbs), g.value("taper", taper));
                done += count;
            }
        if (done < n) cut(done, n - done, size, node_gbs, taper);
        // "grid": [4, 2, 2] joins the groups to their neighbours only; "faces" says how a
        // group's bandwidth divides over the dimensions (default: evenly).
        if (net.contains("grid")) {
            if (c.detours) fail("performance: network: 'grid' and 'detours' exclude each other");
            std::size_t places = 1;
            for (const json& k : net["grid"]) {
                if (!k.is_number_integer() || k.get<int>() < 1 || k.get<int>() > 4096) fail("performance: network: 'grid' is a list of whole numbers");
                c.grid.push_back(k.get<int>());
                places *= static_cast<std::size_t>(c.grid.back());
                if (places > 100000) fail("performance: network: 'grid' is too large");
            }
            if (c.grid.empty() || places < c.group_uplink_gbs.size())
                fail("performance: network: 'grid' has fewer places than there are groups");
            std::vector<double> faces(c.grid.size(), 1.0);
            if (net.contains("faces")) faces = net["faces"].get<std::vector<double>>();
            double all = 0.0;
            for (double f : faces) all += f > 0 ? f : -1e300;
            if (faces.size() != c.grid.size() || !(all > 0)) fail("performance: network: 'faces' needs a positive number for each dimension of the grid");
            const double whole = *std::max_element(c.group_uplink_gbs.begin(), c.group_uplink_gbs.end());
            for (double f : faces) c.link_gbs.push_back(whole * f / (2.0 * all));
        }
    }

    if (p.contains("file_system")) {
        const json& f = p["file_system"];
        if (!f.contains("gbs")) fail("performance: file_system: 'gbs' (its bandwidth in GB/s) is required");
        c.file_system_gbs = number(f, "gbs", 0.0, 1e-9, 1e9, "performance: file_system");
        c.file_system_burst_cv = number(f, "burst_cv", 0.0, 0.0, 10.0, "performance: file_system");
    }

    if (p.contains("node_speed")) {
        const json& v = p["node_speed"];
        const double spread = number(v, "spread", 0.0, 0.0, 0.3, "performance: node_speed");
        const double slow_fraction = number(v, "slow_fraction", 0.0, 0.0, 1.0, "performance: node_speed");
        const double slow_factor   = number(v, "slow_factor", 1.0, 0.05, 1.0, "performance: node_speed");
        const double mean          = number(v, "mean", 1.0, 0.05, 20.0, "performance: node_speed");
        std::mt19937_64 rng(v.value("seed", 1ULL));
        for (auto& node : sys.nodes) {
            // A bell curve around 1, cut at three times the spread.
            const double z = std::clamp(standard_normal(rng), -3.0, 3.0);
            const bool slow = (static_cast<double>(rng()) / 18446744073709551616.0) < slow_fraction;
            node.speed = mean * (1.0 + spread * z) * (slow ? slow_factor : 1.0);
        }
    }
    if (j.contains("nodes")) {   // speeds written node by node win
        const std::size_t first = n - j["nodes"].size();
        for (std::size_t i = 0; i < j["nodes"].size(); ++i)
            if (j["nodes"][i].contains("speed"))
                sys.nodes[first + i].speed = number(j["nodes"][i], "speed", 1.0, 0.05, 20.0, "node speed");
    }

    if (p.contains("system_speed"))
        c.system_speed = read_signal(p["system_speed"], "performance: system_speed", base_dir, sys.power.start_hour);
    if (c.system_speed.min() <= 0) fail("performance: 'system_speed' must stay above 0");

    if (p.contains("thermal")) {
        if (!sys.has_power) fail("performance: 'thermal' needs 'max_watts' on every node");
        const json& t = p["thermal"];
        c.thermal = true;
        if (t.contains("supply_c"))
            c.supply_c = read_signal(t["supply_c"], "performance: supply_c", base_dir, sys.power.start_hour);
        c.rack_c_per_kw  = number(t, "rack_c_per_kw", 0.0, 0.0, 1e3, "performance: thermal");
        c.c_per_watt     = number(t, "c_per_watt", 0.0, 0.0, 1e3, "performance: thermal");
        c.throttle_c     = number(t, "throttle_c", 1e9, -100.0, 1e9, "performance: thermal");
        c.slowdown_per_c = number(t, "slowdown_per_c", 0.0, 0.0, 1.0, "performance: thermal");
        c.min_speed      = number(t, "min_speed", 0.5, 0.05, 1.0, "performance: thermal");
        // Across the machine room: the last rack sits this much warmer than the first.
        const double gradient = number(t, "inlet_gradient_c", 0.0, 0.0, 100.0, "performance: thermal");
        if (gradient > 0 && sys.racks.size() > 1)
            for (const auto& node : sys.nodes)
                c.inlet_offset_c.push_back(gradient * node.rack / static_cast<double>(sys.racks.size() - 1));
    }
    c.group_nodes.resize(c.group_uplink_gbs.size());
    for (std::size_t i = 0; i < c.group_of_node.size(); ++i)
        c.group_nodes[static_cast<std::size_t>(c.group_of_node[i])].push_back(static_cast<int>(i));
    c.nodes_by_speed.resize(n);
    std::iota(c.nodes_by_speed.begin(), c.nodes_by_speed.end(), 0);
    std::stable_sort(c.nodes_by_speed.begin(), c.nodes_by_speed.end(), [&](int a, int b) {
        return sys.nodes[static_cast<std::size_t>(a)].speed > sys.nodes[static_cast<std::size_t>(b)].speed;
    });
    sys.performance = std::make_shared<const PerformanceConfig>(std::move(c));
}

}  // namespace

SystemModel system_from_json(const json& j, const std::string& base_dir) {
    if (!j.is_object()) fail("expected a JSON object");

    SystemModel sys;
    sys.name      = j.value("name", std::string("cluster"));
    sys.allocator = lower(j.value("allocator", std::string("first_fit")));

    const std::string mode = lower(j.value("allocation", std::string("exclusive")));
    if (mode == "exclusive")   sys.allocation = AllocationMode::Exclusive;
    else if (mode == "shared") sys.allocation = AllocationMode::Shared;
    else fail("unknown allocation '" + mode + "' (expected 'exclusive' or 'shared')");

    NameIndex racks(sys.racks);
    NameIndex partitions(sys.partitions);

    const json power = j.value("power", json::object());
    if (!power.is_object()) fail("'power' must be an object");
    const NodeWatts watts = read_watts(power, NodeWatts{}, "power");
    sys.power.pue                   = power.value("pue", 1.0);
    sys.power.cap_watts             = power.value("cap_watts", 0.0);
    sys.power.idle_shutdown_seconds = power.value("idle_shutdown_seconds", -1.0);
    sys.power.boot_seconds          = power.value("boot_seconds", 0.0);
    sys.power.price_per_kwh         = power.value("price_per_kwh", 0.0);
    sys.power.start_hour            = power.value("start_hour", 0.0);

    if (j.contains("node_groups")) {
        std::size_t index = 0;
        for (const auto& g : j["node_groups"])
            add_group(sys, racks, partitions, g, index++, watts);
    }

    if (j.contains("nodes")) {
        for (const auto& n : j["nodes"]) {
            const std::string name = n.value("name", "node" + std::to_string(sys.nodes.size()));
            const Resources total  = read_resources(n, "node '" + name + "'");
            const int rack         = racks.get(n.value("rack", std::string("rack0")));
            const int partition    = partitions.get(n.value("partition", std::string("default")));
            sys.nodes.push_back(make_node(name, total, rack, partition,
                                          read_watts(n, watts, "node '" + name + "'")));
        }
    }

    // Uniform shorthand: no groups, no node list.
    if (sys.nodes.empty() && j.contains("node_count")) {
        json g = {
            {"name", "n"},
            {"count", j["node_count"]},
            {"procs", j.value("procs_per_node", 1)},
            {"memory_mb", j.value("memory_mb_per_node", 0L)},
            {"gpus", j.value("gpus_per_node", 0)},
            {"nodes_per_rack", j.value("nodes_per_rack", 0)},
        };
        add_group(sys, racks, partitions, g, 0, watts);
    }

    if (sys.nodes.empty())
        fail("no nodes described (give 'node_groups', 'nodes', or 'node_count')");

    if (j.contains("queues")) {
        bool has_default = false;
        for (const auto& q : j["queues"]) {
            SystemModel::Queue queue;
            queue.name = q.value("name", "q" + std::to_string(sys.queues.size()));
            const std::string where = "queue '" + queue.name + "'";
            if (q.contains("trace_queue")) {
                const json& t = q["trace_queue"];
                if (t.is_array()) queue.trace_queues = t.get<std::vector<int>>();
                else              queue.trace_queues.push_back(t.get<int>());
            }
            if (q.contains("partition")) {
                const std::string part = q["partition"].get<std::string>();
                const auto it = std::find(sys.partitions.begin(), sys.partitions.end(), part);
                if (it == sys.partitions.end()) fail(where + ": no nodes are in partition '" + part + "'");
                queue.partition = static_cast<int>(it - sys.partitions.begin());
            }
            queue.priority     = q.value("priority", 0);
            queue.min_procs    = q.value("min_procs", 0);
            queue.max_procs    = q.value("max_procs", 0);
            queue.route_by_size = q.value("route_by_size", false);
            queue.max_walltime = q.value("max_walltime", 0.0);
            queue.max_running  = q.value("max_running", 0);
            queue.preemptible  = q.value("preemptible", false);
            queue.preempts     = q.value("preempts", false);
            if (queue.min_procs < 0 || queue.max_procs < 0 || queue.max_walltime < 0 || queue.max_running < 0)
                fail(where + ": limits must not be negative");
            if (q.value("default", false)) {
                if (has_default) fail("more than one default queue");
                has_default = true;
                sys.default_queue = static_cast<int>(sys.queues.size());
            }
            for (const auto& other : sys.queues) {
                if (other.name == queue.name) fail("queue '" + queue.name + "' is listed twice");
                for (int t : queue.trace_queues)
                    if (std::find(other.trace_queues.begin(), other.trace_queues.end(), t) !=
                        other.trace_queues.end())
                        fail("trace queue " + std::to_string(t) + " is routed to two queues");
            }
            sys.queues.push_back(std::move(queue));
        }
        // Either every queue is tied to a partition or none is: then the
        // queues' node pools never overlap and each can be planned on its own.
        std::size_t tied = 0;
        for (const auto& q : sys.queues) tied += q.partition >= 0 ? 1 : 0;
        if (tied != 0 && tied != sys.queues.size())
            fail("queues: give every queue a 'partition' or none");
    }

    sys.finalize();
    if (j.contains("performance") && !j["performance"].is_null())
        read_performance(sys, j, base_dir);
    bool some_power = false;
    for (const auto& n : sys.nodes) some_power = some_power || n.max_watts > 0;
    if (some_power && !sys.has_power)
        fail("power: some nodes have 'max_watts' and some do not");
    if (power.contains("facility"))
        sys.power.facility = read_facility(power["facility"], sys.power, base_dir);
    if (power.contains("cap_schedule"))
        set_cap_schedule(sys.power, power["cap_schedule"], sys, base_dir);
    check_power_config(sys.power, sys);
    return sys;
}

PowerConfig apply_power_overrides(PowerConfig p, const SystemModel& sys, const json& j,
                                  const std::string& base_dir) {
    if (!j.is_object()) return p;
    if (j.contains("facility"))
        p.facility = j["facility"].is_null() ? nullptr : read_facility(j["facility"], p, base_dir);
    if (j.contains("power_cap_watts")) {      // a plain cap replaces a schedule
        p.cap_watts    = j["power_cap_watts"].get<double>();
        p.cap_schedule = nullptr;
    }
    if (j.contains("power_cap_schedule"))
        set_cap_schedule(p, j["power_cap_schedule"], sys, base_dir);
    p.idle_shutdown_seconds = j.value("idle_shutdown_seconds", p.idle_shutdown_seconds);
    p.boot_seconds          = j.value("boot_seconds", p.boot_seconds);
    check_power_config(p, sys);
    return p;
}

SystemModel system_from_file(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) fail("cannot open " + path);
    json j;
    try {
        j = json::parse(f);
    } catch (const json::exception& e) {
        fail(path + ": " + e.what());
    }
    SystemModel sys = system_from_json(j, std::filesystem::path(path).parent_path().string());
    if (!j.contains("name"))
        sys.name = std::filesystem::path(path).stem().string();
    return sys;
}

std::shared_ptr<const SystemModel> load_configured_system(const json& cfg,
                                                          const std::string& config_path) {
    // "system_overrides" changes parts of the described system for this run
    // (a JSON merge patch: objects merge, null removes a key).
    const json overrides = cfg.value("system_overrides", json::object());
    if (!overrides.is_object())
        throw std::runtime_error("'system_overrides' must be an object");
    if (cfg.contains("system") && cfg["system"].is_object()) {
        json system = cfg["system"];
        system.merge_patch(overrides);
        return std::make_shared<const SystemModel>(system_from_json(
            system, std::filesystem::path(config_path).parent_path().string()));
    }

    if (cfg.contains("system_path")) {
        std::string path = cfg["system_path"].get<std::string>();
        if (!std::filesystem::exists(path) && !config_path.empty()) {
            auto beside = std::filesystem::path(config_path).parent_path() / path;
            if (std::filesystem::exists(beside)) path = beside.string();
        }
        if (overrides.empty())
            return std::make_shared<const SystemModel>(system_from_file(path));
        std::ifstream f(path);
        if (!f.is_open()) throw std::runtime_error("cannot open system file: " + path);
        json system = json::parse(f);
        system.merge_patch(overrides);
        return std::make_shared<const SystemModel>(
            system_from_json(system, std::filesystem::path(path).parent_path().string()));
    }
    if (!overrides.empty())
        throw std::runtime_error("'system_overrides' needs a 'system' or 'system_path'");
    return nullptr;
}
