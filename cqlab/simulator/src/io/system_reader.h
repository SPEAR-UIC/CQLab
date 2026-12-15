#pragma once

#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "../core/system_model.h"

// Build a SystemModel from its JSON description. Schema (docs/SYSTEM_AND_PLACEMENT.md):
//
//   {
//     "name": "polaris",
//     "allocation": "exclusive",          // or "shared"
//     "allocator": "first_fit",           // first_fit | best_fit | contiguous | rack_aware
//     "node_groups": [                    // homogeneous blocks, numbered in order
//       { "name": "x", "count": 560, "procs": 1, "memory_mb": 524288, "gpus": 4,
//         "nodes_per_rack": 16, "partition": "prod" }
//     ],
//     "nodes": [                          // and/or nodes listed one by one
//       { "name": "big0", "procs": 4, "rack": "r-big", "partition": "bigmem" }
//     ]
//   }
//
// A uniform machine can skip the groups:
//   { "node_count": 560, "procs_per_node": 1, "nodes_per_rack": 16 }
//
// Queues (optional) — where jobs may run, their limits and their rank. A job
// goes to the queue listing its trace queue number (SWF field 15), else to the
// first "route_by_size" queue whose min_procs / max_procs / max_walltime it
// meets, else to the default queue. Either every queue names a partition or
// none does.
//   "queues": [
//     { "name": "debug", "trace_queue": [1, 2], "partition": "debug", "priority": 10,
//       "route_by_size": true, "max_procs": 8, "max_walltime": 3600,
//       "max_running": 4, "preempts": true },
//     { "name": "prod", "default": true, "partition": "prod", "preemptible": true }
//   ]
//
// Power (optional) — node watts as defaults for every node, plus the system
// settings; a group or node may override the three watts keys:
//   "power": { "idle_watts": 250, "max_watts": 700, "off_watts": 15,
//              "pue": 1.2, "cap_watts": 300000, "price_per_kwh": 0.08,
//              "idle_shutdown_seconds": 600, "boot_seconds": 120 }
//
// The facility behind the machine and a cap that changes over time (optional,
// docs/FACILITY_AND_OBJECTIVES.md), both inside "power":
//   "facility": { "start_hour": 0,
//                 "conversion": { "efficiency": [[0.1, 0.90], [0.5, 0.96], [1.0, 0.95]] },
//                 "cooling": { "cop": 5.5, "cop_per_degree": -0.12, "reference_c": 20,
//                              "min_cop": 2.5, "free_cooling_below_c": 10,
//                              "fan_pump_fraction": 0.03 },
//                 "temperature_c": [...], "price_per_kwh": [...], "carbon_g_per_kwh": "grid.csv" }
//   "cap_schedule": [...]   or   { "follow": "carbon_g_per_kwh", "above": 300, "cap_watts": 700000 }
// A signal is a number, a list of hourly values that repeats, an object
// { "values", "step_seconds", "start_hour" }, or a CSV of time,value rows.
// Files are looked up as given, then under `base_dir`.
//
// Throws std::runtime_error on a malformed or empty description.
SystemModel system_from_json(const nlohmann::json& j, const std::string& base_dir = "");
SystemModel system_from_file(const std::string& path);

// Resolve the system a run config asks for: an inline "system" object or a
// "system_path" file (looked up as given, then relative to the config file's
// directory). Returns nullptr when the config names neither — the legacy
// single-pool machine.
std::shared_ptr<const SystemModel> load_configured_system(const nlohmann::json& cfg,
                                                          const std::string& config_path = "");

// `base` with a run's own power overrides applied: the keys "power_cap_watts",
// "power_cap_schedule", "facility", "idle_shutdown_seconds" and "boot_seconds"
// of `j` (an experiment, a driver entry or an online config). Throws like
// system_from_json.
PowerConfig apply_power_overrides(PowerConfig base, const SystemModel& sys, const nlohmann::json& j,
                                  const std::string& base_dir = "");
