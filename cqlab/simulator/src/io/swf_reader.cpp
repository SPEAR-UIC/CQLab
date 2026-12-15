#include "swf_reader.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {

// A number in an extension column; false for text that is not one.
bool to_number(const std::string& token, double& out) {
    if (token.empty()) return false;
    char* end = nullptr;
    out = std::strtod(token.c_str(), &end);
    return end != token.c_str() && *end == '\0' && std::isfinite(out);
}

bool all_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

const std::size_t kMaxListedNodes = 1000000;

// "07-10" -> 07 08 09 10 (the width of the lower bound is kept); "5" -> 5.
bool expand_range(const std::string& part, std::vector<std::string>& out) {
    const std::size_t dash = part.find('-');
    const std::string lo = part.substr(0, dash);
    const std::string hi = dash == std::string::npos ? lo : part.substr(dash + 1);
    if (!all_digits(lo) || !all_digits(hi) || lo.size() > 9 || hi.size() > 9) return false;
    const long a = std::stol(lo), b = std::stol(hi);
    if (b < a || static_cast<std::size_t>(b - a) >= kMaxListedNodes) return false;
    const bool padded = lo.size() > 1 && lo[0] == '0';
    for (long v = a; v <= b; ++v) {
        std::string s = std::to_string(v);
        if (padded && s.size() < lo.size()) s.insert(0, lo.size() - s.size(), '0');
        out.push_back(std::move(s));
    }
    return true;
}

// One comma-free item, or one with bracket groups: "r1n[01-03,07]".
bool expand_item(const std::string& item, std::vector<std::string>& out) {
    const std::size_t open = item.find('[');
    if (open == std::string::npos) {
        if (item.empty() || item.find(']') != std::string::npos) return false;
        // Bare "12-15" is a range of node indices; anything else is one name.
        const std::size_t dash = item.find('-');
        if (dash != std::string::npos && all_digits(item.substr(0, dash)) && all_digits(item.substr(dash + 1)))
            return expand_range(item, out);
        out.push_back(item);
        return true;
    }
    const std::size_t close = item.find(']', open);
    if (close == std::string::npos) return false;
    std::vector<std::string> numbers, tails;
    std::stringstream inner(item.substr(open + 1, close - open - 1));
    std::string part;
    while (std::getline(inner, part, ','))
        if (!expand_range(part, numbers)) return false;
    const std::string rest = item.substr(close + 1);
    if (rest.empty()) tails.push_back("");
    else if (!expand_item(rest, tails)) return false;
    if (numbers.empty() || numbers.size() * tails.size() > kMaxListedNodes) return false;
    const std::string prefix = item.substr(0, open);
    for (const std::string& n : numbers)
        for (const std::string& t : tails)
            out.push_back(prefix + n + t);
    return true;
}

}  // namespace

void check_submission_times(const std::vector<SimJob>& jobs) {
    std::vector<std::pair<double, int>> at;
    at.reserve(jobs.size());
    for (const SimJob& job : jobs) at.emplace_back(static_cast<double>(job.submit_time), job.id);
    std::sort(at.begin(), at.end());
    for (std::size_t i = 1; i < at.size(); ++i) {
        const double years = (at[i].first - at[i - 1].first) / (365.25 * 86400.0);
        if (years > 5)
            throw std::runtime_error("trace: job " + std::to_string(at[i].second) + " is submitted " +
                                     std::to_string(static_cast<long>(years)) + " years after the one before it (job " +
                                     std::to_string(at[i - 1].second) + "): is one of the dates wrong?");
    }
}

void drop_node_requirements(std::vector<SimJob>& jobs) {
    for (SimJob& job : jobs) {
        job.requested.memory_mb = 0;
        job.requested.gpus      = 0;
        job.mem_per_node_mb     = 0;
    }
}

std::vector<std::string> expand_nodelist(const std::string& text) {
    std::vector<std::string> names;
    std::string item;
    int depth = 0;
    auto flush = [&]() {
        const bool ok = expand_item(item, names) && names.size() <= kMaxListedNodes;
        item.clear();
        return ok;
    };
    for (char c : text) {
        if (c == '[') ++depth;
        if (c == ']') --depth;
        if (depth < 0) return {};
        if (c == ',' && depth == 0) {
            if (!flush()) return {};
        } else {
            item.push_back(c);
        }
    }
    if (depth != 0 || !flush()) return {};
    return names;
}

RecordedPlacement resolve_recorded_nodes(const SystemModel& sys,
                                         const std::unordered_map<int, std::string>& lists,
                                         std::size_t* unresolved) {
    std::unordered_map<std::string, int> by_name;
    by_name.reserve(sys.nodes.size());
    for (std::size_t i = 0; i < sys.nodes.size(); ++i)
        by_name.emplace(sys.nodes[i].name, static_cast<int>(i));

    RecordedPlacement placed;
    std::size_t missed = 0;
    for (const auto& [job_id, text] : lists) {
        std::vector<int> nodes;
        bool ok = true;
        for (const std::string& name : expand_nodelist(text)) {
            auto it = by_name.find(name);
            if (it != by_name.end()) {
                nodes.push_back(it->second);
            } else if (all_digits(name) && name.size() <= 9 &&
                       std::stol(name) < static_cast<long>(sys.nodes.size())) {
                nodes.push_back(static_cast<int>(std::stol(name)));
            } else {
                ok = false;
                break;
            }
        }
        if (!ok || nodes.empty()) {
            ++missed;
            continue;
        }
        std::sort(nodes.begin(), nodes.end());
        nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
        placed.emplace(job_id, std::move(nodes));
    }
    if (unresolved) *unresolved = missed;
    return placed;
}

std::optional<SimJob> make_swf_job_record(
    long long id, double submit_time, double requested_time, double run_time,
    long long num_requested_procs, long long num_allocated_procs,
    long long requested_memory, long long user_id,
    long long group_id, long long queue_id,
    std::string* reject_reason)
{
    auto reject = [&](const char* reason) -> std::optional<SimJob> {
        if (reject_reason) *reject_reason = reason;
        return std::nullopt;
    };

    // Damaged or mixed-up files: numbers no trace means. A job "submitted" in a
    // billion years would keep the run writing empty hours until then.
    const double latest = 1e10;        // seconds: 317 years, past any Unix time
    const long long most = std::numeric_limits<int>::max();
    for (const double v : {submit_time, requested_time, run_time})
        if (!std::isfinite(v) || v > latest)            return reject("time_out_of_range");
    if (id > most || num_requested_procs > most || num_allocated_procs > most)
        return reject("number_out_of_range");

    double actual_run = run_time;
    if (static_cast<long long>(run_time) > static_cast<long long>(requested_time))
        actual_run = requested_time;

    if (id <= 0)                                        return reject("non_positive_id");
    if (static_cast<long long>(submit_time) < 0)        return reject("negative_submit_time");
    if (static_cast<long long>(actual_run) <= 0)        return reject("non_positive_runtime");
    if (static_cast<long long>(requested_time) <= 0)    return reject("non_positive_requested_time");

    Resources res;
    res.procs     = static_cast<int>(num_requested_procs > 0 ? num_requested_procs : num_allocated_procs);
    res.memory_mb = static_cast<long>(requested_memory > 0 ? requested_memory : 0);
    if (res.procs <= 0)                                 return reject("non_positive_procs");

    SimJob job(static_cast<int>(id), submit_time, requested_time, res, actual_run, 0, requested_time);
    job.user_id  = user_id;
    job.group_id = group_id;
    job.queue_id = static_cast<int>(queue_id);
    return job;
}

SwfReader::SwfReader(const std::string& filepath) : filepath_(filepath) {}

std::vector<SimJob> SwfReader::read() {
    std::ifstream file(filepath_);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open SWF file: " + filepath_);
    }

    std::vector<SimJob> jobs;
    std::string line;
    recorded_nodes_.clear();
    ext_.jobs_with_power = ext_.jobs_with_nodes = 0;

    while (std::getline(file, line)) {
        if (line.empty() || line[0] == ';') {
            parse_header(line);
            continue;
        }

        std::istringstream iss(line);

        long long wait_time, used_memory, requested_memory, think_time;
        double avg_cpu_time;
        long long num_allocated_procs, status, user_id, group_id,
                  executable_number, partition_number, preceding_job_number;

        long long id, queue_id, num_requested_procs;
        double submit_time, run_time;
        double requested_time;

        iss >> id >> submit_time >> wait_time >> run_time
            >> num_allocated_procs >> avg_cpu_time >> used_memory
            >> num_requested_procs >> requested_time >> requested_memory
            >> status >> user_id >> group_id >> executable_number
            >> queue_id >> partition_number >> preceding_job_number >> think_time;

        if (iss.fail()) continue;

        std::optional<SimJob> job = make_swf_job_record(
            id, submit_time, requested_time, run_time,
            num_requested_procs, num_allocated_procs, requested_memory,
            user_id, group_id, queue_id);
        if (job) {
            if (wait_time >= 0 && wait_time < 10000000000LL) job->recorded_wait = static_cast<SimTime>(wait_time);
            if (preceding_job_number >= 0 && preceding_job_number <= std::numeric_limits<int>::max()) {
                job->after      = static_cast<int>(preceding_job_number);
                job->think_time = static_cast<SimTime>(std::clamp(think_time, 0LL, 10000000000LL));
            }
            if (!ext_kinds_.empty()) read_extension(iss, *job, run_time);
            jobs.push_back(*job);
        }
    }

    return jobs;
}

void SwfReader::parse_header(const std::string& line) {
    if (line.size() < 2 || line[0] != ';') return;

    std::string content = line.substr(1);
    size_t start = content.find_first_not_of(" \t");
    if (start == std::string::npos) return;
    content = content.substr(start);

    size_t colon = content.find(':');
    if (colon == std::string::npos) return;

    std::string key   = content.substr(0, colon);
    std::string value = content.substr(colon + 1);
    start = value.find_first_not_of(" \t");
    if (start != std::string::npos) value = value.substr(start);

    if      (key == "MaxNodes")      max_nodes_       = std::stoi(value);
    else if (key == "MaxProcs")      max_procs_       = std::stoi(value);
    else if (key == "UnixStartTime") unix_start_time_ = std::stod(value);
    else if (key == "ExtFields")     declare_extension(value);
    else if (key == "ExtVersion")    ext_.version = std::atoi(value.c_str());
}

// "; ExtFields: power_w gpus alloc_nodes" — names in column order, separated by
// spaces or commas.
void SwfReader::declare_extension(const std::string& names) {
    ext_.fields.clear();
    ext_.used.clear();
    ext_.ignored.clear();
    ext_kinds_.clear();

    std::string cleaned = names;
    std::replace(cleaned.begin(), cleaned.end(), ',', ' ');
    std::istringstream in(cleaned);
    std::string name;
    while (in >> name) {
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const ExtKind kind = name == "power_w"     ? ExtKind::Power
                           : name == "energy_j"    ? ExtKind::Energy
                           : name == "gpus"        ? ExtKind::Gpus
                           : name == "priority"    ? ExtKind::Priority
                           : name == "alloc_nodes" ? ExtKind::AllocNodes
                           : name == "mem_per_node_mb" ? ExtKind::NodeMemory
                           : name == "net_gbs"      ? ExtKind::NetGbs
                           : name == "comm_frac"    ? ExtKind::CommFrac
                           : name == "comm_pattern" ? ExtKind::Pattern
                           : name == "io_gbs"       ? ExtKind::IoGbs
                           : name == "io_frac"      ? ExtKind::IoFrac
                                                   : ExtKind::Ignored;
        ext_.fields.push_back(name);
        (kind == ExtKind::Ignored ? ext_.ignored : ext_.used).push_back(name);
        ext_kinds_.push_back(kind);
    }
}

// The columns after the 18th of one job line. A missing or unreadable value is
// unknown; it never drops the job.
void SwfReader::read_extension(std::istringstream& rest, SimJob& job, double run_time) {
    std::string token;
    double value = 0.0, energy = -1.0;
    for (const ExtKind kind : ext_kinds_) {
        if (!(rest >> token)) break;
        if (kind == ExtKind::Ignored) continue;
        if (kind == ExtKind::AllocNodes) {
            if (token != "-1" && token != "-") recorded_nodes_[job.id] = token;
            continue;
        }
        if (kind == ExtKind::Pattern) {
            if (token == "neighbor") job.comm_pattern = CommPattern::Neighbor;
            continue;
        }
        if (!to_number(token, value) || value < 0) continue;
        switch (kind) {
            case ExtKind::Power:    job.power_watts = value; break;
            case ExtKind::Energy:   energy = value; break;
            case ExtKind::Gpus:     job.requested.gpus = static_cast<int>(value); break;
            case ExtKind::Priority: job.priority = static_cast<int>(value); break;
            case ExtKind::NodeMemory: job.mem_per_node_mb = static_cast<long>(value); break;
            case ExtKind::NetGbs:     job.net_gbs = value; break;
            case ExtKind::CommFrac:   job.comm_frac = std::min(value, 1.0); break;
            case ExtKind::IoGbs:      job.io_gbs = value; break;
            case ExtKind::IoFrac:     job.io_frac = std::min(value, 1.0); break;
            default: break;
        }
    }
    if (job.power_watts < 0 && energy >= 0 && run_time > 0)
        job.power_watts = energy / run_time;
    if (job.power_watts >= 0) ++ext_.jobs_with_power;
    if (recorded_nodes_.count(job.id)) ++ext_.jobs_with_nodes;
}

int  SwfReader::max_procs()       const { return max_procs_; }
int  SwfReader::max_nodes()       const { return max_nodes_; }
SimTime SwfReader::unix_start_time() const { return unix_start_time_; }
