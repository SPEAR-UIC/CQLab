#pragma once

// EndTimes — when each running job will end, where that moves.
//
// Whenever conditions change (a link fills, the file system gets busy) many jobs get a
// new end. Here each job has one place in a heap, and its event moves within it. A plain
// event queue would keep every end a job ever had until its time came: on a large
// machine most of the queue was then such leftovers.
//
// The order is Event's own, serial numbers included.

#include <unordered_map>
#include <utility>
#include <vector>

#include "event.h"

class EndTimes {
public:
    bool empty() const { return heap_.empty(); }
    std::size_t size() const { return heap_.size(); }
    const Event& top() const { return heap_.front(); }
    const std::vector<Event>& all() const { return heap_; }

    // The job's end, new or moved.
    void set(const Event& e) {
        const auto [it, fresh] = at_.try_emplace(e.job_id, heap_.size());
        if (fresh) {
            heap_.push_back(e);
            up(heap_.size() - 1);
            return;
        }
        const std::size_t i = it->second;
        const bool later = e > heap_[i];
        heap_[i] = e;
        later ? down(i) : up(i);
    }

    void erase(int job_id) {
        const auto it = at_.find(job_id);
        if (it == at_.end()) return;
        const std::size_t i = it->second, last = heap_.size() - 1;
        at_.erase(it);
        if (i != last) {
            const bool later = heap_[last] > heap_[i];
            place(i, std::move(heap_[last]));
            heap_.pop_back();
            later ? down(i) : up(i);
        } else {
            heap_.pop_back();
        }
    }

private:
    void place(std::size_t i, Event e) {
        at_[e.job_id] = i;
        heap_[i] = std::move(e);
    }
    void up(std::size_t i) {
        Event e = heap_[i];
        while (i > 0) {
            const std::size_t parent = (i - 1) / 2;
            if (!(heap_[parent] > e)) break;
            place(i, heap_[parent]);
            i = parent;
        }
        place(i, std::move(e));
    }
    void down(std::size_t i) {
        Event e = heap_[i];
        for (;;) {
            std::size_t child = 2 * i + 1;
            if (child >= heap_.size()) break;
            if (child + 1 < heap_.size() && heap_[child] > heap_[child + 1]) ++child;
            if (!(e > heap_[child])) break;
            place(i, heap_[child]);
            i = child;
        }
        place(i, std::move(e));
    }

    std::vector<Event> heap_;
    std::unordered_map<int, std::size_t> at_;      // job -> its place in the heap
};
