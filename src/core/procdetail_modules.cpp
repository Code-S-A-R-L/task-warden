// Loaded modules of another process, read from its loader's own lists.
#include "core/procdetail_internal.h"

#include <psapi.h>

namespace tw {
namespace {
using namespace procdetail;

// ---------------------------------------------------------------- the loader's lists, in the target's memory
// The parts of the loader's structures that are read here, under their names in the public symbols
// of ntdll (PEB, PEB_LDR_DATA, LDR_DATA_TABLE_ENTRY). A 64-bit process has the 64-bit ones; one
// that runs 32-bit code has the 32-bit ones as well.
struct Peb64 {
    u8 unread[0x18];
    u64 ldr;
};
static_assert(offsetof(Peb64, ldr) == 0x18);

struct Peb32 {
    u8 unread[0x0C];
    u32 ldr;
};
static_assert(offsetof(Peb32, ldr) == 0x0C);

struct LdrData64 {
    u32 length;
    u32 initialized;
    u64 ssHandle;
    u64 inLoadOrder[2];   // LIST_ENTRY InLoadOrderModuleList
};
static_assert(offsetof(LdrData64, inLoadOrder) == 0x10);

struct LdrData32 {
    u32 length;
    u32 initialized;
    u32 ssHandle;
    u32 inLoadOrder[2];
};
static_assert(offsetof(LdrData32, inLoadOrder) == 0x0C);

struct LdrEntry64 {
    u64 inLoadOrder[2];
    u64 inMemoryOrder[2];
    u64 inInitOrder[2];
    u64 dllBase;
    u64 entryPoint;
    u32 sizeOfImage;
    u32 pad0;
    u16 fullLength, fullMaxLength;
    u32 pad1;
    u64 fullBuffer;
    u16 baseLength, baseMaxLength;
    u32 pad2;
    u64 baseBuffer;
};
static_assert(offsetof(LdrEntry64, dllBase) == 0x30 && offsetof(LdrEntry64, fullBuffer) == 0x50 &&
              offsetof(LdrEntry64, baseBuffer) == 0x60);

struct LdrEntry32 {
    u32 inLoadOrder[2];
    u32 inMemoryOrder[2];
    u32 inInitOrder[2];
    u32 dllBase;
    u32 entryPoint;
    u32 sizeOfImage;
    u16 fullLength, fullMaxLength;
    u32 fullBuffer;
    u16 baseLength, baseMaxLength;
    u32 baseBuffer;
};
static_assert(offsetof(LdrEntry32, dllBase) == 0x18 && offsetof(LdrEntry32, fullBuffer) == 0x28 &&
              offsetof(LdrEntry32, baseBuffer) == 0x30);

// The target writes these lists and can make them say anything: a ring that never comes back to
// its head, a million entries, every name the longest there is. Real processes stay far below.
constexpr size_t kMaxModules = 4096;        // in each of the two lists
constexpr size_t kMaxNameBytes = 8 << 20;   // of names and paths together

struct ModuleWalk {
    HANDLE process;
    size_t nameBytes = 0;
    bool cut = false;   // a list ended before it came back to its head
};

// Walks InLoadOrderModuleList. Returns false when not even the list head could be read.
template <class Entry, class Ptr>
bool walkLoaderList(ModuleWalk& walk, u64 listHead, bool wow64, std::vector<ModuleInfo>& out) {
    Ptr link = 0;
    if (!readRemoteValue(walk.process, listHead, link)) return false;
    std::unordered_set<u64> seen;
    while ((u64)link != listHead) {
        Entry e{};
        if (!link || seen.size() >= kMaxModules || walk.nameBytes >= kMaxNameBytes || !seen.insert(link).second ||
            !readRemoteValue(walk.process, link, e)) {
            walk.cut = true;
            break;
        }
        if (e.dllBase) {
            ModuleInfo m;
            m.base = e.dllBase;
            m.size = e.sizeOfImage;
            m.wow64 = wow64;
            m.path = readRemoteString(walk.process, e.fullBuffer, e.fullLength);
            m.name = readRemoteString(walk.process, e.baseBuffer, e.baseLength);
            if (m.name.empty()) m.name = baseName(m.path);
            walk.nameBytes += (m.path.size() + m.name.size()) * sizeof(wchar_t);
            out.push_back(std::move(m));
        }
        link = e.inLoadOrder[0];
    }
    return true;
}

// The file behind a mapping, as the memory manager knows it: a DOS path, or "".
std::wstring mappedFile(HANDLE process, u64 base) {
    std::wstring mapped;
    for (DWORD chars = kUsualPathChars;; chars = kLongestPathChars) {
        mapped.resize(chars);
        const DWORD n = K32GetMappedFileNameW(process, (LPVOID)base, mapped.data(), chars);
        if (n && n < chars - 1) {
            std::wstring dos = ntPathToDos(std::wstring_view(mapped).substr(0, n));
            return dos.size() > 2 && dos[1] == L':' ? dos : std::wstring();
        }
        if (chars == kLongestPathChars || (!n && GetLastError() != ERROR_INSUFFICIENT_BUFFER)) return {};
    }
}

bool listModules(const ProcRef& target, std::vector<ModuleInfo>& out, InspectResult& r) {
    const Handle process = openInspected(target, PROCESS_QUERY_INFORMATION | PROCESS_VM_READ,
                                         PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, r);
    if (!process) return false;
    RemotePebs pebs;
    if (!queryPebs(process.get(), pebs, r)) return false;

    ModuleWalk walk{process.get()};
    u64 ldr = 0;
    if (!readRemoteValue(process.get(), pebs.native + offsetof(Peb64, ldr), ldr)) {
        const DWORD error = GetLastError();
        return hasExited(process.get()) ? failExited(r) : failWin32(r, error);
    }
    if (!ldr || !walkLoaderList<LdrEntry64, u64>(walk, ldr + offsetof(LdrData64, inLoadOrder), false, out)) {
        if (hasExited(process.get())) return failExited(r);
        return fail(r, InspectFailure::NotAvailable,
                    L"The module list is not available yet (the process is still starting).");
    }

    if (pebs.wow64) {
        std::vector<ModuleInfo> mods32;
        u32 ldr32 = 0;
        // (No list yet, in a process that is still starting, is not a list cut short.)
        if (!readRemoteValue(process.get(), pebs.wow64 + offsetof(Peb32, ldr), ldr32) ||
            (ldr32 &&
             !walkLoaderList<LdrEntry32, u32>(walk, (u64)ldr32 + offsetof(LdrData32, inLoadOrder), true, mods32)))
            walk.cut = true;

        // The 32-bit loader records C:\Windows\System32\x.dll for files that file-system redirection
        // really served from SysWOW64; ask the memory manager which file backs the mapping.
        const std::wstring system32 = windowsDir() + L"\\System32\\";
        for (auto& m : mods32) {
            if (!startsWithI(m.path, system32)) continue;
            std::wstring dos = mappedFile(process.get(), m.base);
            if (!dos.empty()) m.path = std::move(dos);
        }
        // The executable sits in both lists; keep the 32-bit view of it.
        std::unordered_set<u64> bases;
        for (const auto& m : mods32)
            bases.insert(m.base);
        std::erase_if(out, [&](const ModuleInfo& m) { return bases.count(m.base) != 0; });
        out.insert(out.end(), std::make_move_iterator(mods32.begin()), std::make_move_iterator(mods32.end()));
    }

    if (walk.cut) {   // (a list also ends early when the process does)
        if (hasExited(process.get())) return failExited(r);
        r.incomplete =
            L"Not every module could be listed: the process changed its module list meanwhile, or the list is damaged.";
    }
    std::sort(out.begin(), out.end(), [](const ModuleInfo& a, const ModuleInfo& b) { return a.base < b.base; });
    return true;
}

}   // namespace

InspectResult enumModules(const ProcRef& target, std::vector<ModuleInfo>& out) {
    out.clear();
    InspectResult r = guarded([&](InspectResult& result) { return listModules(target, out, result); });
    if (!r) out.clear();
    return r;
}

}   // namespace tw
