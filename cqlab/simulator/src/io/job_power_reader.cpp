#include "job_power_reader.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace {

std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream ss(line);
    std::string cell;
    while (std::getline(ss, cell, ',')) {
        while (!cell.empty() && (cell.back() == '\r' || cell.back() == ' ')) cell.pop_back();
        cells.push_back(cell);
    }
    return cells;
}

}  // namespace

std::unordered_map<int, double> read_job_power(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open())
        throw std::runtime_error("job_power_path: cannot open " + path);

    std::string line;
    std::getline(f, line);
    const std::vector<std::string> header = split_csv(line);
    int id_col = -1, watts_col = -1;
    for (std::size_t i = 0; i < header.size(); ++i) {
        if (header[i] == "job_id")  id_col = static_cast<int>(i);
        if (header[i] == "power_w") watts_col = static_cast<int>(i);
    }
    if (id_col < 0 || watts_col < 0)
        throw std::runtime_error("job_power_path: " + path + " needs the columns job_id and power_w");

    std::unordered_map<int, double> watts;
    const std::size_t need = static_cast<std::size_t>(std::max(id_col, watts_col)) + 1;
    while (std::getline(f, line)) {
        const std::vector<std::string> cells = split_csv(line);
        if (cells.size() < need) continue;
        try {
            const double w = std::stod(cells[static_cast<std::size_t>(watts_col)]);
            if (w >= 0) watts[std::stoi(cells[static_cast<std::size_t>(id_col)])] = w;
        } catch (const std::exception&) {
            continue;   // a malformed row is skipped, as the SWF reader skips its own
        }
    }
    return watts;
}

std::string configured_job_power_path(const nlohmann::json& cfg, const std::string& config_path) {
    if (!cfg.contains("job_power_path")) return {};
    std::string path = cfg.at("job_power_path").get<std::string>();
    if (!path.empty() && !std::filesystem::exists(path) && !config_path.empty()) {
        const auto beside = std::filesystem::path(config_path).parent_path() / path;
        if (std::filesystem::exists(beside)) path = beside.string();
    }
    return path;
}

std::size_t apply_job_power(const std::string& path, std::vector<SimJob>& jobs) {
    if (path.empty()) return 0;
    const std::unordered_map<int, double> watts = read_job_power(path);
    std::size_t matched = 0;
    for (SimJob& job : jobs) {
        const auto it = watts.find(job.id);
        if (it == watts.end()) continue;
        job.power_watts = it->second;
        ++matched;
    }
    return matched;
}
