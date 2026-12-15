#pragma once

// NodeWindow — a stretch of time during which a set of nodes is special:
//
//   Failure      the nodes go down without warning at `start` and come back at
//                `end`. Jobs running on them are requeued.
//   Maintenance  like a failure, but announced at `notice`: from then on no job
//                is placed on those nodes if it would still be running at
//                `start`. Whatever is left on them at `start` is requeued.
//   Reservation  the nodes stay up but are set aside from `start` to `end` for
//                the jobs of one queue; those jobs run nowhere else. Other jobs
//                are kept off as for maintenance.
//
// Windows need a described system (Simulator::set_placement). The legacy
// whole-machine MaintenanceWindow is separate and unchanged.

#include <string>
#include <vector>

#include "sim_time.h"

struct NodeWindow {
    enum class Kind { Failure, Maintenance, Reservation };

    std::string      name;
    Kind             kind   = Kind::Failure;
    SimTime          notice = 0;   // when the scheduler learns of it (a failure: at start)
    SimTime          start  = 0;
    SimTime          end    = 0;
    std::vector<int> nodes;        // node ids, ascending, no repeats
    int              queue  = -1;  // Reservation: index of the queue that may use it

    bool takes_nodes_down() const { return kind != Kind::Reservation; }
};

inline const char* node_window_kind_name(NodeWindow::Kind k) {
    switch (k) {
        case NodeWindow::Kind::Failure:     return "failure";
        case NodeWindow::Kind::Maintenance: return "maintenance";
        case NodeWindow::Kind::Reservation: return "reservation";
    }
    return "unknown";
}
