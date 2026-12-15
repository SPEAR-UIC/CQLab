#pragma once

// Signal — a quantity that changes over simulated time in steps: the price of
// electricity, the grid's carbon intensity, the outdoor temperature, a power cap.
//
//   constant   one value for the whole run
//   periodic   values[i] holds for `step` seconds from origin + i*step, and the
//              list repeats for ever (24 hourly values = a daily profile)
//   series     values[i] holds from times[i] until times[i+1]; the first value
//              also holds before times[0], the last one for ever after

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#include "sim_time.h"

class Signal {
public:
    Signal() = default;   // constant 0

    static Signal constant(double value) {
        Signal s;
        s.values_ = {value};
        return s;
    }

    static Signal periodic(std::vector<double> values, SimTime step, SimTime origin = 0) {
        if (values.empty()) throw std::invalid_argument("Signal: no values");
        if (!(step > 0))    throw std::invalid_argument("Signal: step must be positive");
        Signal s;
        if (std::all_of(values.begin(), values.end(), [&](double v) { return v == values.front(); })) {
            s.values_ = {values.front()};
            return s;
        }
        s.kind_   = Kind::Periodic;
        s.values_ = std::move(values);
        s.step_   = step;
        s.origin_ = origin;
        return s;
    }

    static Signal series(std::vector<SimTime> times, std::vector<double> values) {
        if (values.empty() || times.size() != values.size())
            throw std::invalid_argument("Signal: a series needs one time per value");
        for (std::size_t i = 1; i < times.size(); ++i)
            if (!(times[i] > times[i - 1]))
                throw std::invalid_argument("Signal: series times must increase");
        Signal s;
        if (values.size() == 1) {
            s.values_ = std::move(values);
            return s;
        }
        s.kind_   = Kind::Series;
        s.times_  = std::move(times);
        s.values_ = std::move(values);
        return s;
    }

    bool is_constant() const { return kind_ == Kind::Constant; }

    double at(SimTime t) const {
        switch (kind_) {
            case Kind::Constant: return values_.front();
            case Kind::Periodic: return values_[index(step_of(t))];
            case Kind::Series: {
                auto it = std::upper_bound(times_.begin(), times_.end(), t);
                if (it == times_.begin()) return values_.front();
                return values_[static_cast<std::size_t>(it - times_.begin()) - 1];
            }
        }
        return 0.0;
    }

    // As a run sees it whose time 0 is `clock` seconds after Monday, midnight. What repeats within a week
    // follows day and hour. A longer list, such as a heat wave on the sixth day, keeps its days and
    // follows only the hour. A series has times of its own.
    Signal from_clock(SimTime clock) const {
        Signal s = *this;
        if (kind_ == Kind::Periodic)
            s.origin_ -= step_ * static_cast<SimTime>(values_.size()) > 604800.0 ? std::fmod(clock, 86400.0) : clock;
        return s;
    }

    // The first instant after `t` at which the value differs from the one
    // before it; +infinity if it never changes again.
    SimTime next_change(SimTime t) const {
        const SimTime never = std::numeric_limits<SimTime>::infinity();
        if (kind_ == Kind::Constant) return never;
        if (kind_ == Kind::Periodic) {
            const long long k = step_of(t);
            for (long long j = 1; j <= static_cast<long long>(values_.size()); ++j)
                if (values_[index(k + j)] != values_[index(k + j - 1)])
                    return origin_ + static_cast<SimTime>(k + j) * step_;
            return never;
        }
        auto it = std::upper_bound(times_.begin(), times_.end(), t);
        for (std::size_t i = static_cast<std::size_t>(it - times_.begin()); i < times_.size(); ++i)
            if (i > 0 && values_[i] != values_[i - 1]) return times_[i];
        return never;
    }

    // The first instant after `t` at which the value goes up.
    SimTime next_rise(SimTime t) const {
        SimTime at_time = t;
        // A periodic signal repeats, so one full round finds a rise if there is one.
        const std::size_t tries = kind_ == Kind::Periodic ? values_.size() + 1 : times_.size() + 1;
        for (std::size_t i = 0; i < tries; ++i) {
            const double before = at(at_time);
            const SimTime next = next_change(at_time);
            if (!std::isfinite(next)) return next;
            if (at(next) > before) return next;
            at_time = next;
        }
        return std::numeric_limits<SimTime>::infinity();
    }

    // The lowest value during [from, to).
    double min_over(SimTime from, SimTime to) const {
        double low = at(from);
        for (SimTime t = next_change(from); t < to; t = next_change(t)) {
            low = std::min(low, at(t));
            if (low <= min()) break;
        }
        return low;
    }

    double min() const { return *std::min_element(values_.begin(), values_.end()); }
    double max() const { return *std::max_element(values_.begin(), values_.end()); }

    // The best a stretch of `length` seconds can count on: over every start
    // time, the highest value of (lowest value during [start, start + length)).
    double best_window_min(SimTime length) const {
        if (kind_ == Kind::Constant) return values_.front();
        if (!(length > 0)) return max();
        const std::size_t n = values_.size();
        double best = min();
        if (kind_ == Kind::Periodic) {
            const double steps = std::ceil(length / step_);
            if (steps >= static_cast<double>(n)) return best;
            const std::size_t span = static_cast<std::size_t>(steps);
            for (std::size_t i = 0; i < n; ++i) {
                if (values_[i] == values_[(i + n - 1) % n]) continue;   // not a change: no better than the start before
                double low = values_[i];
                for (std::size_t j = 1; j < span && low > best; ++j)
                    low = std::min(low, values_[(i + j) % n]);
                best = std::max(best, low);
            }
            return best;
        }
        for (std::size_t i = 0; i < n; ++i) {
            double low = values_[i];
            for (std::size_t j = i + 1; j < n && times_[j] < times_[i] + length && low > best; ++j)
                low = std::min(low, values_[j]);
            best = std::max(best, low);
        }
        return best;
    }

    // The same steps with every value passed through `f`.
    template <class F>
    Signal mapped(F&& f) const {
        Signal s = *this;
        for (double& v : s.values_) v = f(v);
        if (std::all_of(s.values_.begin(), s.values_.end(),
                        [&](double v) { return v == s.values_.front(); }))
            return constant(s.values_.front());
        return s;
    }

private:
    enum class Kind { Constant, Periodic, Series };

    // Which step of a periodic signal `t` falls in (may be negative).
    long long step_of(SimTime t) const {
        long long k = static_cast<long long>(std::floor((t - origin_) / step_));
        while (origin_ + static_cast<SimTime>(k + 1) * step_ <= t) ++k;   // rounding at a boundary
        while (origin_ + static_cast<SimTime>(k) * step_ > t) --k;
        return k;
    }
    std::size_t index(long long k) const {
        const long long n = static_cast<long long>(values_.size());
        return static_cast<std::size_t>(((k % n) + n) % n);
    }

    Kind                 kind_ = Kind::Constant;
    std::vector<double>  values_{0.0};
    std::vector<SimTime> times_;
    SimTime              step_   = 0;
    SimTime              origin_ = 0;
};
