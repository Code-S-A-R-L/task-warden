#include "views/events_owner.h"

#include "core/etw.h"

namespace app {

using namespace tw;

namespace {
constexpr u64 kSecond = 10'000'000;   // FILETIME units
constexpr size_t kCutName = 14;       // where the kernel cuts a program's name
}   // namespace

bool sameProgramName(std::wstring_view recorded, std::wstring_view live) {
    return equalsI(recorded, live) || (recorded.size() >= kCutName && startsWithI(live, recorded));
}

const ProcRow* ownerAt(const Snapshot& s, u32 pid, u64 time) {
    const ProcRow* p = s.find(pid);
    return p && p->id->createTime <= time + kSecond ? p : nullptr;
}

const ProcRow* stillRunning(const Snapshot& s, u32 pid, u64 start, std::wstring_view name) {
    const ProcRow* p = s.find(pid);
    if (!p || !sameStart(p->id->createTime, start)) return nullptr;
    return name.empty() || sameProgramName(name, p->id->name) ? p : nullptr;
}

}   // namespace app
