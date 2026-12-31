// What the pages do to other programs, and how they ask first and report afterwards.
//
// Every request here is made of processes by reference (id and creation time), taken from the list
// at the moment of the click. What a question names is worked out from the newest sample, and worked
// out again when the question is answered: what has ended meanwhile is left out, and anything the
// question did not warn about is asked about anew. The work itself runs on a worker thread, because
// ending a program that resists takes seconds, and the outcome is shown as a message in the window.
// Call from the UI thread.
#pragma once

#include "core/procdetail.h"
#include "core/process.h"

namespace app {

using tw::u32;
using tw::u64;

struct PageContext;   // views/page_context.h

// ---------------------------------------------------------------- who
struct ActionTarget {
    tw::ProcRef ref;
    std::wstring name;
    bool critical = false;   // Windows cannot run without it
    u64 key = 0;             // ProcRow::key()
};
ActionTarget targetOf(const tw::ProcRow& p);
std::vector<ActionTarget> targetsOf(const std::vector<const tw::ProcRow*>& processes);
std::vector<tw::ProcRef> refsOf(const std::vector<ActionTarget>& targets);
// The targets by name and id for a question, one to a line, critical ones first; when there are
// many, the rest are counted.
std::wstring listedTargets(const std::vector<ActionTarget>& targets);

struct ActionPlan {
    // Newest first, so that a process comes before the one that started it: ending a program may
    // take what it started along, which would then be reported as gone before its turn.
    std::vector<ActionTarget> targets;
    bool includesSelf = false;
    // On the rescue screen: one of them is the copy that will take the user back to their desktop.
    // Without it they are taken back at once.
    bool includesWatcher = false;
    int critical() const;
    // Whoever agreed to this plan was warned about everything that matters in `later`.
    bool covers(const ActionPlan& later) const;
};
// Those of `chosen` that are still running, with everything they started if `wholeTree`. `watcher`: the
// process that will take the user back from the rescue screen (ThisRun::watcherPid); 0: there is none.
ActionPlan planAction(const tw::Snapshot& s, const std::vector<tw::ProcRef>& chosen, bool wholeTree, u32 watcher = 0);

// ---------------------------------------------------------------- what
struct EndRequest {
    std::vector<tw::ProcRef> chosen;
    bool wholeTree = false;
    bool alwaysAsk = false;   // also for a single ordinary program
    // For a page that chose the processes itself: what they are, as the first sentence of the
    // question, and what is left alone, as the last one. May be empty.
    std::wstring what, leftAlone;
    // Called when the ending begins, and when it is over, whatever came of it.
    std::function<void(const std::vector<ActionTarget>&)> started, finished;
};
void requestEnd(const PageContext& cx, EndRequest request);
void requestSuspend(const PageContext& cx, std::vector<tw::ProcRef> chosen);

// The questions these ask, whichever page they are asked from.
struct Question {
    std::wstring title, text, yes;
};
Question endQuestion(const EndRequest& request, const ActionPlan& plan);
Question suspendQuestion(const ActionPlan& plan);

// Does `act` to each target and reports. `act` runs on the worker and returns an error text, or
// nothing; `done` makes the message for success from the number of targets it worked for; `failed`
// begins the message for failure ("Could not resume ").
void actOnEach(const PageContext& cx, std::vector<ActionTarget> targets,
               std::function<std::wstring(const tw::ProcRef&)> act, std::function<std::wstring(int)> done,
               std::wstring failed);

// Asks, then closes a handle in another process; `closed` runs when it has been closed.
void requestCloseHandle(const PageContext& cx, const ActionTarget& owner, const tw::HandleInfo& handle,
                        const std::wstring& name, std::function<void()> closed);

// The window of another program (see tw::action::window): done on a worker, and reported when it
// did not work.
using tw::action::WindowAction;
void requestWindowAction(const PageContext& cx, HWND window, const tw::ProcRef& owner, WindowAction what);

}   // namespace app
