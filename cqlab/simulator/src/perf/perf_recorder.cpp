#include "perf_recorder.h"

#include <algorithm>
#include <iomanip>
#include <numeric>

void PerfRecorder::open(const std::string& jobs_path, const std::string& conditions_path) {
    jobs_.open(jobs_path, std::ios::trunc);
    jobs_ << "job_id,start,end,nodes,groups,nominal_run,run,stretch,comm_frac,net_gbs,cross_share,"
             "comm_stretch,compute_stretch,max_temp_c,work_done,timed_out,io_frac,io_gbs,io_stretch\n";
    conditions_.open(conditions_path, std::ios::trunc);
    conditions_ << "time,uplink_max,uplink_mean,saturated_groups,stretch_mean,hottest_c,"
                   "throttled_nodes,system_speed,file_system_load\n";
}

void PerfRecorder::on_finished(const JobPerfRecord& r, const SimJob& job) {
    ++summary_.jobs;
    summary_.timed_out += r.timed_out ? 1 : 0;
    stretches_.push_back(r.stretch());
    compute_sum_ += r.compute_stretch;
    if (r.cross_share > 0 && job.comm_frac > 0) {
        comm_sum_ += r.comm_stretch;
        ++comm_jobs_;
    }
    if (job.io_frac > 0) {
        io_sum_ += r.io_stretch;
        ++io_jobs_;
    }
    if (job.net_gbs > 0 && r.nodes > 1) {
        cross_sum_ += r.cross_share;
        ++traffic_jobs_;
    }
    summary_.node_hours_nominal += r.nominal * r.done * r.nodes / 3600.0;
    summary_.node_hours         += r.run() * r.nodes / 3600.0;
    jobs_ << r.job_id << "," << std::setprecision(17) << r.start << "," << r.end << "," << r.nodes << ","
          << r.groups << "," << std::setprecision(8) << r.nominal << "," << r.run() << "," << r.stretch() << ","
          << job.comm_frac << "," << job.net_gbs << "," << r.cross_share << "," << r.comm_stretch << ","
          << r.compute_stretch << "," << r.max_temp_c << "," << r.done << "," << (r.timed_out ? 1 : 0) << ","
          << job.io_frac << "," << job.io_gbs << "," << r.io_stretch << "\n";
}

void PerfRecorder::flush_interval(SimTime until) {
    const double dt = static_cast<double>(until - since_);
    if (!have_ || dt <= 0) return;   // only the last state of an instant counts
    observed_   += dt;
    uplink_sum_ += dt * now_.uplink_mean;
    if (now_.saturated_groups > 0) saturated_ += dt;
    files_sum_ += dt * now_.file_system_load;
    if (now_.file_system_load > 1.0 + 1e-9) files_over_ += dt;
    summary_.throttled_node_hours += dt * now_.throttled_nodes / 3600.0;
    conditions_ << std::setprecision(17) << since_ << "," << std::setprecision(6) << now_.uplink_max << ","
                << now_.uplink_mean << "," << now_.saturated_groups << "," << now_.stretch_mean << ","
                << now_.hottest_c << "," << now_.throttled_nodes << "," << now_.system_speed << ","
                << now_.file_system_load << "\n";
}

void PerfRecorder::on_change(SimTime time, const PerfState& state) {
    if (!have_ || time > since_) {
        flush_interval(time);
        since_ = time;
    }
    now_  = state.conditions(time);
    have_ = true;
    if (state.config().thermal) summary_.hottest_c = std::max(summary_.hottest_c, now_.hottest_c);
}

void PerfRecorder::finish(SimTime end) {
    flush_interval(end);
    since_ = end;
    if (summary_.jobs > 0) {
        const double jobs = static_cast<double>(summary_.jobs);
        std::sort(stretches_.begin(), stretches_.end());
        summary_.stretch_mean = std::accumulate(stretches_.begin(), stretches_.end(), 0.0) / jobs;
        summary_.stretch_p95  = stretches_[static_cast<std::size_t>(0.95 * (jobs - 1) + 0.5)];
        summary_.stretch_max  = stretches_.back();
        summary_.compute_stretch_mean = compute_sum_ / jobs;
    }
    if (comm_jobs_ > 0)    summary_.comm_stretch_mean = comm_sum_ / static_cast<double>(comm_jobs_);
    if (io_jobs_ > 0)      summary_.io_stretch_mean   = io_sum_ / static_cast<double>(io_jobs_);
    if (traffic_jobs_ > 0) summary_.cross_share_mean  = cross_sum_ / static_cast<double>(traffic_jobs_);
    if (observed_ > 0) {
        summary_.uplink_mean     = uplink_sum_ / observed_;
        summary_.saturated_share = saturated_ / observed_;
        summary_.file_system_mean = files_sum_ / observed_;
        summary_.file_system_over = files_over_ / observed_;
    }
    jobs_.flush();
    conditions_.flush();
}
