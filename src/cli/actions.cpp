// tw kill, suspend, resume, priority and dump: what is done to a process, and what is left alone.
#include "cli/cli.h"

namespace tw::cli {
namespace {

// Why a process is not simply ended, suspended or changed like any other.
enum class Guard {
    None,
    NotAProcess,   // a row of the list that stands for idle time or interrupts
    Self,          // this command
    Critical,      // Windows does not go on without it
    OwnConsole,    // the shell this was typed in, or the window around it
};

// What this command's console consists of: the programs attached to it (the shell it was started
// from among them), the host of its window, and the terminal around that.
std::unordered_set<u32> ownConsole(const Snapshot& snap) {
    std::unordered_set<u32> own;
    DWORD attached[256];
    const DWORD n = GetConsoleProcessList(attached, _countof(attached));
    if (n <= _countof(attached)) own.insert(attached, attached + n);   // (more than fit: none were written)
    own.insert(GetCurrentProcessId());
    auto isHost = [](const ProcRow& p) {
        return equalsI(p.id->name, L"conhost.exe") || equalsI(p.id->name, L"OpenConsole.exe") ||
               equalsI(p.id->name, L"WindowsTerminal.exe");
    };
    // The host was started by a program in the console, or started it.
    std::vector<u32> hosts;
    for (const ProcRow& p : snap.procs) {
        const ProcRow* parent = snap.parentOf(p);
        if (!parent) continue;
        if (isHost(p) && own.count(parent->id->pid)) hosts.push_back(p.id->pid);
        if (isHost(*parent) && own.count(p.id->pid)) hosts.push_back(parent->id->pid);
    }
    own.insert(hosts.begin(), hosts.end());
    return own;
}

Guard guardOf(const ProcRow& p, const std::unordered_set<u32>& ours) {
    switch (targetKind(p)) {
        case TargetKind::NotAProgram: return Guard::NotAProcess;
        case TargetKind::Self: return Guard::Self;
        case TargetKind::Critical: return Guard::Critical;
        // (what Windows protects, it says itself)
        default: return ours.count(p.id->pid) ? Guard::OwnConsole : Guard::None;
    }
}

// Does --force get past it?
bool forceable(Guard g) {
    return g == Guard::Critical || g == Guard::OwnConsole;
}

// The same for the core, which looks once more at the moment it acts: a process can have become
// critical since the list was made.
action::IfCritical ifCritical(const Args& a) {
    return a.has(L"force") ? action::IfCritical::GoAhead : action::IfCritical::Refuse;
}

std::wstring nameAndPid(const ProcRow& p) {
    return format(L"%s (%u)", p.id->name.c_str(), p.id->pid);
}

// The sentence for a process that is left alone. `verb`: what was to be done to it.
std::wstring refusal(Guard g, const ProcRow& p, const std::wstring& verb) {
    switch (g) {
        case Guard::NotAProcess: return nameAndPid(p) + L" is not a process: there is nothing to " + verb;
        case Guard::Self: return nameAndPid(p) + L" is this command itself and is left alone";
        case Guard::Critical:
            return L"refusing to " + verb + L" " + nameAndPid(p) +
                   L", a system-critical process; pass --force to do it anyway";
        case Guard::OwnConsole:
            return nameAndPid(p) + L" belongs to the console this runs in and is left alone; --force includes it";
        case Guard::None: break;
    }
    return {};
}

// Says how an action on one process went.
Exit report(const ProcRow& p, const ActionResult& result, const std::wstring& done) {
    if (result.ok()) {
        out(safe(done) + L"\n");
        return Exit::Ok;
    }
    err(nameAndPid(p) + L": " + result.text +
        (result.failure == ActionFailure::Critical ? L" Pass --force to do it anyway." : L""));
    return Exit::Failed;
}

}   // namespace

// (Not what --kernel-only asks for: main() has seen to that before it came to this, see rescue.cpp.)
Exit cmdKill(const Args& a) {
    const auto snap = lookOnce();
    if (!snap) return Exit::Failed;
    bool complete = true;   // everything that was asked for is done
    std::vector<const ProcRow*> matched;
    std::unordered_set<u32> seen;
    for (const std::wstring& what : a.pos) {
        const std::vector<const ProcRow*> found = resolveTargets(*snap, what);
        if (found.empty()) {
            err(L"no process matches '" + what + L"'");
            complete = false;
        }
        for (const ProcRow* p : found)
            if (seen.insert(p->id->pid).second) matched.push_back(p);
    }
    if (a.has(L"tree")) {
        // Add every descendant, children after their parents.
        for (size_t i = 0; i < matched.size(); ++i) {
            const ProcRow* parent = matched[i];
            for (const ProcRow& c : snap->procs)
                if (!(c.flags & PF_Pseudo) && snap->parentOf(c) == parent && seen.insert(c.id->pid).second)
                    matched.push_back(&c);
        }
    }

    const std::unordered_set<u32> ours = ownConsole(*snap);
    const bool force = a.has(L"force");
    std::vector<const ProcRow*> targets;
    for (const ProcRow* p : matched) {
        const Guard g = guardOf(*p, ours);
        if (g == Guard::None || (force && forceable(g))) {
            targets.push_back(p);
            continue;
        }
        err(refusal(g, *p, L"end"));
        if (g == Guard::Critical) return Exit::Failed;   // a slip of that size: nothing at all is ended
        if (g != Guard::Self) complete = false;          // (this command matches "t*" as well; nobody means it)
    }
    if (targets.empty()) return Exit::Failed;

    if (a.has(L"dry-run")) {
        for (const ProcRow* p : targets)
            out(L"would end " + safe(nameAndPid(*p)) + L"\n");
        return complete ? Exit::Ok : Exit::Failed;
    }
    if (targets.size() > 1 && !a.has(L"yes")) {
        std::wstring question;
        for (const ProcRow* p : targets)
            question += format(L"  %7u  ", p->id->pid) + safe(p->id->name) + L"\n";
        question += format(L"End these %zu processes? [y/N] ", targets.size());
        const Answer answer = ask(question);
        if (answer == Answer::NobodyThere)
            err(format(L"this would end %zu processes; add --yes to do it without asking", targets.size()));
        if (answer == Answer::No) err(L"cancelled");
        if (answer != Answer::Yes) return Exit::Failed;
    }
    // Children first. Each is ended only if it is still the process that was just listed (its
    // number may have gone to another program while the question was on screen).
    std::reverse(targets.begin(), targets.end());
    std::vector<ProcRef> refs;
    for (const ProcRow* p : targets)
        refs.push_back(p->ref());
    std::vector<ActionResult> results;
    {
        const LiveScope whole;   // several are suspended before the first is ended: cut short, they would stay that way
        action::terminateAll(refs, ifCritical(a), &results);
    }
    for (size_t i = 0; i < targets.size(); ++i)
        if (report(*targets[i], results[i], L"ended " + nameAndPid(*targets[i])) != Exit::Ok) complete = false;
    return complete ? Exit::Ok : Exit::Failed;
}

Exit cmdSuspend(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    Guard g = guardOf(*t.row, ownConsole(*t.snap));
    // Windows goes on without the window manager (it starts another), but not with a suspended one: the
    // screen no longer answers then, this console included.
    if (g == Guard::None && (t.row->flags & PF_Windows) && equalsI(t.row->id->name, L"dwm.exe")) g = Guard::Critical;
    if (g != Guard::None && !(a.has(L"force") && forceable(g))) {
        err(refusal(g, *t.row, L"suspend"));
        return Exit::Failed;
    }
    return report(*t.row, action::suspend(t.row->ref(), ifCritical(a)), L"suspended: " + nameAndPid(*t.row));
}

Exit cmdResume(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    if (t.row->flags & PF_Pseudo) {
        err(refusal(Guard::NotAProcess, *t.row, L"resume"));
        return Exit::Failed;
    }
    return report(*t.row, action::resume(t.row->ref()), L"resumed: " + nameAndPid(*t.row));
}

Exit cmdPriority(const Args& a) {
    static const std::pair<const wchar_t*, u32> classes[] = {
        {L"low", IDLE_PRIORITY_CLASS},           {L"idle", IDLE_PRIORITY_CLASS},
        {L"below", BELOW_NORMAL_PRIORITY_CLASS}, {L"normal", NORMAL_PRIORITY_CLASS},
        {L"above", ABOVE_NORMAL_PRIORITY_CLASS}, {L"high", HIGH_PRIORITY_CLASS},
        {L"realtime", REALTIME_PRIORITY_CLASS}};
    u32 cls = 0;
    for (const auto& [name, value] : classes)
        if (equalsI(a.pos[1], name)) cls = value;
    if (!cls) {
        err(L"unknown priority '" + a.pos[1] + L"' (low, below, normal, above, high, realtime)");
        return Exit::Usage;
    }
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    // (The shell it was typed in is not guarded here: at another priority it goes on all the same.)
    const Guard g = guardOf(*t.row, {});
    if (g == Guard::NotAProcess || (g == Guard::Critical && !a.has(L"force"))) {
        err(refusal(g, *t.row, L"change the priority of"));
        return Exit::Failed;
    }
    return report(*t.row, action::setPriority(t.row->ref(), cls),
                  nameAndPid(*t.row) + L" priority set to " + priorityClassName(cls));
}

Exit cmdDump(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    std::wstring file = a.pos.size() > 1 ? a.pos[1] : std::wstring();
    if (file.empty()) {
        file = format(L"%s_%u.dmp", t.row->id->name.c_str(), t.row->id->pid);
        for (wchar_t& c : file)
            if (isOrder(c) || wcschr(L"<>:\"/\\|?*", c))
                c = L'_';   // (the name is the process's own to choose, the folder is not)
    }
    const LiveScope whole;   // the process is held still while it is read: cut short, it would stay that way
    std::wstring note;       // what whoever opens the dump should know
    const Exit code = report(*t.row, action::writeDump(t.row->ref(), file, a.has(L"full"), &note), L"wrote " + file);
    if (!note.empty()) err(note);
    return code;
}

}   // namespace tw::cli
