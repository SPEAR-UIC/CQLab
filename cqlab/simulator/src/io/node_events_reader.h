#pragma once

// Node events for a run: failures, maintenance and reservations on named
// nodes (see core/node_window.h). They need a described system.
//
// In an experiment or online config, "node_events" is an object, or the path
// of a JSON file holding one:
//
//   "node_events": {
//     "failures": { "mtbf_hours": 20000, "mttr_hours": 4, "seed": 1 },
//     "windows": [
//       { "kind": "failure",     "nodes": "12-15",      "start": 3600,  "end": 7200 },
//       { "kind": "maintenance", "rack": "r3",          "start": 86400, "end": 100800,
//         "notice": 43200 },
//       { "kind": "reservation", "partition": "debug",  "start": 7200,  "end": 14400,
//         "queue": "workshop", "name": "tutorial" }
//     ]
//   }
//
// Times are simulation seconds — the clock of jobs.csv, where the first
// submitted job arrives at 0. A window names its nodes with one of "nodes"
// (ids: "0-15 32" or [0, 1, 2]), "rack" or "partition" (a name or a list).
// "notice" is when the scheduler learns of a maintenance or reservation
// (default: from the start of the run); a failure is never announced.
// A reservation's "queue" names the system queue that may use it; without one
// the nodes are simply kept free.
//
// "failures" draws random node failures: every node fails on average once per
// mtbf_hours and stays down mttr_hours on average (both exponential). The same
// seed gives the same failures on every platform and for every driver.

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../core/node_window.h"
#include "../core/system_model.h"

struct FailureModel {
    double        mtbf_hours = 0.0;   // per node; 0 = no random failures
    double        mttr_hours = 1.0;
    std::uint64_t seed       = 1;
    bool enabled() const { return mtbf_hours > 0.0; }
};

struct NodeEvents {
    std::vector<NodeWindow> windows;    // as written in the config
    FailureModel            failures;   // drawn per run, over that run's time span
    bool empty() const { return windows.empty() && !failures.enabled(); }
};

NodeEvents node_events_from_json(const nlohmann::json& j, const SystemModel& sys);

// Reads cfg["node_events"] (object or file path, resolved beside config_path
// if not found as given). Returns nothing if the key is absent; throws if it is
// present without a system.
NodeEvents load_configured_node_events(const nlohmann::json& cfg, const std::string& config_path,
                                       const SystemModel* sys);

// Random failures over [from, to), in time order.
std::vector<NodeWindow> generate_failures(const SystemModel& sys, const FailureModel& model,
                                          SimTime from, SimTime to);

// The windows of one run: the configured ones plus failures drawn over the
// span of its submissions (and a tail after the last one, so jobs still
// running then can fail too): of a week or a quarter of the span, or with `long_tail`
// of a hundred days, longer than any match goes on.
std::vector<NodeWindow> node_windows_for_run(const NodeEvents& events, const SystemModel& sys,
                                             SimTime first_submit, SimTime last_submit, bool long_tail = false);

// "0-15 32 40-47" for a sorted list of node ids.
std::string node_ranges(const std::vector<int>& nodes);
