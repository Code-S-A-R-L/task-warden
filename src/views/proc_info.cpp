#include "views/proc_info.h"

namespace app {

using namespace tw;

void putUserLabel(const ProcIdentity& id, std::wstring& out) {
    out.clear();
    if (id.user.empty()) return;
    if (!id.domain.empty()) out.append(id.domain).push_back(L'\\');
    out += id.user;
}

std::wstring userLabel(const ProcIdentity& id) {
    std::wstring label;
    putUserLabel(id, label);
    return label;
}

std::wstring joined(const std::vector<std::wstring>& names) {
    std::wstring out;
    for (const std::wstring& name : names)
        out += (out.empty() ? L"" : L", ") + name;
    return out;
}

const wchar_t* kindName(ProcKind kind) {
    switch (kind) {
        case ProcKind::App: return L"App";
        case ProcKind::Windows: return L"Windows process";
        default: return L"Background process";
    }
}

const wchar_t* kindSectionName(ProcKind kind) {
    switch (kind) {
        case ProcKind::App: return L"Apps";
        case ProcKind::Windows: return L"Windows processes";
        default: return L"Background processes";
    }
}

double ageSeconds(const ProcIdentity& id, u64 now) {
    return id.createTime && id.createTime < now ? (double)(now - id.createTime) / 1e7 : 0.0;
}

bool startedBy(const ProcIdentity& child, const ProcIdentity& parent) {
    if (child.ppid == 0 || child.ppid != parent.pid || child.pid == parent.pid) return false;
    // nobody started these
    if (child.pid == kPidIdle || child.pid == kPidSystem || (child.flags & PF_Pseudo)) return false;
    if (parent.createTime != child.createTime) return parent.createTime < child.createTime;
    return parent.pid < child.pid;
}

const ProcRow* findProcess(const Snapshot& s, const ProcRef& ref) {
    const ProcRow* p = s.find(ref.pid);
    return p && p->id->createTime == ref.created ? p : nullptr;
}

std::vector<const ProcRow*> withDescendants(const Snapshot& s, const std::vector<const ProcRow*>& roots) {
    // Everything that names a parent, in the order of the parents' ids: the children of one process
    // are then next to each other, and a whole tree is found without going through the list again
    // for each of its members.
    std::vector<const ProcRow*> byParent;
    byParent.reserve(s.procs.size());
    for (const ProcRow& p : s.procs)
        if (p.id->ppid) byParent.push_back(&p);
    std::sort(byParent.begin(), byParent.end(),
              [](const ProcRow* a, const ProcRow* b) { return a->id->ppid < b->id->ppid; });

    std::vector<const ProcRow*> out;
    std::unordered_set<u32> seen;
    for (const ProcRow* p : roots)
        if (seen.insert(p->pid()).second) out.push_back(p);
    for (size_t i = 0; i < out.size(); ++i) {   // (grows while it is gone through)
        const ProcIdentity& parent = *out[i]->id;
        auto child = std::lower_bound(byParent.begin(), byParent.end(), parent.pid,
                                      [](const ProcRow* p, u32 pid) { return p->id->ppid < pid; });
        for (; child != byParent.end() && (*child)->id->ppid == parent.pid; ++child)
            if (startedBy(*(*child)->id, parent) && seen.insert((*child)->pid()).second) out.push_back(*child);
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const ProcRow* a, const ProcRow* b) { return a->id->createTime < b->id->createTime; });
    return out;
}

std::vector<ProcRow> exitedBetween(const Snapshot& before, const Snapshot& now) {
    std::vector<ProcRow> out;
    std::unordered_set<u64> known;
    for (const ProcRow& r : now.exited) {
        if (!r.id || (r.flags & PF_Pseudo)) continue;
        known.insert(r.key());
        out.push_back(r);
    }
    for (const ProcRow& r : before.procs)
        if (!(r.flags & PF_Pseudo) && !findProcess(now, r.ref()) && !known.count(r.key())) out.push_back(r);
    return out;
}

std::wstring shortened(const std::wstring& text, size_t max) {
    return text.size() <= max ? text : text.substr(0, max) + L"\u2026";
}

}   // namespace app
