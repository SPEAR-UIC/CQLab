#include "placement_recorder.h"

#include <algorithm>
#include <iomanip>
#include <iterator>

PlacementRecorder::PlacementRecorder(std::shared_ptr<const SystemModel> system)
    : system_(std::move(system)),
      used_procs_(static_cast<std::size_t>(system_->node_count()), 0),
      rack_seen_(static_cast<std::size_t>(system_->rack_count()), -1)
{
    if (system_->node_count() > 0)
        add_run(0, system_->node_count());
    free_nodes_ = system_->node_count();
}

void PlacementRecorder::open(const std::string& placement_csv,
                             const std::string& fragmentation_csv) {
    if (!placement_csv.empty()) {
        placement_file_.open(placement_csv, std::ios::trunc);
        placement_file_ << "job_id,start,nodes,procs,fragments,racks,node_ranges\n";
    }
    if (!fragmentation_csv.empty()) {
        fragmentation_file_.open(fragmentation_csv, std::ios::trunc);
        fragmentation_file_ << "time,free_nodes,free_runs,largest_free_run,fragmentation,busy_procs\n";
    }
}

double PlacementRecorder::fragmentation() const {
    if (free_nodes_ <= 0) return 0.0;
    return 1.0 - static_cast<double>(largest_free_run()) / free_nodes_;
}

// ── Free-run bookkeeping ──────────────────────────────────────────────────────

void PlacementRecorder::add_run(int first, int last) {
    if (last <= first) return;
    runs_[first] = last;
    ++run_lengths_[last - first];
}

void PlacementRecorder::remove_run(std::map<int, int>::iterator it) {
    auto len = run_lengths_.find(it->second - it->first);
    if (--len->second == 0) run_lengths_.erase(len);
    runs_.erase(it);
}

// [first, last) were all idle, so they sit inside exactly one free run: split it.
void PlacementRecorder::mark_busy(int first, int last) {
    auto it = std::prev(runs_.upper_bound(first));
    const int run_first = it->first;
    const int run_last  = it->second;
    remove_run(it);
    add_run(run_first, first);
    add_run(last, run_last);
    free_nodes_ -= last - first;
}

// [first, last) were all busy: a new free run, merged with idle neighbours.
void PlacementRecorder::mark_idle(int first, int last) {
    int run_first = first;
    int run_last  = last;

    auto right = runs_.find(last);
    if (right != runs_.end()) {
        run_last = right->second;
        remove_run(right);
    }
    auto left = runs_.lower_bound(first);
    if (left != runs_.begin()) {
        --left;
        if (left->second == first) {
            run_first = left->first;
            remove_run(left);
        }
    }
    add_run(run_first, run_last);
    free_nodes_ += last - first;
}

// ── Observation ───────────────────────────────────────────────────────────────

void PlacementRecorder::write_fragmentation_row(SimTime time) {
    if (!fragmentation_file_.is_open()) return;
    fragmentation_file_ << std::setprecision(17) << time << ","
                        << free_nodes_ << ","
                        << free_runs() << ","
                        << largest_free_run() << ","
                        << std::setprecision(6) << fragmentation() << ","
                        << busy_procs_ << "\n";
}

// Account for the state that held from last_time_ up to `time`.
void PlacementRecorder::advance_to(SimTime time) {
    if (!started_) {
        started_    = true;
        first_time_ = time;
        last_time_  = time;
        return;
    }
    if (time <= last_time_) return;
    write_fragmentation_row(last_time_);
    const double dt = static_cast<double>(time - last_time_);
    frag_integral_ += fragmentation() * dt;
    runs_integral_ += free_runs() * dt;
    proc_seconds_  += static_cast<double>(busy_procs_) * dt;
    last_time_ = time;
}

void PlacementRecorder::on_change(int job_id, SimTime time,
                                  const Allocation& allocation, bool started) {
    advance_to(time);

    // Apply the shares; nodes whose idle/busy state flips are grouped into
    // ranges of consecutive ids so each range costs one run update.
    int procs = 0;
    int range_first = -1, range_last = -1;
    auto flush = [&]() {
        if (range_first < 0) return;
        if (started) mark_busy(range_first, range_last);
        else         mark_idle(range_first, range_last);
        range_first = range_last = -1;
    };
    for (const NodeShare& share : allocation) {
        int& used = used_procs_[static_cast<std::size_t>(share.node)];
        const bool was_idle = used == 0;
        used += started ? share.res.procs : -share.res.procs;
        procs += share.res.procs;
        const bool flips = started ? was_idle : used == 0;
        if (!flips) continue;
        if (range_first >= 0 && share.node == range_last) {
            ++range_last;
        } else {
            flush();
            range_first = share.node;
            range_last  = share.node + 1;
        }
    }
    flush();

    if (!started) {
        busy_procs_ -= procs;
        return;
    }

    busy_procs_ += procs;

    // Shape of this placement.
    int fragments = 0, racks = 0, previous = -2;
    for (const NodeShare& share : allocation) {
        if (share.node != previous + 1) ++fragments;
        previous = share.node;
        const int rack = system_->nodes[static_cast<std::size_t>(share.node)].rack;
        if (rack_seen_[static_cast<std::size_t>(rack)] != static_cast<int>(placements_)) {
            rack_seen_[static_cast<std::size_t>(rack)] = static_cast<int>(placements_);
            ++racks;
        }
    }
    const int rack_cap  = std::max(1, system_->max_rack_procs);
    const int min_racks = std::max(1, (procs + rack_cap - 1) / rack_cap);

    ++placements_;
    sum_nodes_       += static_cast<double>(allocation.size());
    sum_fragments_   += fragments;
    sum_racks_       += racks;
    sum_rack_spread_ += static_cast<double>(racks) / min_racks;
    if (fragments == 1) ++contiguous_;
    if (racks == 1)     ++single_rack_;

    if (placement_file_.is_open()) {
        placement_file_ << job_id << ","
                        << std::setprecision(17) << time << ","
                        << allocation.size() << ","
                        << procs << ","
                        << fragments << ","
                        << racks << ","
                        << format_node_ranges(allocation) << "\n";
    }
}

void PlacementRecorder::finish(SimTime end_time) {
    advance_to(end_time);
    write_fragmentation_row(last_time_);
    placement_file_.flush();
    fragmentation_file_.flush();
}

PlacementSummary PlacementRecorder::summary() const {
    PlacementSummary s;
    s.placements = placements_;
    if (placements_ > 0) {
        const double n = static_cast<double>(placements_);
        s.avg_nodes        = sum_nodes_ / n;
        s.avg_fragments    = sum_fragments_ / n;
        s.contiguous_frac  = contiguous_ / n;
        s.avg_racks        = sum_racks_ / n;
        s.single_rack_frac = single_rack_ / n;
        s.avg_rack_spread  = sum_rack_spread_ / n;
    }
    const double span = static_cast<double>(last_time_ - first_time_);
    if (span > 0) {
        s.avg_fragmentation = frag_integral_ / span;
        s.avg_free_runs     = runs_integral_ / span;
        if (system_->total_procs() > 0)
            s.alloc_util = proc_seconds_ / (span * system_->total_procs());
    }
    return s;
}

std::string format_node_ranges(const Allocation& allocation) {
    std::string out;
    std::size_t i = 0;
    while (i < allocation.size()) {
        std::size_t j = i;
        while (j + 1 < allocation.size() && allocation[j + 1].node == allocation[j].node + 1)
            ++j;
        if (!out.empty()) out += ' ';
        out += std::to_string(allocation[i].node);
        if (j > i) out += '-' + std::to_string(allocation[j].node);
        i = j + 1;
    }
    return out;
}
