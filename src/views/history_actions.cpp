#include "views/history_actions.h"

#include "ui/controls.h"
#include "ui/widget_window.h"
#include "views/events_owner.h"
#include "views/page_context.h"
#include "views/proc_actions.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

void openLocation(const PageContext& cx, const std::wstring& path) {
    if (!path.empty()) cx.host.shellAction([path] { return openFileLocation(path); });
}

bool isStillRunning(const PageContext& cx, const ProcRecord& r) {
    const auto& snap = cx.samples.latest();
    return !r.isEnded() && snap && stillRunning(*snap, r.pid, r.start, r.name);
}

void goToRecorded(const PageContext& cx, const ProcRecord& r) {
    if (isStillRunning(cx, r))
        cx.host.goToProcess(r.pid);
    else
        cx.host.say(r.name + L" has exited", true);
}

// ================================================================ switching off what starts it
void disableOrigin(const PageContext& cx, const ProcOrigin& origin, u64 record, const std::wstring& program,
                   const std::shared_ptr<bool>& alive) {
    const std::wstring entry = originEntryText(origin);
    if (entry.empty()) {
        cx.host.say(L"What starts " + program + L" is not an entry that can be switched off", true);
        return;
    }
    if (const std::wstring refusal = originEntryRefusal(origin); !refusal.empty()) {
        cx.host.say(refusal, true);
        return;
    }
    std::wstring text = L"This disables " + entry + L", which starts " + program + L".\n\n";
    switch (origin.target.kind) {
        case OriginEntry::Kind::Service:
            text += L"The service is set to Disabled, not stopped. Programs that rely on it may stop working. The "
                    L"Services page sets it back.";
            break;
        case OriginEntry::Kind::Task:
            text += L"The scheduled task is disabled, not deleted. Task Scheduler turns it back on.";
            break;
        default: text += L"The startup entry is disabled, not deleted. The Startup page turns it back on."; break;
    }
    showConfirm(cx.host.window(), L"Disable what starts it?", text, L"Disable", true, [&cx, record, entry, alive] {
        cx.work.run(
            alive,
            [record, &history = cx.history] {
                // The record as the history has it now: more may have become known about it since it was shown.
                const ProcessHistory::Shared r = history.record(record);
                return r ? disableOriginEntry(*r)
                         : EntryOutcome{EntryVerdict::NoEntry, L"its record is not in the history any more."};
            },
            [&cx, entry](EntryOutcome* outcome) {
                if (outcome && outcome->verdict == EntryVerdict::Allowed) {
                    cx.host.say(L"Disabled " + entry);
                    return;
                }
                std::wstring said =
                    L"Could not disable " + entry + L": " + (outcome ? outcome->message : std::wstring(kNoMeans));
                if (outcome && outcome->verdict == EntryVerdict::AccessDenied && !cx.run.elevated)
                    said += L"  Restart as administrator to change it.";
                cx.host.say(said, true);
            });
    });
}

// ================================================================ ending a tree
EndTreePlan planEndTree(const Snapshot& s, const std::vector<RunningProc>& tree, u32 self) {
    EndTreePlan plan;
    for (const RunningProc& p : tree) {
        if (p.pid == self) continue;
        const ProcRow* row = stillRunning(s, p.pid, p.start, p.name);
        if (!row) continue;
        if (row->flags & PF_Critical)
            plan.critical = row->id->name;
        else
            plan.targets.push_back(row->ref());
    }
    return plan;
}

void endTree(const PageContext& cx, const MotherGroup& g) {
    const auto& snap = cx.samples.latest();
    if (!snap) return;
    EndTreePlan plan = planEndTree(*snap, g.runningTree, GetCurrentProcessId());
    if (plan.targets.empty()) {
        if (plan.critical.empty())
            cx.host.say(L"Nothing of " + g.name + L" is running any more");
        else
            cx.host.say(plan.critical + L" is critical to Windows and is left alone; nothing else of " + g.name +
                            L" is running",
                        true);
        return;
    }
    EndRequest request;
    request.chosen = std::move(plan.targets);
    request.alwaysAsk = true;
    request.what = L"What " + g.name + L" started and is still running will be ended.";
    if (!plan.critical.empty()) request.leftAlone = plan.critical + L" is critical to Windows and is left alone.";
    requestEnd(cx, std::move(request));
}

}   // namespace app
