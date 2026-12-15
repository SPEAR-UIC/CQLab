#include "live_feed.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <thread>

#include "../../placement/placement_recorder.h"

namespace {

constexpr auto kTick  = std::chrono::milliseconds(200);   // flush, heartbeat, control check
constexpr auto kSlice = std::chrono::milliseconds(40);    // longest single sleep

std::string number(double v) {
    std::ostringstream ss;
    ss << std::setprecision(17) << v;
    return ss.str();
}

}  // namespace

LiveFeed::LiveFeed(const std::string& run_dir, double pace, int node_count)
    : control_path_(run_dir + "/live_control"), pace_(std::max(0.0, pace)) {
    std::error_code ec;
    std::filesystem::remove(control_path_, ec);           // a previous run's setting
    file_.open(run_dir + "/live.csv", std::ios::trunc);
    file_ << "time,event,job_id,procs,node_ranges\n";
    row(0, 'N', "", std::to_string(node_count), "");
    pace_row();
    file_.flush();
}

void LiveFeed::row(SimTime time, char event, const std::string& job, const std::string& procs,
                   const std::string& ranges) {
    file_ << std::setprecision(17) << time << ',' << event << ',' << job << ',' << procs << ','
          << ranges << '\n';
}

void LiveFeed::pace_row() {
    row(sim_now_, 'P', "", number(pace_), paused_ ? "paused" : "running");
}

void LiveFeed::queued(SimTime time, int job_id, int procs) {
    row(time, 'Q', std::to_string(job_id), std::to_string(procs), "");
}

void LiveFeed::started(SimTime time, int job_id, const Allocation& allocation) {
    int procs = 0;
    for (const NodeShare& share : allocation) procs += share.res.procs;
    row(time, 'S', std::to_string(job_id), std::to_string(procs), format_node_ranges(allocation));
}

void LiveFeed::released(SimTime time, int job_id) {
    row(time, 'E', std::to_string(job_id), "", "");
}

void LiveFeed::rejected(SimTime time, int job_id) {
    row(time, 'R', std::to_string(job_id), "", "");
}

void LiveFeed::window_opened(SimTime time, int window, const std::string& kind,
                             const std::string& node_ranges) {
    row(time, 'W', std::to_string(window), kind, node_ranges);
}

void LiveFeed::window_closed(SimTime time, int window) {
    row(time, 'V', std::to_string(window), "", "");
}

void LiveFeed::anchor(Clock::time_point now) {
    anchor_wall_ = now;
    anchor_sim_  = sim_now_;
}

// "3600", "max" or "pause" in live_control. Anything else is ignored.
void LiveFeed::read_control() {
    std::ifstream f(control_path_);
    std::string word;
    if (!(f >> word)) return;
    std::transform(word.begin(), word.end(), word.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (word == "pause") {
        if (paused_) return;
        paused_ = true;
    } else if (word == "max") {
        if (!paused_ && pace_ == 0.0) return;
        paused_ = false;
        pace_   = 0.0;
    } else {
        double value = 0.0;
        try { value = std::stod(word); } catch (...) { return; }
        if (!(value >= 0.0)) return;
        if (!paused_ && value == pace_) return;
        paused_ = false;
        pace_   = value;
    }
    pace_row();
}

void LiveFeed::tick(Clock::time_point now) {
    if (now - last_tick_ < kTick) return;
    last_tick_ = now;
    const double before = pace_;
    const bool   was_paused = paused_;
    read_control();
    if (pace_ != before || paused_ != was_paused) anchor(now);
    row(sim_now_, 'H', "", "", "");
    file_.flush();
}

void LiveFeed::wait_until(SimTime time) {
    auto now = Clock::now();
    if (!started_) {
        started_ = true;
        sim_now_ = time;
        anchor(now);
        last_tick_ = now - kTick;
    }
    while (true) {
        tick(now);
        if (time <= sim_now_) return;
        if (paused_) {
            std::this_thread::sleep_for(kSlice);
            now = Clock::now();
            anchor(now);
            continue;
        }
        if (pace_ <= 0.0) break;                                   // as fast as possible
        const double reach = anchor_sim_ +
            pace_ * std::chrono::duration<double>(now - anchor_wall_).count();
        if (reach >= time) break;
        sim_now_ = std::max(sim_now_, static_cast<SimTime>(reach));
        const auto left = std::chrono::duration<double>((time - reach) / pace_);
        file_.flush();
        std::this_thread::sleep_for(std::min<std::chrono::duration<double>>(left, kSlice));
        now = Clock::now();
    }
    sim_now_ = time;
    if (pace_ <= 0.0) anchor(now);     // so a later pace starts from here, not from the past
}

void LiveFeed::finish(SimTime time) {
    sim_now_ = std::max(sim_now_, time);
    row(sim_now_, 'X', "", "", "");
    file_.flush();
}
