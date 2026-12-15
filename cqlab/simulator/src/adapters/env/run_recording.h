#pragma once

// RunRecording — everything needed to play an episode back on a screen: where
// every job sat and when, the load on every network link, power and heat.
//
// The OnlineEnv keeps one when its config says "record": true and hands it out
// as JSON ({"cmd":"recording"}). It only observes; the run is the same without it.

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "../../core/node_window.h"
#include "../../core/system_model.h"
#include "../../perf/performance.h"
#include "../../power/power_state.h"

class RunRecording {
public:
    // links: keep every link's load at every change. They follow from the runs' own uplinks, and
    // on a large machine they are most of a recording.
    explicit RunRecording(const SystemModel& system, bool links = true) : system_(&system), links_(links) {}

    // intensity: what the job draws above idle, as a share of its nodes' range.
    void on_allocation(int job_id, SimTime t, const Allocation& a, bool started, double intensity);
    void on_power(SimTime t, const PowerState& state);
    void on_conditions(SimTime t, const PerfState& state);
    void on_finished(const JobPerfRecord& record);
    void on_requeue(SimTime t, int job_id, const std::string& reason);

    // `jobs`: those that have been submitted so far.
    nlohmann::json to_json(const std::vector<const SimJob*>& jobs,
                           const std::vector<NodeWindow>& windows) const;

private:
    struct Run {
        int     job = 0;
        SimTime start = 0, end = -1;                   // holds its nodes; end < 0: still does
        std::vector<std::pair<int, int>> nodes;        // [first, last], ascending
        std::vector<std::pair<int, double>> uplinks;   // network group -> GB/s it offers the uplink
        double  intensity = 1.0;
        bool    asked = false;                         // uplinks known
        bool    reported = false;
        JobPerfRecord perf;
    };

    nlohmann::json machine_json() const;

    const SystemModel* system_;
    bool links_;
    std::vector<Run> runs_;
    std::unordered_map<int, std::size_t> last_run_;    // job -> its latest run
    std::vector<std::size_t> open_;                    // runs whose uplinks are still to be read

    // One entry per instant at which something changed; only its last state counts.
    struct PowerColumns { std::vector<double> time, watts, cap, price, carbon; std::vector<int> busy, off; } power_;
    struct Columns {
        std::vector<double> time, stretch, hottest, speed, files, supply;
        std::vector<int> throttled;
        std::vector<std::vector<double>> uplinks;
    } conditions_;
    struct Requeue { SimTime time; int job; std::string reason; };
    std::vector<Requeue> requeues_;
};
