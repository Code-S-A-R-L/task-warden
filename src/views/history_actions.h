// What the History page can do about the processes and programs it shows. Each action is given the
// record it is about, not a row: the lists are made anew while a menu or a question is open.
#pragma once

#include "core/history.h"
#include "core/process.h"

namespace app {

struct PageContext;   // views/page_context.h

void openLocation(const PageContext& cx, const std::wstring& path);

// The recorded process is still there, as far as the latest sample shows.
bool isStillRunning(const PageContext& cx, const tw::ProcRecord& r);
// Shows it in the process list - or says that it has exited, should it have by now.
void goToRecorded(const PageContext& cx, const tw::ProcRecord& r);

// Asks, then switches off the service, task or startup entry that starts `program`. `origin` is what
// the record with the number `record` says; what is really switched off, if anything, is worked out
// again from what is registered with Windows at that moment (see tw::disableOriginEntry).
void disableOrigin(const PageContext& cx, const tw::ProcOrigin& origin, tw::u64 record, const std::wstring& program,
                   const std::shared_ptr<bool>& alive);

// What "End the tree" would end of the processes a record says were running.
struct EndTreePlan {
    std::vector<tw::ProcRef> targets;
    // one that Windows cannot do without, and that is therefore left alone; empty: none
    std::wstring critical;
};
// Only processes that are still the ones recorded, never `self` (this program), and never one that
// Windows cannot do without.
EndTreePlan planEndTree(const tw::Snapshot& s, const std::vector<tw::RunningProc>& tree, tw::u32 self);
// Asks, then ends what is still running of a mother's latest run: itself and everything it started.
void endTree(const PageContext& cx, const tw::MotherGroup& g);

}   // namespace app
