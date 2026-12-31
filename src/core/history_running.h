// Is a process that runs now the one a record or an event is about, and what would ending a recorded
// tree end? Windows gives the id of a process that has ended to a new one, so an id alone answers
// neither. Rules only: ending is action::terminateAll (core/process_actions.h).
#pragma once

#include "core/history_analysis.h"
#include "core/process.h"

namespace tw::hist {

// The name a kernel event carries can be cut off after 14 characters. Such a name stands for every
// name that begins with it.
bool sameProgramName(std::wstring_view recorded, std::wstring_view live);

// The process that has this id in the sample, if it already had it at `time` (FILETIME). Null
// otherwise: whoever had the id at that time has gone.
const ProcRow* ownerAt(const Snapshot& s, u32 pid, u64 time);

// The process that has this id in the sample, if it is the one that was recorded as started at
// `start` (see sameStart) under that name (an empty name is not compared).
const ProcRow* stillRunning(const Snapshot& s, u32 pid, u64 start, std::wstring_view name);

// What "End the tree" would end of the processes a record says were running (MotherGroup::runningTree).
struct EndTreePlan {
    struct Target {
        ProcRef ref;
        std::wstring name;
    };
    std::vector<Target> targets;   // the ones started last first, so that no parent can start them again
    // one that Windows cannot do without, and that is therefore left alone; empty: none
    std::wstring critical;
};
// Only processes that are still the ones recorded, never `self` (this program), and never one that
// Windows cannot do without.
EndTreePlan planEndTree(const Snapshot& s, const std::vector<RunningProc>& tree, u32 self);

}   // namespace tw::hist
