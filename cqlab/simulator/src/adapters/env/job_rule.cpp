#include "job_rule.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace {

const char* const kNameText[JobRule::kNames] = {
    "procs", "walltime", "waited", "fits", "power", "memory", "net", "comm", "neighbor", "files", "io", "gpus", "user",
    "used", "share", "user_jobs", "user_procs", "user_waiting", "turn",
    "free", "total", "queue", "running", "hour", "network_load", "file_load", "draw", "headroom", "price", "carbon", "heat", "stretch", "longest", "demand"};

double divide(double a, double b) {
    constexpr double inf = std::numeric_limits<double>::infinity();
    if (b != 0.0) return a / b;                          // also when b is not a number
    return a > 0 ? inf : a < 0 ? -inf : 0.0;
}

double power(double a, double b) {
    if (std::abs(b) > 10) throw std::runtime_error("exponents above 10 are not allowed");
    const double r = std::pow(a, b);
    // Python raises where C returns an infinity; CQLab takes both as +infinity.
    if (std::isinf(r) && std::isfinite(a)) return std::numeric_limits<double>::infinity();
    return r;
}

double modulo(double a, double b) {                      // the sign of the divisor, as in Python; by zero: by one
    if (b == 0.0) b = 1.0;
    double r = std::fmod(a, b);
    if (r != 0.0) {
        if ((b < 0) != (r < 0)) r += b;
    } else {
        r = std::copysign(0.0, b);
    }
    return r;
}

}  // namespace

JobRule::JobRule(const nlohmann::json& tree) { root_ = add(tree, 0); }

int JobRule::add(const nlohmann::json& tree, int depth) {
    struct Kind { Op op; std::size_t least, most; };
    static const std::unordered_map<std::string, Kind> kinds = {
        {"+", {Op::Add, 2, 2}}, {"-", {Op::Sub, 2, 2}}, {"*", {Op::Mul, 2, 2}}, {"/", {Op::Div, 2, 2}}, {"%", {Op::Mod, 2, 2}},
        {"**", {Op::Pow, 2, 2}}, {"neg", {Op::Neg, 1, 1}}, {"not", {Op::Not, 1, 1}}, {"<", {Op::Lt, 2, 2}}, {"<=", {Op::Le, 2, 2}},
        {">", {Op::Gt, 2, 2}}, {">=", {Op::Ge, 2, 2}}, {"==", {Op::Eq, 2, 2}}, {"!=", {Op::Ne, 2, 2}}, {"and", {Op::And, 2, 99}},
        {"or", {Op::Or, 2, 99}}, {"if", {Op::If, 3, 3}}, {"min", {Op::Min, 2, 99}}, {"max", {Op::Max, 2, 99}}, {"abs", {Op::Abs, 1, 1}},
        {"sqrt", {Op::Sqrt, 1, 1}}, {"log", {Op::Log, 1, 1}}, {"exp", {Op::Exp, 1, 1}}};
    if (depth > 200 || nodes_.size() > 5000) throw std::runtime_error("job rule: the formula is too long");
    Node node;
    if (tree.is_number()) {
        node.number = tree.get<double>();
    } else if (tree.is_string()) {
        const std::string name = tree.get<std::string>();
        const auto* end = kNameText + kNames;
        const auto* it = std::find(kNameText, end, name);
        if (it == end) throw std::runtime_error("job rule: unknown name '" + name + "'");
        node.op = Op::Value;
        node.name = static_cast<int>(it - kNameText);
        used_[static_cast<std::size_t>(node.name)] = true;
    } else if (tree.is_array() && !tree.empty() && tree[0].is_string()) {
        const auto it = kinds.find(tree[0].get<std::string>());
        if (it == kinds.end() || tree.size() - 1 < it->second.least || tree.size() - 1 > it->second.most)
            throw std::runtime_error("job rule: cannot read " + tree.dump().substr(0, 80));
        node.op = it->second.op;
        for (std::size_t i = 1; i < tree.size(); ++i) node.args.push_back(add(tree[i], depth + 1));
    } else {
        throw std::runtime_error("job rule: expected a number, a name or a list, not " + tree.dump().substr(0, 80));
    }
    nodes_.push_back(std::move(node));
    return static_cast<int>(nodes_.size()) - 1;
}

double JobRule::eval(int at, const Values& v) const {
    const Node& n = nodes_[static_cast<std::size_t>(at)];
    const auto arg = [&](std::size_t i) { return eval(n.args[i], v); };
    switch (n.op) {
        case Op::Number: return n.number;
        case Op::Value:  return v[static_cast<std::size_t>(n.name)];
        case Op::Add: { const double a = arg(0); return a + arg(1); }
        case Op::Sub: { const double a = arg(0); return a - arg(1); }
        case Op::Mul: { const double a = arg(0); return a * arg(1); }
        case Op::Div: { const double a = arg(0); return divide(a, arg(1)); }
        case Op::Mod: { const double a = arg(0); return modulo(a, arg(1)); }
        case Op::Pow: { const double a = arg(0); return power(a, arg(1)); }
        case Op::Neg: return -arg(0);
        case Op::Not: return arg(0) == 0.0 ? 1.0 : 0.0;
        case Op::Lt: { const double a = arg(0); return a <  arg(1) ? 1.0 : 0.0; }
        case Op::Le: { const double a = arg(0); return a <= arg(1) ? 1.0 : 0.0; }
        case Op::Gt: { const double a = arg(0); return a >  arg(1) ? 1.0 : 0.0; }
        case Op::Ge: { const double a = arg(0); return a >= arg(1) ? 1.0 : 0.0; }
        case Op::Eq: { const double a = arg(0); return a == arg(1) ? 1.0 : 0.0; }
        case Op::Ne: { const double a = arg(0); return a != arg(1) ? 1.0 : 0.0; }
        case Op::And:
            for (std::size_t i = 0; i < n.args.size(); ++i) if (arg(i) == 0.0) return 0.0;
            return 1.0;
        case Op::Or:
            for (std::size_t i = 0; i < n.args.size(); ++i) if (arg(i) != 0.0) return 1.0;
            return 0.0;
        case Op::If: return arg(0) != 0.0 ? arg(1) : arg(2);
        case Op::Min: { double r = arg(0); for (std::size_t i = 1; i < n.args.size(); ++i) { const double x = arg(i); if (x < r) r = x; } return r; }
        case Op::Max: { double r = arg(0); for (std::size_t i = 1; i < n.args.size(); ++i) { const double x = arg(i); if (x > r) r = x; } return r; }
        case Op::Abs:  return std::abs(arg(0));
        case Op::Sqrt: { const double x = arg(0); return std::sqrt(x > 0.0 ? x : 0.0); }
        case Op::Log:  { const double x = arg(0); return std::log(x > 1e-9 ? x : 1e-9); }
        case Op::Exp:  { const double x = arg(0); return std::exp(x < 700.0 ? x : 700.0); }
    }
    return 0.0;
}
