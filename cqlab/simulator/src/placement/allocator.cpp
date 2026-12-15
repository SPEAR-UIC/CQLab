#include "allocator.h"

#include <algorithm>
#include <cctype>

namespace {

// Walks nodes in whatever order a strategy chooses and accumulates the job's
// allocation. All mode-specific rules (whole nodes vs. proc packing, memory,
// GPUs) live here so every strategy is only an ordering.
class Picker {
public:
    Picker(const SystemModel& sys, const std::vector<Resources>& free,
           const Resources& req, Allocation& out)
        : sys_(sys), free_(free), out_(out),
          exclusive_(sys.allocation == AllocationMode::Exclusive),
          want_procs_(req.procs),
          want_mem_(sys.tracks_memory && req.memory_mb > 0 ? req.memory_mb : 0),
          want_gpus_(sys.tracks_gpus && req.gpus > 0 ? req.gpus : 0)
    {
        if (want_mem_ > 0 && want_procs_ > 0)
            mem_per_proc_ = (want_mem_ + want_procs_ - 1) / want_procs_;
        reset();
    }

    void reset() {
        out_.clear();
        need_procs_ = want_procs_;
        need_mem_   = want_mem_;
        need_gpus_  = want_gpus_;
    }

    int  want_procs() const { return want_procs_; }
    bool exclusive()  const { return exclusive_; }
    bool done()       const { return need_procs_ <= 0 && need_mem_ <= 0 && need_gpus_ <= 0; }

    // Procs node i can contribute to this job, ignoring how much is still needed.
    int capacity(int i) const {
        const Resources& f   = free_[static_cast<std::size_t>(i)];
        const Resources& tot = sys_.nodes[static_cast<std::size_t>(i)].total;
        if (exclusive_) {
            const bool idle = tot.procs > 0 && f.procs == tot.procs &&
                              f.memory_mb == tot.memory_mb && f.gpus == tot.gpus;
            if (!idle) return 0;
            if (want_gpus_ > 0 && tot.gpus == 0) return 0;   // GPU jobs go to GPU nodes
            return tot.procs;
        }
        long p = f.procs;
        if (mem_per_proc_ > 0) p = std::min(p, f.memory_mb / mem_per_proc_);
        if (want_gpus_ > 0 && f.gpus == 0) return 0;
        return p > 0 ? static_cast<int>(p) : 0;
    }

    // Take what node i offers toward the outstanding need. No-op once done.
    void take(int i) {
        if (done()) return;
        const int cap = capacity(i);
        if (cap <= 0) return;

        Resources r;
        if (exclusive_) {
            r = sys_.nodes[static_cast<std::size_t>(i)].total;
            need_mem_ -= r.memory_mb;
        } else {
            if (need_procs_ <= 0) return;
            r.procs     = std::min(cap, need_procs_);
            r.memory_mb = r.procs * mem_per_proc_;
            r.gpus      = std::min(free_[static_cast<std::size_t>(i)].gpus, std::max(need_gpus_, 0));
            need_mem_  -= r.memory_mb;
        }
        need_procs_ -= r.procs;
        need_gpus_  -= r.gpus;
        out_.push_back(NodeShare{i, r});
    }

    bool finish() {
        if (!done()) {
            out_.clear();
            return false;
        }
        std::sort(out_.begin(), out_.end(),
                  [](const NodeShare& a, const NodeShare& b) { return a.node < b.node; });
        return true;
    }

private:
    const SystemModel&            sys_;
    const std::vector<Resources>& free_;
    Allocation&                   out_;
    bool exclusive_;
    int  want_procs_;
    long want_mem_;
    int  want_gpus_;
    long mem_per_proc_ = 0;
    int  need_procs_ = 0;
    long need_mem_   = 0;
    int  need_gpus_  = 0;
};

// A maximal run of adjacent nodes that can each contribute something.
struct Hole {
    int start = 0;   // first node
    int end   = 0;   // one past the last node
    int procs = 0;   // total contributable procs
};

std::vector<Hole> find_holes(const Picker& pick, int node_count) {
    std::vector<Hole> holes;
    int i = 0;
    while (i < node_count) {
        const int cap = pick.capacity(i);
        if (cap <= 0) { ++i; continue; }
        Hole h{i, i, 0};
        while (i < node_count) {
            const int c = pick.capacity(i);
            if (c <= 0) break;
            h.procs += c;
            ++i;
        }
        h.end = i;
        holes.push_back(h);
    }
    return holes;
}

void take_range(Picker& pick, int start, int end) {
    for (int i = start; i < end && !pick.done(); ++i)
        pick.take(i);
}

// ── first_fit ────────────────────────────────────────────────────────────────

class FirstFit final : public Allocator {
public:
    std::string name() const override { return "first_fit"; }
    bool any_free_nodes_work() const override { return true; }

    bool select(const SystemModel& sys, const std::vector<Resources>& free,
                const Resources& req, Allocation& out) const override {
        Picker pick(sys, free, req, out);
        take_range(pick, 0, sys.node_count());
        return pick.finish();
    }
};

// ── best_fit ─────────────────────────────────────────────────────────────────

class BestFit final : public Allocator {
public:
    std::string name() const override { return "best_fit"; }
    bool any_free_nodes_work() const override { return true; }

    bool select(const SystemModel& sys, const std::vector<Resources>& free,
                const Resources& req, Allocation& out) const override {
        Picker pick(sys, free, req, out);
        const int n = sys.node_count();

        // Shared nodes: a job that fits on one node goes to the fullest such node.
        if (!pick.exclusive()) {
            int best = -1, best_cap = 0;
            for (int i = 0; i < n; ++i) {
                const int cap = pick.capacity(i);
                if (cap >= pick.want_procs() && (best < 0 || cap < best_cap)) {
                    best = i;
                    best_cap = cap;
                }
            }
            if (best >= 0) {
                pick.take(best);
                if (pick.done()) return pick.finish();
                pick.reset();
            }
        }

        std::vector<Hole> holes = find_holes(pick, n);

        // The smallest hole that holds the whole job.
        const Hole* tight = nullptr;
        for (const Hole& h : holes)
            if (h.procs >= pick.want_procs() && (!tight || h.procs < tight->procs))
                tight = &h;
        if (tight) {
            take_range(pick, tight->start, tight->end);
            if (pick.done()) return pick.finish();
            pick.reset();
        }

        // No single hole is enough: use as few holes as possible.
        std::stable_sort(holes.begin(), holes.end(),
                         [](const Hole& a, const Hole& b) { return a.procs > b.procs; });
        for (const Hole& h : holes) {
            if (pick.done()) break;
            take_range(pick, h.start, h.end);
        }
        return pick.finish();
    }
};

// ── contiguous ───────────────────────────────────────────────────────────────

class Contiguous final : public Allocator {
public:
    std::string name() const override { return "contiguous"; }
    bool one_piece() const override { return true; }

    bool select(const SystemModel& sys, const std::vector<Resources>& free,
                const Resources& req, Allocation& out) const override {
        Picker pick(sys, free, req, out);
        std::vector<Hole> holes = find_holes(pick, sys.node_count());
        // Smallest sufficient hole first, so big holes survive for big jobs.
        std::stable_sort(holes.begin(), holes.end(),
                         [](const Hole& a, const Hole& b) { return a.procs < b.procs; });
        for (const Hole& h : holes) {
            if (h.procs < pick.want_procs()) continue;
            pick.reset();
            take_range(pick, h.start, h.end);
            if (pick.done()) return pick.finish();
        }
        pick.reset();
        return pick.finish();
    }
};

// ── rack_aware, group_aware, compact ─────────────────────────────────────────

// Fewest racks, or fewest network groups: the same choice over another grouping.
// `close`: where groups have neighbours (torus, hypercube), groups that stand close
// together rather than the emptiest ones.
class RackAware final : public Allocator {
public:
    explicit RackAware(bool network_groups = false, bool close = false) : network_groups_(network_groups), close_(close) {}
    std::string name() const override { return close_ ? "compact" : network_groups_ ? "group_aware" : "rack_aware"; }
    bool any_free_nodes_work() const override { return true; }

    bool select(const SystemModel& sys, const std::vector<Resources>& free,
                const Resources& req, Allocation& out) const override {
        Picker pick(sys, free, req, out);
        const std::vector<std::vector<int>>& members =
            network_groups_ && sys.performance && sys.performance->network ? sys.performance->group_nodes
                                                                           : sys.rack_nodes;

        struct Rack { int id; int procs; };
        std::vector<Rack> racks;
        racks.reserve(members.size());
        for (int r = 0; r < static_cast<int>(members.size()); ++r) {
            int procs = 0;
            for (int node : members[static_cast<std::size_t>(r)])
                procs += pick.capacity(node);
            if (procs > 0) racks.push_back(Rack{r, procs});
        }

        auto take_rack = [&](int r) {
            for (int node : members[static_cast<std::size_t>(r)]) {
                if (pick.done()) break;
                pick.take(node);
            }
        };

        // The fullest rack that still holds the whole job.
        const Rack* tight = nullptr;
        for (const Rack& r : racks)
            if (r.procs >= pick.want_procs() && (!tight || r.procs < tight->procs))
                tight = &r;
        if (tight) {
            take_rack(tight->id);
            if (pick.done()) return pick.finish();
            pick.reset();
        }

        if (close_ && sys.performance && !sys.performance->grid.empty()) {
            // Around each group in turn the nearest ones until the job fits. The best is where
            // traffic from all nodes to all others has the fewest links to pass.
            std::vector<std::pair<int, int>> best, chosen;       // group, procs
            double least = -1.0;
            std::vector<std::pair<int, const Rack*>> near;
            for (const Rack& centre : racks) {
                near.clear();
                for (const Rack& r : racks) near.emplace_back(sys.performance->hops(centre.id, r.id), &r);
                std::stable_sort(near.begin(), near.end(), [](const auto& a, const auto& b) {
                    return a.first != b.first ? a.first < b.first : a.second->procs > b.second->procs;
                });
                chosen.clear();
                int left = pick.want_procs();
                double cost = 0.0;
                for (const auto& [far, r] : near) {
                    if (left <= 0 || (least >= 0 && cost >= least)) break;
                    const int here = std::min(left, r->procs);
                    for (const auto& [g, procs] : chosen) cost += static_cast<double>(here) * procs * sys.performance->hops(g, r->id);
                    chosen.emplace_back(r->id, here);
                    left -= here;
                }
                if (left <= 0 && (least < 0 || cost < least)) {
                    least = cost;
                    best = chosen;
                }
            }
            for (const auto& [g, procs] : best) take_rack(g);
            if (pick.done()) return pick.finish();
            pick.reset();
        }

        // Spans racks: emptiest racks first, so it spans as few as possible.
        std::stable_sort(racks.begin(), racks.end(),
                         [](const Rack& a, const Rack& b) { return a.procs > b.procs; });
        for (const Rack& r : racks) {
            if (pick.done()) break;
            take_rack(r.id);
        }
        return pick.finish();
    }

private:
    bool network_groups_;
    bool close_;
};

// ── fastest ──────────────────────────────────────────────────────────────────

class Fastest final : public Allocator {
public:
    std::string name() const override { return "fastest"; }
    bool any_free_nodes_work() const override { return true; }

    bool select(const SystemModel& sys, const std::vector<Resources>& free,
                const Resources& req, Allocation& out) const override {
        Picker pick(sys, free, req, out);
        for (int k = 0; k < sys.node_count() && !pick.done(); ++k)
            pick.take(sys.performance ? sys.performance->nodes_by_speed[static_cast<std::size_t>(k)] : k);
        return pick.finish();
    }
};

}  // namespace

bool select_on_nodes(const SystemModel& sys, const std::vector<Resources>& free,
                     const Resources& req, const std::vector<int>& nodes, Allocation& out) {
    Picker pick(sys, free, req, out);
    const int count = static_cast<int>(free.size());
    for (int node : nodes) {
        if (node < 0 || node >= count) {
            out.clear();
            return false;
        }
        pick.take(node);
    }
    return pick.finish();
}

std::shared_ptr<const Allocator> make_allocator(const std::string& raw_name) {
    std::string name = raw_name;
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name == "first_fit" || name == "firstfit")    return std::make_shared<const FirstFit>();
    if (name == "best_fit" || name == "bestfit")      return std::make_shared<const BestFit>();
    if (name == "contiguous")                         return std::make_shared<const Contiguous>();
    if (name == "rack_aware" || name == "rackaware")  return std::make_shared<const RackAware>();
    if (name == "group_aware" || name == "groupaware") return std::make_shared<const RackAware>(true);
    if (name == "compact")     return std::make_shared<const RackAware>(true, true);
    if (name == "fastest")                            return std::make_shared<const Fastest>();
    return nullptr;
}

const std::vector<std::string>& allocator_names() {
    static const std::vector<std::string> names = {"first_fit", "best_fit", "contiguous", "rack_aware",
                                                   "group_aware", "fastest", "compact"};
    return names;
}
