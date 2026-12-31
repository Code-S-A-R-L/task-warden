#include "views/proc_actions.h"

#include <iterator>

#include "ui/controls.h"
#include "ui/widget_window.h"
#include "views/page_context.h"
#include "views/proc_info.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr size_t kNamesInQuestion = 8;   // more than that are counted, not listed
constexpr size_t kLongestQuoted = 400;   // of a text another program chose, in a question

std::wstring named(const ActionTarget& t) {
    return format(L"%s (PID %u)", t.name.c_str(), t.ref.pid);
}

const wchar_t kAllGone[] = L"That has already exited";

}   // namespace

// ================================================================ who
ActionTarget targetOf(const ProcRow& p) {
    return ActionTarget{p.ref(), p.id->name, (p.flags & PF_Critical) != 0, p.key()};
}

std::vector<ActionTarget> targetsOf(const std::vector<const ProcRow*>& processes) {
    std::vector<ActionTarget> targets;
    targets.reserve(processes.size());
    for (const ProcRow* p : processes)
        targets.push_back(targetOf(*p));
    return targets;
}

std::vector<ProcRef> refsOf(const std::vector<ActionTarget>& targets) {
    std::vector<ProcRef> refs;
    refs.reserve(targets.size());
    for (const ActionTarget& t : targets)
        refs.push_back(t.ref);
    return refs;
}

int ActionPlan::critical() const {
    return (int)std::count_if(targets.begin(), targets.end(), [](const ActionTarget& t) { return t.critical; });
}

bool ActionPlan::covers(const ActionPlan& later) const {
    if ((later.includesSelf && !includesSelf) || (later.includesWatcher && !includesWatcher)) return false;
    return std::all_of(later.targets.begin(), later.targets.end(), [&](const ActionTarget& t) {
        return !t.critical || std::any_of(targets.begin(), targets.end(), [&](const ActionTarget& known) {
            return known.critical && known.ref.pid == t.ref.pid && known.ref.created == t.ref.created;
        });
    });
}

ActionPlan planAction(const Snapshot& s, const std::vector<ProcRef>& chosen, bool wholeTree, u32 watcher) {
    std::vector<const ProcRow*> processes;
    for (const ProcRef& ref : chosen)
        if (const ProcRow* p = findProcess(s, ref)) processes.push_back(p);
    if (wholeTree) processes = withDescendants(s, processes);
    std::stable_sort(processes.begin(), processes.end(),
                     [](const ProcRow* a, const ProcRow* b) { return a->id->createTime > b->id->createTime; });
    ActionPlan plan;
    for (const ProcRow* p : processes) {
        plan.targets.push_back(targetOf(*p));
        if (p->pid() == GetCurrentProcessId()) plan.includesSelf = true;
        if (watcher && p->pid() == watcher) plan.includesWatcher = true;
    }
    return plan;
}

// ================================================================ the questions
std::wstring listedTargets(const std::vector<ActionTarget>& targets) {
    std::wstring out;
    size_t shown = 0;
    for (const bool critical : {true, false}) {
        for (auto t = targets.rbegin(); t != targets.rend() && shown < kNamesInQuestion; ++t) {   // (oldest first)
            if (t->critical != critical) continue;
            out += L"\n    " + named(*t) + (critical ? L"  \u2014  critical to Windows" : L"");
            ++shown;
        }
    }
    if (targets.size() > shown) out += format(L"\n    \u2026 and %zu more", targets.size() - shown);
    return out;
}

Question endQuestion(const EndRequest& request, const ActionPlan& plan) {
    constexpr const wchar_t* kCrash =
        L"will crash or shut down the system immediately and unsaved work in every app will be lost.";
    constexpr const wchar_t* kWatcher =
        L"the copy of Task Warden that brings you back to your desktop. Ending it ends the rescue screen.";
    const size_t count = plan.targets.size();
    const int critical = plan.critical();
    Question q;
    if (count == 1) {
        const ActionTarget& t = plan.targets[0];
        if (critical)
            q = {L"End a system process?", named(t) + L" is critical to Windows. Ending it " + kCrash,
                 L"End it anyway"};
        else if (plan.includesWatcher)
            q = {L"End the rescue screen?", named(t) + L" is " + kWatcher, L"End process"};
        else if (request.what.empty())
            q = {L"End this process?", named(t) + L" will be ended and any unsaved data in it will be lost.",
                 L"End process"};
        else
            q = {L"End this process?",
                 request.what + L" Unsaved data in it will be lost." + listedTargets(plan.targets), L"End process"};
    } else {
        q.title = format(L"End %zu processes?", count);
        q.yes = format(L"End %zu processes", count);
        if (!request.what.empty())
            q.text = request.what + L" Unsaved data in these processes will be lost.";
        else if (request.wholeTree)
            q.text = L"The selected process and everything it started will be ended. Unsaved data will be lost.";
        else
            q.text = L"Unsaved data in these processes will be lost.";
        if (critical) {
            q.title = L"End system processes?";
            q.yes = format(L"End all %zu anyway", count);
            q.text = format(L"%d of these %zu processes %s critical to Windows. Ending %s ", critical, count,
                            critical == 1 ? L"is" : L"are", critical == 1 ? L"it" : L"them") +
                     kCrash;
        }
        if (plan.includesSelf)
            q.text += L" Task Warden itself is among them: it is ended last, and this window closes.";
        if (plan.includesWatcher) q.text += std::wstring(L" Among them is ") + kWatcher;
        q.text += listedTargets(plan.targets);
    }
    if (!request.leftAlone.empty()) q.text += L"\n\n" + request.leftAlone;
    return q;
}

Question suspendQuestion(const ActionPlan& plan) {
    std::vector<ActionTarget> critical;
    std::copy_if(plan.targets.begin(), plan.targets.end(), std::back_inserter(critical),
                 [](const ActionTarget& t) { return t.critical; });
    const bool one = critical.size() == 1;
    Question q;
    q.title = one ? L"Suspend a system process?" : L"Suspend system processes?";
    q.yes = plan.targets.size() == 1 ? std::wstring(L"Suspend it anyway")
                                     : format(L"Suspend all %zu anyway", plan.targets.size());
    q.text = std::wstring(L"Windows cannot run without ") + (one ? L"this process" : L"these processes") + L". While " +
             (one ? L"it is" : L"they are") +
             L" suspended, Windows may stop responding, including the keyboard and this window." +
             listedTargets(critical);
    return q;
}

// ================================================================ ending
namespace {

// Whether a plan may take Windows down: only if it has critical processes in it, which means that the
// user was asked about them. One that has become critical since is refused.
action::IfCritical allowed(const ActionPlan& plan) {
    return plan.critical() ? action::IfCritical::GoAhead : action::IfCritical::Refuse;
}

void end(const PageContext& cx, const EndRequest& request, const ActionPlan& plan) {
    struct Outcome {
        int ended = 0;
        std::vector<ActionResult> results;   // one per target
    };
    const std::vector<ActionTarget>& targets = plan.targets;
    cx.work.run(
        [refs = refsOf(targets), critical = allowed(plan)] {
            Outcome o;
            // Several at once are frozen first and then ended, so that programs which restart each
            // other (or keep spawning) get no chance to.
            o.ended = action::terminateAll(refs, critical, &o.results);
            return o;
        },
        [&cx, targets, finished = request.finished](Outcome* o) {
            cx.samples.refreshNow();
            if (!o) {
                cx.host.say(std::wstring(L"Could not end anything: ") + kNoMeans, true);
            } else {
                // (One that went by itself before its turn is not a failure: it is what was wanted.)
                const auto error = std::find_if(o->results.begin(), o->results.end(), [](const ActionResult& r) {
                    return !r.ok() && r.failure != ActionFailure::Gone;
                });
                if (error != o->results.end()) {
                    const std::wstring failure =
                        targets[(size_t)(error - o->results.begin())].name + L": " + error->text;
                    cx.host.say(o->ended ? format(L"Ended %d, but could not end ", o->ended) + failure
                                         : L"Could not end " + failure,
                                true);
                } else if (!o->ended) {
                    cx.host.say(kAllGone, true);
                } else if (targets.size() == 1) {
                    cx.host.say(L"Ended " + named(targets[0]));
                } else if (o->ended == 1) {
                    cx.host.say(L"Ended 1 process; the others had already exited");
                } else {
                    cx.host.say(format(L"Ended %d processes", o->ended));
                }
            }
            if (finished) finished(targets);
        });
    if (request.started) request.started(targets);   // (`finished` comes from the message loop, never before this)
}

// `agreed`: what the user has said yes to; null when nothing has been asked yet.
void decideEnd(const PageContext& cx, const EndRequest& request, const ActionPlan* agreed) {
    const auto snap = cx.samples.latest();
    if (!snap) return;
    const ActionPlan plan = planAction(*snap, request.chosen, request.wholeTree, cx.run.watcherPid);
    if (plan.targets.empty()) {
        cx.host.say(kAllGone, true);
        return;
    }
    const bool several = plan.targets.size() > 1 && (cx.options.confirmEndTask || plan.includesSelf);
    if ((request.alwaysAsk || several || plan.critical() || plan.includesWatcher) &&
        !(agreed && agreed->covers(plan))) {
        const Question q = endQuestion(request, plan);
        showConfirm(cx.host.window(), q.title, q.text, q.yes, plan.critical() ? ui::Care::Grave : ui::Care::Danger,
                    [&cx, request, plan] { decideEnd(cx, request, &plan); });
        return;
    }
    end(cx, request, plan);
}

void decideSuspend(const PageContext& cx, const std::vector<ProcRef>& chosen, const ActionPlan* agreed) {
    const auto snap = cx.samples.latest();
    if (!snap) return;
    const ActionPlan plan = planAction(*snap, chosen, false, cx.run.watcherPid);
    if (plan.targets.empty()) {
        cx.host.say(kAllGone, true);
        return;
    }
    if (plan.critical() && !(agreed && agreed->covers(plan))) {
        const Question q = suspendQuestion(plan);
        showConfirm(cx.host.window(), q.title, q.text, q.yes, ui::Care::Grave,
                    [&cx, chosen, plan] { decideSuspend(cx, chosen, &plan); });
        return;
    }
    actOnEach(
        cx, plan.targets,
        [critical = allowed(plan)](const ProcRef& ref) { return action::suspend(ref, critical).text; },
        [](int n) { return format(L"Suspended %d process%s", n, n == 1 ? L"" : L"es"); }, L"Could not suspend ");
}

}   // namespace

void requestEnd(const PageContext& cx, EndRequest request) {
    decideEnd(cx, request, nullptr);
}
void requestSuspend(const PageContext& cx, std::vector<ProcRef> chosen) {
    decideSuspend(cx, chosen, nullptr);
}

// ================================================================ everything else
void actOnEach(const PageContext& cx, std::vector<ActionTarget> targets,
               std::function<std::wstring(const ProcRef&)> act, std::function<std::wstring(int)> done,
               std::wstring failed) {
    if (targets.empty()) return;
    struct Outcome {
        int worked = 0;
        std::wstring error;   // the first one, with the name of the process
    };
    cx.work.run(
        [targets = std::move(targets), act = std::move(act)] {
            Outcome o;
            for (const ActionTarget& t : targets) {
                const std::wstring error = act(t.ref);
                if (error.empty())
                    ++o.worked;
                else if (o.error.empty())
                    o.error = t.name + L": " + error;
            }
            return o;
        },
        [&cx, done = std::move(done), failed = std::move(failed)](Outcome* o) {
            cx.samples.refreshNow();
            if (!o)
                cx.host.say(failed + L"it: " + kNoMeans, true);
            else if (!o->error.empty())
                cx.host.say(failed + o->error, true);
            else
                cx.host.say(done(o->worked));
        });
}

void requestCloseHandle(const PageContext& cx, const ActionTarget& owner, const HandleInfo& handle,
                        const std::wstring& name, std::function<void()> closed) {
    const std::wstring what = L"\n\n" + (handle.type.empty() ? std::wstring() : handle.type + L"  ") +
                              format(L"0x%llX  ", handle.handle) + shortened(name, kLongestQuoted);
    showConfirm(cx.host.window(), L"Close this handle?",
                L"Closing a handle that " + named(owner) + L" is still using can make it crash or lose data." + what,
                L"Close handle", true, [&cx, ref = owner.ref, handle, closed = std::move(closed)] {
                    cx.work.run([ref, handle]() -> std::wstring { return closeRemoteHandle(ref, handle); },
                                [&cx, closed](std::wstring* error) {
                                    if (!error)
                                        cx.host.say(std::wstring(L"Could not close handle: ") + kNoMeans, true);
                                    else if (!error->empty())
                                        cx.host.say(L"Could not close handle: " + *error, true);
                                    else
                                        cx.host.say(L"Handle closed");
                                    if (error && error->empty() && closed) closed();
                                });
                });
}

void requestWindowAction(const PageContext& cx, HWND window, const ProcRef& owner, WindowAction what) {
    cx.work.run([window, owner, what] { return action::window(window, owner, what); },
                [&cx, what](ActionResult* result) {
                    if (result && result->ok()) return;
                    const wchar_t* verb = what == WindowAction::ToFront    ? L"bring the window to the front"
                                          : what == WindowAction::Minimize ? L"minimize the window"
                                                                           : L"close the window";
                    cx.host.say(format(L"Could not %s: %s", verb, result ? result->text.c_str() : kNoMeans), true);
                });
}

}   // namespace app
