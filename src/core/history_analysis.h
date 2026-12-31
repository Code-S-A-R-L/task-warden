// What a list of process records says: who started whom, and which programs keep setting others going.
#pragma once

#include "core/history_record.h"

namespace tw {

// One step up the chain of who started whom.
struct AncestryStep {
    ProcRecord rec;                      // for an ancestor nothing was recorded about, only pid and start are set
    bool recorded = true;                // false: the history has no record of this ancestor
    bool goneBeforeChildEnded = false;   // it had certainly exited while the process below it still ran
};

// A process that was running when looked at. The start time goes with the id so that whoever acts
// on it later can make sure the id still belongs to the same process.
struct RunningProc {
    u32 pid = 0;
    u64 start = 0;
    std::wstring name;
};

// A program that keeps setting others going: one that starts, launches children and exits, or one
// that stays and keeps launching short-lived children.
struct MotherGroup {
    std::wstring name, path;
    bool exits = true;   // false: it stays running and launches short-lived children
    u32 runs = 0;        // how often it ran (exits) / how many short-lived children it launched (stays)
    u64 firstSeen = 0, lastSeen = 0;
    double typicalLifeSeconds = 0;
    std::vector<std::pair<std::wstring, u32>> children;   // what it started, and how many times
    ProcOrigin restartedBy;      // what would start it again: the nearest startup entry, task or service up the chain
    u64 restartedById = 0;       // the record that origin belongs to: what disableOriginEntry is to be given
    std::wstring restartChain;   // "taskhostw.exe > cmd.exe > this", for showing how it gets there
    u64 latestId = 0;            // its most recent run
    std::vector<RunningProc> runningTree;   // it and what it started, as far as still running (for "end the tree")
};

std::vector<AncestryStep> historyAncestry(const std::vector<ProcRecord>& records, u64 id);
std::vector<MotherGroup> historyMothers(const std::vector<ProcRecord>& records, u64 now);
std::vector<MotherGroup> historyMothers(const std::vector<std::shared_ptr<const ProcRecord>>& records, u64 now);

namespace hist {
// The chain upwards from `first` (may be null). `find` returns the record with a given id, or null.
std::vector<AncestryStep> ancestryFrom(const ProcRecord* first, const std::function<const ProcRecord*(u64)>& find);
}   // namespace hist

}   // namespace tw
