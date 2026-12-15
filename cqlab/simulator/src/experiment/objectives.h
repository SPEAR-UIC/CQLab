#pragma once

// Multi-objective bookkeeping for an experiment: the drivers a "sweep" stands
// for, which of two results is better on a metric, and which drivers are on
// the Pareto front of a chosen set of objectives.

#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

// A driver entry may carry "sweep": { key: [values...], ... }. It then stands
// for one driver per combination of values, each a copy of the entry with the
// keys set ("weights.wait" reaches into an object), tagged
// <tag>__<value>_<value>, and with "sweep_params" = "key=value;key=value".
// A value that is an object or a list shows as opt1, opt2, ... (its place in
// the list), null as none.
// Entries without a sweep come back unchanged. Throws std::runtime_error on a
// malformed sweep.
std::vector<nlohmann::json> expand_driver_sweeps(const nlohmann::json& drivers);

struct Objective {
    std::string metric;
    bool        maximize = false;
};

// True for the metrics where more is better (utilization, fairness, jobs completed).
bool metric_is_maximized(const std::string& metric);

// "wait_avg", "max:utilization", or { "metric": "...", "goal": "min" | "max" }.
std::vector<Objective> parse_objectives(const nlohmann::json& list);

// Non-dominated sorting. `values[i]` holds driver i's objectives in order.
// Returns each driver's rank (1 = on the Pareto front, 2 = on the front once
// rank 1 is removed, ...). A driver dominates another if it is at least as good
// on every objective and better on one.
std::vector<int> pareto_ranks(const std::vector<std::vector<double>>& values,
                              const std::vector<Objective>& objectives);
