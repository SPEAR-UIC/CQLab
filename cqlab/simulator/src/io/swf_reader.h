#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/job.h"
#include "../core/sim_time.h"
#include "../core/system_model.h"

// Build one validated SimJob from SWF-semantic primitive fields — the SAME
// record semantics SwfReader::read() applies per trace line: runtime is clamped
// to the request (actual_run = min(run_time, requested_time)); walltime and
// requested_time both take the requested time; priority is 0. Returns nullopt
// for an invalid record (non-positive id / runtime / requested_time / procs, or
// negative submit), and on nullopt sets *reject_reason (when non-null) to a
// short machine-readable slug. Single-sourced so the online stream path
// (submit_job) constructs records identically to trace reads — the stream==trace
// equivalence test guards this. num_allocated_procs is the SWF field-5 fallback
// used only when requested procs are absent; stream callers may pass 0.
std::optional<SimJob> make_swf_job_record(
    long long id, double submit_time, double requested_time, double run_time,
    long long num_requested_procs, long long num_allocated_procs = 0,
    long long requested_memory = 0, long long user_id = -1,
    long long group_id = -1, long long queue_id = -1,
    std::string* reject_reason = nullptr);

// ── Extended SWF (docs/TRACE_FORMAT.md) ──────────────────────────────────────
// A trace may append columns after the 18 standard ones and name them, in
// column order, in a header line:
//
//   ; ExtFields: power_w gpus alloc_nodes
//
// A value of -1 means unknown, as in SWF. Columns this engine reads:
//
//   power_w      the job's mean draw in watts over all its nodes  -> Job::power_watts
//   energy_j     the job's energy in joules; gives power_w (energy / run time)
//                for a job that has none
//   gpus         GPUs the job asks for                            -> Resources::gpus
//   priority     the job's priority                               -> Job::priority
//   mem_per_node_mb  memory each of its nodes must have           -> Job::mem_per_node_mb
//   net_gbs      GB/s each of its nodes sends, averaged over the run -> Job::net_gbs
//   comm_frac    share of its run time spent communicating, 0 to 1   -> Job::comm_frac
//   io_gbs, io_frac  the same two for its traffic with the file system -> Job::io_gbs, io_frac
//   comm_pattern "uniform" or "neighbor"                          -> Job::comm_pattern
//   alloc_nodes  the nodes it ran on (see expand_nodelist)        -> recorded_nodes()
//
// Any other declared column is skipped, so a trace may carry more than the
// engine models. A trace without the header line is plain SWF and is read
// exactly as before.
struct SwfExtension {
    int                      version = 0;        // "; ExtVersion:", 0 if absent
    std::vector<std::string> fields;             // declared columns, in order
    std::vector<std::string> used;               // of those, the ones read
    std::vector<std::string> ignored;            // of those, the ones skipped
    std::size_t              jobs_with_power = 0;
    std::size_t              jobs_with_nodes = 0;
};

class SwfReader {

public:
    explicit SwfReader(const std::string& filepath);
    std::vector<SimJob> read();
    int max_procs()     const;
    int max_nodes()     const;
    SimTime unix_start_time()  const;

    // What the trace declared beyond the 18 standard columns (empty for plain SWF).
    const SwfExtension& extension() const { return ext_; }
    // job id -> the alloc_nodes text of that job, for jobs that have one.
    const std::unordered_map<int, std::string>& recorded_nodes() const { return recorded_nodes_; }

private:
    enum class ExtKind { Ignored, Power, Energy, Gpus, Priority, AllocNodes,
                         NodeMemory, NetGbs, CommFrac, Pattern, IoGbs, IoFrac };

    void parse_header(const std::string& line);
    void declare_extension(const std::string& names);
    void read_extension(std::istringstream& rest, SimJob& job, double run_time);

    std::string filepath_;
    int max_procs_          = 0;
    int max_nodes_          = 0;
    SimTime unix_start_time_   = 0;
    SwfExtension         ext_;
    std::vector<ExtKind> ext_kinds_;             // one per declared column
    std::unordered_map<int, std::string> recorded_nodes_;
};

// Throws if two successive submissions lie more than five years apart, naming the
// job after the gap: that is a broken date, not a quiet machine, and a run would
// spend its time (and the disk) on the years in between.
void check_submission_times(const std::vector<SimJob>& jobs);

// For a run on the single pool of processors, which has no nodes to speak of:
// forget the memory and GPUs jobs ask for. The pool has none, so a job that
// asked for any could never start and would block the queue for ever.
void drop_node_requirements(std::vector<SimJob>& jobs);

// A node list as written in alloc_nodes, expanded to one name per node:
//
//   "r1n[01-03,07],r2n5"  ->  r1n01 r1n02 r1n03 r1n07 r2n5     (Slurm hostlist)
//   "12-15,40"            ->  12 13 14 15 40                   (node indices)
//
// No spaces. Returns an empty list for text it cannot read or that names more
// than a million nodes.
std::vector<std::string> expand_nodelist(const std::string& text);

// Maps each job's node list onto `sys`: a name is a node's name in the system,
// or else a 0-based index into its node order. A job with a node the system
// does not have keeps no recorded placement and is counted in `unresolved`.
RecordedPlacement resolve_recorded_nodes(const SystemModel& sys,
                                         const std::unordered_map<int, std::string>& lists,
                                         std::size_t* unresolved = nullptr);
