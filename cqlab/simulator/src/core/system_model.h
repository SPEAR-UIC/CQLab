#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// SystemModel — the static description of a machine: its nodes, how they group
// into racks and partitions, and how jobs are mapped onto them.
//
// Without a SystemModel the simulator keeps the legacy CQSim view of the
// machine — one pool of `total_procs` — and a job is only a proc count. With
// one attached (Simulator::set_placement) every running job holds an explicit
// Allocation: the list of nodes it occupies and how much of each.
//
// Units: a node's `procs` is in the same unit as the trace's requested procs.
// The ALCF traces shipped with CQTwin (Mira, Polaris, Aurora) count NODES, so
// those systems use procs = 1 per node.
// ─────────────────────────────────────────────────────────────────────────────

#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include "job.h"
#include <vector>

#include "node.h"
#include "resources.h"
#include "signal.h"
#include "sim_time.h"

// How a job occupies a node.
//   Exclusive — whole nodes: a job takes every proc/GB/GPU of each node it
//               lands on (the ALCF / leadership-class model).
//   Shared    — jobs are packed at proc granularity; several jobs may share a
//               node (the commodity-cluster model).
enum class AllocationMode { Exclusive, Shared };

inline const char* allocation_mode_name(AllocationMode m) {
    return m == AllocationMode::Shared ? "shared" : "exclusive";
}

// One node's slice of a job's allocation.
struct NodeShare {
    int       node = -1;   // index into SystemModel::nodes / Simulator::nodes()
    Resources res;         // what the job holds on that node
};

// A job's placement: node shares in ascending node order.
using Allocation = std::vector<NodeShare>;

// Where jobs ran on the real machine: job id -> node indices, ascending.
using RecordedPlacement = std::unordered_map<int, std::vector<int>>;

inline int allocation_procs(const Allocation& a) {
    int procs = 0;
    for (const auto& s : a) procs += s.res.procs;
    return procs;
}

// What stands between the nodes and the meter: power conversion, cooling, and
// what the grid charges and emits per kWh. All of it is reporting: it turns the
// machine's IT power into facility power, cost and carbon, and changes no
// scheduling decision (a cap that follows one of its signals does: PowerConfig).
//
//   facility = IT + conversion loss + cooling + other
//   conversion loss = IT / efficiency(IT / machine max) - IT
//   cooling = heat * fan_pump_fraction + heat / COP(outdoor temperature) + fixed,
//             heat = IT + conversion loss; no chiller term below free_cooling_below_c
//   COP(T)  = max(min_cop, cop + cop_per_degree * (T - reference_c))
//
// Without a "cooling" block the overhead is the static one, (pue - 1) * IT.
struct FacilityConfig {
    std::vector<std::pair<double, double>> efficiency;   // (load fraction, efficiency), by load; empty = no loss

    bool   cooling_modelled     = false;
    double cop                  = 4.0;
    double cop_per_degree       = 0.0;    // usually negative: warmer air, harder work
    double reference_c          = 20.0;
    double min_cop              = 1.0;
    double free_cooling_below_c = -std::numeric_limits<double>::infinity();
    double fan_pump_fraction    = 0.0;    // of the heat, always drawn
    double cooling_fixed_watts  = 0.0;

    double other_watts = 0.0;             // lighting, offices: constant

    Signal temperature_c    = Signal::constant(20.0);
    Signal price_per_kwh;                 // currency per facility kWh
    Signal carbon_g_per_kwh;              // grams CO2 per facility kWh

    SimTime sample_seconds = 900;         // bin width of facility.csv

    void from_clock(SimTime clock) {
        for (Signal* s : {&temperature_c, &price_per_kwh, &carbon_g_per_kwh}) *s = s->from_clock(clock);
    }
};

// System-wide power settings. A node's own draw is in SystemModel::Node.
// Everything here is IT power (the nodes); `pue` or the facility model scales
// it to facility power in the reports only.
struct PowerConfig {
    double  pue                   = 1.0;   // facility power / IT power
    double  cap_watts             = 0.0;   // limit on IT power; 0 = none (the highest, with a schedule)
    // A cap that changes over time. A job only starts if it fits under the cap
    // for its whole run; running jobs are never stopped.
    std::shared_ptr<const Signal> cap_schedule;
    std::shared_ptr<const FacilityConfig> facility;   // nullptr = static pue and price
    SimTime idle_shutdown_seconds = -1;    // idle nodes power off after this long; < 0 = never
    SimTime boot_seconds          = 0;     // a job on a powered-off node waits this long
    double  price_per_kwh         = 0.0;   // for the cost column; 0 = not reported
    double  start_hour            = 0.0;   // hour of the day when the run starts (hourly signals)

    bool has_cap()   const { return cap_watts > 0.0; }
    double cap_at(SimTime t) const { return cap_schedule ? cap_schedule->at(t) : cap_watts; }
    double lowest_cap() const { return cap_schedule ? cap_schedule->min() : cap_watts; }
    bool shuts_down() const { return idle_shutdown_seconds >= 0; }
    // For a run whose time 0 is `clock` seconds after Monday, midnight (Signal::from_clock).
    PowerConfig from_clock(SimTime clock) const {
        PowerConfig p = *this;
        if (cap_schedule) p.cap_schedule = std::make_shared<const Signal>(cap_schedule->from_clock(clock));
        if (facility) {
            auto f = std::make_shared<FacilityConfig>(*facility);
            f->from_clock(clock);
            p.facility = std::move(f);
        }
        return p;
    }
    // Extra time a job may hold its nodes before it runs.
    SimTime boot_margin() const { return shuts_down() ? boot_seconds : 0; }
};

// What makes a job run slower or faster than its nominal run time: the network
// between node groups, the weather of the system, and node temperature. Node
// speeds are in SystemModel::Node. The model itself is in perf/performance.h.
struct PerformanceConfig {
    // Network: node groups (dragonfly groups, fat-tree pods) joined by uplinks.
    bool                network = false;
    std::string         topology;             // a label: "dragonfly", "fat_tree", ...
    std::vector<int>    group_of_node;        // per node
    std::vector<double> group_uplink_gbs;     // per group: GB/s it can send to the others
    double              cross_group_penalty = 0.0;   // extra time for traffic leaving a group, unloaded
    // Dragonfly: a group's way out is made of direct links, the same to every
    // other group. What two groups send each other beyond theirs goes through a
    // third one (adaptive routing) and takes up room on that one's way out too.
    bool                detours = false;
    double              adaptive = 0.0;       // share of it that goes where links are least busy; the rest goes evenly through all others
    double pair_gbs(int a, int b) const {            // the direct links between two groups, each way
        const std::size_t n = group_uplink_gbs.size();
        if (n < 2) return 0.0;
        const double x = group_uplink_gbs[static_cast<std::size_t>(a)], y = group_uplink_gbs[static_cast<std::size_t>(b)];
        return (x < y ? x : y) / static_cast<double>(n - 1);
    }
    // Torus and hypercube: no common way out, but direct links from each group to its
    // neighbours in a grid of any number of dimensions, the first counting fastest. Link
    // number 2 * dimensions * group + 2 * d + s leads one step up (s = 0) or down (1) in
    // dimension d, around the edge at the end. Traffic goes the shortest way, one
    // dimension after the other, and half each way where both are as long.
    std::vector<int>    grid;
    std::vector<double> link_gbs;             // each link's bandwidth, by dimension
    std::size_t links() const {               // what can be full: the groups' ways out, or all these links
        std::size_t n = group_uplink_gbs.size();
        if (grid.empty()) return n;
        n = 2 * grid.size();
        for (int k : grid) n *= static_cast<std::size_t>(k);
        return n;
    }
    double room(std::size_t link) const {
        return grid.empty() ? group_uplink_gbs[link] : link_gbs[link / 2 % grid.size()];
    }
    int hops(int from, int to) const {        // links on the shortest way in the grid
        int sum = 0;
        for (const int n : grid) {
            const int up = (to % n - from % n + n) % n;
            sum += up < n - up ? up : n - up;
            from /= n;
            to /= n;
        }
        return sum;
    }
    // Calls use(link, share) for every link on the way from one group to another.
    template <class Use> void way(int from, int to, double share, const Use& use, std::size_t d = 0) const {
        int step = 1;
        for (std::size_t k = 0; k < d; ++k) step *= grid[k];
        for (; d < grid.size() && from != to; step *= grid[d], ++d) {
            const int n = grid[d], a = from / step % n, b = to / step % n, up = (b - a + n) % n;
            if (up == 0) continue;
            const auto go = [&](int s, double part) {
                int at = a, here = from;
                for (int left = s == 0 ? up : n - up; left > 0; --left) {
                    use(2 * grid.size() * static_cast<std::size_t>(here) + 2 * d + static_cast<std::size_t>(s), part);
                    const int next = (at + (s == 0 ? 1 : n - 1)) % n;
                    here += (next - at) * step;
                    at = next;
                }
                return here;
            };
            if (2 * up == n) {
                go(1, share / 2);
                from = go(0, share / 2);
            } else {
                from = go(2 * up < n ? 0 : 1, share);
            }
        }
    }
    std::vector<std::vector<int>> group_nodes;       // node ids per group, ascending
    std::vector<int>    nodes_by_speed;       // all nodes, fastest first (ties: lowest number)

    // Traffic comes in bursts: the load at any instant varies around its mean by
    // this coefficient of variation (0 = steady).
    double              network_burst_cv = 0.0;

    // The file system: one pipe shared by the whole machine. 0 = not modelled.
    double              file_system_gbs = 0.0;
    double              file_system_burst_cv = 0.0;

    Signal system_speed = Signal::constant(1.0);     // multiplies every job's speed

    // Temperature of a node, steady state.
    bool                thermal = false;
    Signal              supply_c = Signal::constant(25.0);   // coolant or inlet air
    std::vector<double> inlet_offset_c;       // per node; empty = none
    double              rack_c_per_kw  = 0.0; // the rack's own draw warms its nodes
    double              c_per_watt     = 0.0; // and so does the node's
    double              throttle_c     = 1e9; // above this a node slows down ...
    double              slowdown_per_c = 0.0; // ... by this share of its speed per degree
    double              min_speed      = 0.5; // but never below this
};

struct SystemModel {
    struct Node {
        std::string name;
        Resources   total;
        int         rack      = 0;   // index into racks
        int         partition = 0;   // index into partitions
        double      speed     = 1.0; // relative to nominal (used only with a performance model)

        // Power draw (watts). A powered-on node draws idle_watts with nothing on
        // it and max_watts with every proc allocated, linear in between; a
        // powered-off node draws off_watts. All zero = power not modelled.
        double idle_watts = 0.0;
        double max_watts  = 0.0;
        double off_watts  = 0.0;

        double watts_per_proc() const {
            return total.procs > 0 ? (max_watts - idle_watts) / total.procs : 0.0;
        }
        // Draw of a powered-on node with `used` procs allocated.
        double watts_at(int used) const {
            if (used <= 0)            return idle_watts;
            if (used >= total.procs)  return max_watts;
            return idle_watts + watts_per_proc() * used;
        }
    };

    // A queue: which nodes its jobs may use, what they may ask for, and how
    // they rank against other queues. A job goes to the queue that lists its
    // trace queue number (SWF field 15); failing that to the first `route_by_size`
    // queue whose per-job limits it meets; failing that to the default queue.
    struct Queue {
        std::string      name;
        std::vector<int> trace_queues;        // trace queue numbers routed here
        int              partition    = -1;   // index into partitions; -1 = any node
        int              priority     = 0;    // higher is served first
        int              min_procs    = 0;    // per job; 0 = no limit
        int              max_procs    = 0;    // per job; 0 = no limit
        SimTime          max_walltime = 0;    // per job; 0 = no limit
        int              max_running  = 0;    // jobs running at once; 0 = no limit
        bool             route_by_size = false;  // takes unlisted jobs that meet its limits

        bool admits(const Job& job) const {
            return job.requested.procs >= min_procs &&
                   (max_procs <= 0 || job.requested.procs <= max_procs) &&
                   (max_walltime <= 0 || job.walltime <= max_walltime);
        }
        bool             preemptible  = false;   // its running jobs may be requeued ...
        bool             preempts     = false;   // ... by jobs of a higher-priority queue that preempts
    };

    std::string    name       = "cluster";
    AllocationMode allocation = AllocationMode::Exclusive;
    std::string    allocator  = "first_fit";

    std::vector<Node>        nodes;
    std::vector<std::string> racks;        // rack names
    std::vector<std::string> partitions;   // partition names (a label; see docs)
    PowerConfig              power;        // used only when has_power
    std::vector<Queue>       queues;       // empty = one queue, any node, no limits
    int                      default_queue = 0;   // for trace queue numbers no queue lists
    std::shared_ptr<const PerformanceConfig> performance;   // null = every job runs its nominal time

    // ── Derived (filled by finalize()) ───────────────────────────────────────
    std::vector<std::vector<int>> rack_nodes;   // node ids per rack, ascending
    int  procs_total     = 0;                   // sum of node procs
    int  max_rack_procs  = 0;                   // capacity of the largest rack
    int  uniform_node_procs = 0;                // procs per node if all nodes agree, else 0
    bool tracks_memory   = false;               // every node declares memory_mb
    bool tracks_gpus     = false;               // some node declares gpus
    long least_node_memory_mb = 0;              // smallest node memory (0 unless tracks_memory)
    int  least_node_gpus = 0;                   // fewest GPUs on a node
    bool has_power       = false;               // every node declares max_watts
    bool power_uniform   = false;               // all nodes share procs and watts
    double idle_watts_total = 0.0;              // every node on and idle
    double max_watts_total  = 0.0;              // every node fully busy
    double off_watts_total  = 0.0;              // every node powered off
    std::vector<int> partition_procs;           // procs per partition
    std::vector<double> partition_idle_watts, partition_max_watts;
    std::unordered_map<int, int> queue_of_trace_queue;
    bool queues_use_partitions = false;         // queues are tied to partitions
    bool queues_have_priority  = false;         // some queue has a non-zero priority
    bool queues_route_by_size  = false;         // some queue takes jobs by size

    // The queue a job belongs to; -1 without queues.
    int queue_for(const Job& job) const {
        if (queues.empty()) return -1;
        auto it = queue_of_trace_queue.find(job.queue_id);
        if (it != queue_of_trace_queue.end()) return it->second;
        if (queues_route_by_size)
            for (std::size_t q = 0; q < queues.size(); ++q)
                if (queues[q].route_by_size && queues[q].admits(job)) return static_cast<int>(q);
        return default_queue;
    }

    int node_count() const { return static_cast<int>(nodes.size()); }
    int rack_count() const { return static_cast<int>(racks.size()); }

    int total_procs() const { return procs_total; }

    // Recompute the derived fields. Call after editing nodes/racks by hand.
    void finalize() {
        if (racks.empty()) racks.push_back("rack0");
        if (partitions.empty()) partitions.push_back("default");
        rack_nodes.assign(racks.size(), {});
        tracks_memory = !nodes.empty();
        tracks_gpus   = false;
        for (int i = 0; i < node_count(); ++i) {
            rack_nodes[static_cast<std::size_t>(nodes[i].rack)].push_back(i);
            if (nodes[i].total.memory_mb <= 0) tracks_memory = false;
            if (nodes[i].total.gpus > 0)       tracks_gpus = true;
        }
        least_node_memory_mb = 0;
        least_node_gpus = nodes.empty() ? 0 : nodes.front().total.gpus;
        for (const auto& n : nodes)
            if (n.total.gpus < least_node_gpus) least_node_gpus = n.total.gpus;
        if (tracks_memory) {
            least_node_memory_mb = nodes.front().total.memory_mb;
            for (const auto& n : nodes)
                if (n.total.memory_mb < least_node_memory_mb) least_node_memory_mb = n.total.memory_mb;
        }
        procs_total = 0;
        uniform_node_procs = nodes.empty() ? 0 : nodes.front().total.procs;
        for (const auto& n : nodes) {
            procs_total += n.total.procs;
            if (n.total.procs != uniform_node_procs) uniform_node_procs = 0;
        }
        partition_procs.assign(partitions.size(), 0);
        for (const auto& n : nodes)
            partition_procs[static_cast<std::size_t>(n.partition)] += n.total.procs;
        queue_of_trace_queue.clear();
        queues_use_partitions = queues_have_priority = queues_route_by_size = false;
        for (int q = 0; q < static_cast<int>(queues.size()); ++q) {
            for (int t : queues[static_cast<std::size_t>(q)].trace_queues)
                queue_of_trace_queue.emplace(t, q);
            if (queues[static_cast<std::size_t>(q)].partition >= 0) queues_use_partitions = true;
            if (queues[static_cast<std::size_t>(q)].priority != 0)  queues_have_priority = true;
            if (queues[static_cast<std::size_t>(q)].route_by_size)  queues_route_by_size = true;
        }
        partition_idle_watts.assign(partitions.size(), 0.0);
        partition_max_watts.assign(partitions.size(), 0.0);
        for (const auto& n : nodes) {
            partition_idle_watts[static_cast<std::size_t>(n.partition)] += n.idle_watts;
            partition_max_watts[static_cast<std::size_t>(n.partition)]  += n.max_watts;
        }
        has_power = !nodes.empty();
        power_uniform = uniform_node_procs > 0;
        idle_watts_total = max_watts_total = off_watts_total = 0.0;
        for (const auto& n : nodes) {
            if (n.max_watts <= 0.0) has_power = false;
            if (n.idle_watts != nodes.front().idle_watts || n.max_watts != nodes.front().max_watts ||
                n.off_watts != nodes.front().off_watts)
                power_uniform = false;
            idle_watts_total += n.idle_watts;
            max_watts_total  += n.max_watts;
            off_watts_total  += n.off_watts;
        }
        max_rack_procs = 0;
        for (const auto& members : rack_nodes) {
            int procs = 0;
            for (int n : members) procs += nodes[static_cast<std::size_t>(n)].total.procs;
            if (procs > max_rack_procs) max_rack_procs = procs;
        }
    }

    // The dynamic per-node state the Simulator tracks, all nodes Online and idle.
    std::vector<NodeInfo> make_nodes() const {
        std::vector<NodeInfo> out;
        out.reserve(nodes.size());
        for (int i = 0; i < node_count(); ++i)
            out.emplace_back(i, nodes[i].name, nodes[i].total);
        return out;
    }

    // A homogeneous system: `count` identical nodes, `nodes_per_rack` to a rack
    // (0 = one rack). The quickest way to build one in code and in tests.
    static SystemModel uniform(int count, Resources per_node, int nodes_per_rack = 0,
                               const std::string& prefix = "n") {
        SystemModel sys;
        const int per_rack = nodes_per_rack > 0 ? nodes_per_rack : (count > 0 ? count : 1);
        for (int i = 0; i < count; ++i) {
            const int rack = i / per_rack;
            if (rack >= static_cast<int>(sys.racks.size()))
                sys.racks.push_back("rack" + std::to_string(rack));
            sys.nodes.push_back(Node{prefix + std::to_string(i), per_node, rack, 0});
        }
        sys.finalize();
        return sys;
    }
};
