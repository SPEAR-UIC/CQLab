#include "objectives.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>

using json = nlohmann::json;

namespace {

// How a swept value shows in a tag and in "sweep_params". A value that is not
// a plain number or word (a cap rule, a list) is named by its place: opt1, opt2...
std::string value_text(const json& v, std::size_t index) {
    if (v.is_null()) return "none";
    if (v.is_structured()) return "opt" + std::to_string(index + 1);
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_number_integer() || v.is_number_unsigned()) return std::to_string(v.get<long long>());
    if (v.is_number()) {
        const double d = v.get<double>();
        char buf[40];
        if (d == std::floor(d) && std::fabs(d) < 1e15) std::snprintf(buf, sizeof buf, "%.0f", d);
        else                                           std::snprintf(buf, sizeof buf, "%g", d);
        return buf;
    }
    return v.dump();
}

// A tag is a folder name: keep it to plain characters.
std::string tag_text(const std::string& s) {
    std::string out;
    for (char c : s) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           c == '.' || c == '-';
        out += plain ? c : '-';
    }
    return out;
}

void set_key(json& entry, const std::string& key, const json& value) {
    json* at = &entry;
    std::size_t from = 0;
    while (true) {
        const std::size_t dot = key.find('.', from);
        const std::string part = key.substr(from, dot == std::string::npos ? std::string::npos : dot - from);
        if (dot == std::string::npos) {
            (*at)[part] = value;
            return;
        }
        if (!at->contains(part) || !(*at)[part].is_object()) (*at)[part] = json::object();
        at = &(*at)[part];
        from = dot + 1;
    }
}

}  // namespace

std::vector<json> expand_driver_sweeps(const json& drivers) {
    std::vector<json> out;
    for (const json& d : drivers) {
        if (!d.is_object() || !d.contains("sweep")) {
            out.push_back(d);
            continue;
        }
        const json& sweep = d["sweep"];
        if (!sweep.is_object() || sweep.empty())
            throw std::runtime_error("sweep: expected an object of { key: [values] }");
        std::vector<std::string> keys;
        std::vector<json>        lists;
        for (auto it = sweep.begin(); it != sweep.end(); ++it) {
            if (!it.value().is_array() || it.value().empty())
                throw std::runtime_error("sweep: '" + it.key() + "' needs a non-empty list of values");
            keys.push_back(it.key());
            lists.push_back(it.value());
        }
        json base = d;
        base.erase("sweep");
        const std::string base_tag = d.value("tag", d.value("type", std::string("driver")));

        std::vector<std::size_t> at(keys.size(), 0);
        while (true) {
            json entry = base;
            std::string tag = base_tag + "__", params;
            for (std::size_t k = 0; k < keys.size(); ++k) {
                const json& v = lists[k][at[k]];
                set_key(entry, keys[k], v);
                const std::string text = tag_text(value_text(v, at[k]));
                tag    += (k ? "_" : "") + text;
                params += (k ? ";" : "") + keys[k] + "=" + text;
            }
            entry["tag"]          = tag;
            entry["sweep_params"] = params;
            out.push_back(std::move(entry));

            std::size_t k = keys.size();
            while (k > 0 && ++at[k - 1] == lists[k - 1].size()) at[--k] = 0;
            if (k == 0) break;
        }
    }
    return out;
}

bool metric_is_maximized(const std::string& metric) {
    return metric == "utilization" || metric == "fairness_jain" || metric == "jobs_completed";
}

std::vector<Objective> parse_objectives(const json& list) {
    std::vector<Objective> out;
    if (!list.is_array()) throw std::runtime_error("objectives: expected a list");
    for (const json& item : list) {
        Objective o;
        if (item.is_string()) {
            std::string s = item.get<std::string>();
            if (s.rfind("max:", 0) == 0)      { o.metric = s.substr(4); o.maximize = true; }
            else if (s.rfind("min:", 0) == 0) { o.metric = s.substr(4); o.maximize = false; }
            else                              { o.metric = s; o.maximize = metric_is_maximized(s); }
        } else if (item.is_object() && item.contains("metric")) {
            o.metric = item["metric"].get<std::string>();
            const std::string goal = item.value("goal", std::string(metric_is_maximized(o.metric) ? "max" : "min"));
            if (goal != "min" && goal != "max")
                throw std::runtime_error("objectives: 'goal' must be \"min\" or \"max\"");
            o.maximize = goal == "max";
        } else {
            throw std::runtime_error("objectives: each entry is a metric name or { \"metric\", \"goal\" }");
        }
        out.push_back(std::move(o));
    }
    if (out.empty()) throw std::runtime_error("objectives: the list is empty");
    return out;
}

std::vector<int> pareto_ranks(const std::vector<std::vector<double>>& values,
                              const std::vector<Objective>& objectives) {
    const std::size_t n = values.size();
    const auto dominates = [&](std::size_t a, std::size_t b) {
        bool better = false;
        for (std::size_t k = 0; k < objectives.size(); ++k) {
            const double va = objectives[k].maximize ? -values[a][k] : values[a][k];
            const double vb = objectives[k].maximize ? -values[b][k] : values[b][k];
            if (va > vb) return false;
            if (va < vb) better = true;
        }
        return better;
    };
    std::vector<int> rank(n, 0);
    std::size_t left = n;
    for (int level = 1; left > 0; ++level) {
        std::vector<std::size_t> front;
        for (std::size_t i = 0; i < n; ++i) {
            if (rank[i] != 0) continue;
            bool dominated = false;
            for (std::size_t j = 0; j < n && !dominated; ++j)
                dominated = j != i && rank[j] == 0 && dominates(j, i);
            if (!dominated) front.push_back(i);
        }
        for (std::size_t i : front) rank[i] = level;
        left -= front.size();
    }
    return rank;
}
