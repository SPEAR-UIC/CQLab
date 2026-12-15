#pragma once

// Measured power per job. "job_power_path" in an experiment or online config
// names a CSV with a header and the columns
//
//   job_id   the job's id in the trace
//   power_w  its mean draw in watts over all its nodes, idle draw included
//
// (other columns are ignored). A listed job then draws that instead of
// max_watts on each of its nodes; jobs that are not listed keep the default.
// The scheduler plans with the same figure, so under a power cap it acts as a
// perfect prediction of the job's power. Needs a system that describes power.

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "../core/job.h"

// job_id -> watts. Throws if the file cannot be read or lacks a column.
std::unordered_map<int, double> read_job_power(const std::string& path);

// cfg["job_power_path"], resolved beside config_path if not found as given;
// empty if the key is absent.
std::string configured_job_power_path(const nlohmann::json& cfg, const std::string& config_path);

// Sets SimJob::power_watts for every job listed in the file. Returns how many
// jobs were matched; an empty path does nothing.
std::size_t apply_job_power(const std::string& path, std::vector<SimJob>& jobs);
