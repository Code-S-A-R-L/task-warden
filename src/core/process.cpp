#include "core/process.h"

namespace tw {

const wchar_t* archName(Arch a) {
    switch (a) {
        case Arch::X86: return L"x86";
        case Arch::X64: return L"x64";
        case Arch::Arm: return L"ARM";
        case Arch::Arm64: return L"ARM64";
        default: return L"";
    }
}

std::wstring systemProcessName(u32 pid) {
    return pid == kPidIdle ? L"System Idle Process" : pid == kPidSystem ? L"System" : L"";
}

// The finishing steps of the SplitMix64 generator over both numbers. Each step can be undone, so for
// one process id different creation times always give different results.
u64 ProcRef::hash() const {
    u64 x = created + 0x9E3779B97F4A7C15ull * (static_cast<u64>(pid) + 1);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

const ProcRow* Snapshot::find(u32 pid) const {
    const auto it =
        std::lower_bound(procs.begin(), procs.end(), pid, [](const ProcRow& r, u32 p) { return r.id->pid < p; });
    return (it != procs.end() && it->id->pid == pid) ? &*it : nullptr;
}

const ProcRow* Snapshot::parentOf(const ProcRow& row) const {
    const ProcIdentity& child = *row.id;
    if (!child.ppid || child.ppid == child.pid) return nullptr;
    // A process that is younger than its "parent" has the number of one that has gone.
    const ProcRow* parent = find(child.ppid);
    return parent && parent->id->createTime <= child.createTime ? parent : nullptr;
}

std::optional<u32> pidTyped(std::wstring_view text) {
    if (text.empty()) return std::nullopt;
    u64 n = 0;
    for (const wchar_t c : text) {
        if (c < L'0' || c > L'9') return std::nullopt;
        n = n * 10 + static_cast<u64>(c - L'0');
        if (n > 0xFFFFFFFFull) return std::nullopt;
    }
    return static_cast<u32>(n);
}

bool nameTyped(const std::wstring& name, const std::wstring& typed) {
    if (typed.empty()) return false;
    return equalsI(name, typed) || equalsI(name, typed + L".exe") || wildcardMatchI(typed, name);
}

std::vector<const ProcRow*> resolveTargets(const Snapshot& snap, const std::wstring& typed) {
    std::vector<const ProcRow*> found;
    const std::wstring what = trim(typed);
    if (const std::optional<u32> pid = pidTyped(what)) {
        if (const ProcRow* p = snap.find(*pid)) found.push_back(p);
        return found;
    }
    for (const ProcRow& p : snap.procs)
        if (!(p.flags & PF_Pseudo) && nameTyped(p.id->name, what)) found.push_back(&p);
    return found;
}

}   // namespace tw
