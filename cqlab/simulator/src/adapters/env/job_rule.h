#pragma once

// JobRule — a scheduler written as one formula, evaluated inside the engine.
//
// CQLab parses the formula ("walltime * procs if waited < 3600 else 0") and sends
// its tree as JSON: a number, a name, or [operation, arguments...]. The meaning of
// every operation is Python's, as CQLab's own evaluator has it
// (CQLab/cqlab/formula.py): the two must choose the same jobs, and a test says so.

#include <array>
#include <cstddef>
#include <vector>

#include <nlohmann/json.hpp>

class JobRule {
public:
    // What a formula can name; order matters only here.
    enum Name { Procs, Walltime, Waited, Fits, Power, Memory, Net, Comm, Neighbor, Files, Io, Gpus, User,
                Used, Share, UserJobs, UserProcs, UserWaiting, Turn,
                Free, Total, Queue, Running, Hour, NetworkLoad, FileLoad, Draw, Headroom, Price, Carbon, Heat, Stretch, Longest, Demand,
                kNames };
    using Values = std::array<double, kNames>;

    // Throws std::runtime_error naming what it does not know.
    explicit JobRule(const nlohmann::json& tree);

    double operator()(const Values& v) const { return eval(root_, v); }
    bool uses(Name n) const { return used_[n]; }
    // Whether it looks at a job at all, or only at the machine.
    bool uses_jobs() const { for (int n = Procs; n <= Turn; ++n) if (used_[static_cast<std::size_t>(n)]) return true; return false; }
    bool uses_users() const { for (int n = Used; n <= Turn; ++n) if (used_[static_cast<std::size_t>(n)]) return true; return false; }

private:
    enum class Op { Number, Value, Add, Sub, Mul, Div, Mod, Pow, Neg, Not, Lt, Le, Gt, Ge, Eq, Ne, And, Or, If, Min, Max, Abs, Sqrt, Log, Exp };
    struct Node {
        Op     op = Op::Number;
        double number = 0.0;
        int    name = 0;
        std::vector<int> args;
    };

    int    add(const nlohmann::json& tree, int depth);
    double eval(int at, const Values& v) const;

    std::vector<Node> nodes_;
    int root_ = 0;
    std::array<bool, kNames> used_{};
};
