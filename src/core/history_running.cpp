#include "core/history_running.h"

namespace tw::hist {

bool sameProgramName(std::wstring_view recorded, std::wstring_view live) {
    constexpr size_t kCutName = 14;   // where the kernel cuts a program's name
    return equalsI(recorded, live) || (recorded.size() >= kCutName && startsWithI(live, recorded));
}

const ProcRow* ownerAt(const Snapshot& s, u32 pid, u64 time) {
    const ProcRow* p = s.find(pid);
    // (An event of its first moments can carry a time just before the creation time.)
    return p && p->id->createTime <= time + kFileTimeSecond ? p : nullptr;
}

const ProcRow* stillRunning(const Snapshot& s, u32 pid, u64 start, std::wstring_view name) {
    const ProcRow* p = s.find(pid);
    if (!p || !sameStart(p->id->createTime, start)) return nullptr;
    return name.empty() || sameProgramName(name, p->id->name) ? p : nullptr;
}

EndTreePlan planEndTree(const Snapshot& s, const std::vector<RunningProc>& tree, u32 self) {
    EndTreePlan plan;
    for (auto it = tree.rbegin(); it != tree.rend(); ++it) {   // (the tree lists parents before what they started)
        if (it->pid == self) continue;
        const ProcRow* row = stillRunning(s, it->pid, it->start, it->name);
        if (!row) continue;
        if (row->flags & PF_Critical)
            plan.critical = row->id->name;
        else
            plan.targets.push_back(EndTreePlan::Target{row->ref(), row->id->name});
    }
    return plan;
}

}   // namespace tw::hist
