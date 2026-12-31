// tw modules, env, handles, find and locks: what a process has open, and who has something open.
#include "cli/cli.h"

#include "core/procdetail.h"

namespace tw::cli {
namespace {

// How an inspection ended, once what it found has been printed. An answer with parts missing is
// passed on, but not as the whole answer: "nothing holds that file" must not be read out of it.
Exit outcome(const InspectResult& r) {
    if (r.ok() && r.incomplete.empty()) return Exit::Ok;
    if (!r.ok()) {
        err(r.message.empty() ? std::wstring(L"that could not be read") : r.message);
        return Exit::Failed;
    }
    err(L"this is not everything: " + r.incomplete);
    return Exit::Partial;
}

Exit listHandles(const HandleQuery& q) {
    std::vector<HandleInfo> handles;
    const InspectResult r = enumHandles(q, handles);
    if (!r.ok() && handles.empty()) return outcome(r);
    const auto snap = lookOnce();   // (without it the programs have numbers but no names)
    const Table table(
        {{L"PID", 7, true}, {L"PROCESS", 24, false, 1}, {L"TYPE", 14}, {L"HANDLE", 10, true}, {L"NAME", 0, false, 2}});
    out(bold(table.header()) + L"\n");
    for (const HandleInfo& h : handles) {
        const ProcRow* p = snap ? snap->find(h.pid) : nullptr;
        // (A number that has gone to another program since the handles were listed is not given that one's name.)
        const bool same = p && (!h.created || p->id->createTime == h.created);
        out(table.row({format(L"%u", h.pid), same ? p->id->name : std::wstring(), h.type, format(L"0x%llX", h.handle),
                       h.name}) +
            L"\n");
    }
    const bool whole = r.ok() && r.incomplete.empty();
    out(format(L"\n%zu handles%s\n", handles.size(), whole ? L"" : L" (not complete)"));
    const Exit code = outcome(r);
    return snap ? code : Exit::Failed;
}

}   // namespace

Exit cmdModules(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    std::vector<ModuleInfo> modules;
    const InspectResult r = enumModules(t.row->ref(), modules);
    if (!r.ok()) return outcome(r);
    const Table table({{L"BASE", 20}, {L"SIZE", 11, true}, {L"PATH", 0, false, 2}});
    out(bold(table.header()) + L"\n");
    for (const ModuleInfo& m : modules)
        out(table.row({format(L"0x%016llX", m.base), fmtBytes(m.size), m.path}) + L"\n");
    return outcome(r);
}

Exit cmdEnv(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    std::vector<EnvVar> env;
    std::wstring cwd;
    const InspectResult r = readEnvironment(t.row->ref(), env, cwd);
    for (const EnvVar& v : env)
        out(safe(v.name + L"=" + v.value) + L"\n");
    return outcome(r);
}

Exit cmdHandles(const Args& a) {
    const Target t = findTarget(a.pos[0]);
    if (!t.row) return Exit::Failed;
    if (t.row->flags & PF_Pseudo) {   // (and the number of one of them, 0, would mean every process below)
        err(t.row->id->name + L" is not a process: it has no handles");
        return Exit::Failed;
    }
    HandleQuery q;
    q.pid = t.row->id->pid;
    q.created = t.row->id->createTime;
    if (a.pos.size() > 1) q.nameContains = a.pos[1];
    return listHandles(q);
}

Exit cmdFind(const Args& a) {
    if (a.pos[0].empty()) {
        err(L"find needs a text to look for");
        return Exit::Usage;
    }
    HandleQuery q;
    q.nameContains = a.pos[0];
    return listHandles(q);
}

Exit cmdLocks(const Args& a) {
    const std::wstring full = fullPath(a.pos[0]), path = full.empty() ? a.pos[0] : full;
    std::vector<LockingProcess> lockers;
    const InspectResult r = findLockingProcesses(path, lockers);
    if (r.ok() && r.incomplete.empty() && lockers.empty()) out(L"No process is locking " + safe(path) + L"\n");
    for (const LockingProcess& l : lockers) {
        const std::wstring service = l.serviceName.empty() ? std::wstring() : L"  (service " + l.serviceName + L")";
        out(format(L"%7u  ", l.pid) + safe(l.appName + service) + L"\n");
    }
    return outcome(r);
}

}   // namespace tw::cli
