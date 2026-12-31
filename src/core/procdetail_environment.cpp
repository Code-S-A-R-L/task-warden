// Environment block and current directory of another process, read out of its parameters block.
#include "core/procdetail_internal.h"

namespace tw {
namespace {
using namespace procdetail;

// The parts of the PEB and of RTL_USER_PROCESS_PARAMETERS that are read here, under their names in
// the public symbols of ntdll. (<winternl.h> documents ProcessParameters, ImagePathName and
// CommandLine, which pins down the fields around them.)
struct Peb64 {
    u8 unread[0x20];
    u64 processParameters;
};
static_assert(offsetof(Peb64, processParameters) == 0x20);

struct Peb32 {
    u8 unread[0x10];
    u32 processParameters;
};
static_assert(offsetof(Peb32, processParameters) == 0x10);

struct Params64 {
    u32 maximumLength, length;
    u32 flags;
    u32 debugFlags;
    u64 consoleHandle;
    u64 consoleFlags;
    u64 stdHandles[3];
    u16 cwdLength, cwdMaxLength;   // CurrentDirectory.DosPath
    u32 pad0;
    u64 cwdBuffer;
    u64 cwdHandle;
    u64 dllPath[2], imagePathName[2], commandLine[2];
    u64 environment;
    u8 unread[0x3F0 - 0x88];
    u64 environmentSize;
};
static_assert(offsetof(Params64, flags) == 0x08 && offsetof(Params64, cwdLength) == 0x38 &&
              offsetof(Params64, cwdBuffer) == 0x40 && offsetof(Params64, imagePathName) == 0x60 &&
              offsetof(Params64, commandLine) == 0x70 && offsetof(Params64, environment) == 0x80 &&
              offsetof(Params64, environmentSize) == 0x3F0 && sizeof(Params64) == 0x3F8);

struct Params32 {
    u32 maximumLength, length;
    u32 flags;
    u32 debugFlags;
    u32 consoleHandle;
    u32 consoleFlags;
    u32 stdHandles[3];
    u16 cwdLength, cwdMaxLength;
    u32 cwdBuffer;
    u32 cwdHandle;
    u32 dllPath[2], imagePathName[2], commandLine[2];
    u32 environment;
    u8 unread[0x290 - 0x4C];
    u32 environmentSize;
};
static_assert(offsetof(Params32, flags) == 0x08 && offsetof(Params32, cwdLength) == 0x24 &&
              offsetof(Params32, cwdBuffer) == 0x28 && offsetof(Params32, commandLine) == 0x40 &&
              offsetof(Params32, environment) == 0x48 && offsetof(Params32, environmentSize) == 0x290 &&
              sizeof(Params32) == 0x294);

constexpr u32 kParamsNormalized = 0x1;        // RTL_USER_PROC_PARAMS_NORMALIZED
constexpr u64 kLowestUserAddress = 0x10000;   // nothing is ever mapped below: a smaller "address" is an offset

// What is believed of an environment block, whatever its size field says.
constexpr u64 kMaxBlockBytes = 8 << 20;
constexpr u64 kUnknownSizeBytes = 1 << 20;   // how much is read when it says nothing
constexpr size_t kMaxVariables = 65536;
constexpr size_t kMaxVariableChars = 32767;   // the longest that SetEnvironmentVariable accepts

struct RemoteParams {
    u64 environment = 0;
    u64 environmentBytes = 0;   // 0 when unknown
    u64 cwdBuffer = 0;
    u16 cwdBytes = 0;
};

// Reads the parameters block whose address is at `pointerAddress`. P is Params64 or Params32, Ptr
// the type of its pointers.
template <class P, class Ptr>
bool readParams(HANDLE process, u64 pointerAddress, RemoteParams& out) {
    out = {};
    Ptr params = 0;
    if (!readRemoteValue(process, pointerAddress, params) || !params) return false;
    P raw{};
    const size_t got = readRemotePartial(process, params, &raw, sizeof(raw));
    if (got < offsetof(P, environment) + sizeof(raw.environment)) return false;
    out.cwdBytes = raw.cwdLength;
    out.cwdBuffer = raw.cwdBuffer;
    out.environment = raw.environment;
    if (got == sizeof(raw)) out.environmentBytes = raw.environmentSize;
    // Until the loader normalizes the block, string buffers are offsets from its start.
    if (!(raw.flags & kParamsNormalized) && out.cwdBuffer && out.cwdBuffer < kLowestUserAddress)
        out.cwdBuffer += params;
    return true;
}

// The block as far as it can be read. `whole` turns false when it claims to be larger than what is read of it.
std::vector<wchar_t> readBlock(HANDLE process, const RemoteParams& p, bool& whole) {
    u64 bytes = p.environmentBytes;
    if (!bytes) {
        // Size unknown: read up to the end of the allocation and let the parser find the terminator.
        MEMORY_BASIC_INFORMATION mbi{};
        bytes = kUnknownSizeBytes;
        if (VirtualQueryEx(process, (LPCVOID)p.environment, &mbi, sizeof(mbi))) {
            const u64 end = (u64)(ULONG_PTR)mbi.BaseAddress + mbi.RegionSize;
            if (end > p.environment) bytes = std::min(bytes, end - p.environment);
        }
    } else if (bytes > kMaxBlockBytes) {
        bytes = kMaxBlockBytes;
        whole = false;
    }
    std::vector<wchar_t> block((size_t)(bytes / sizeof(wchar_t)));
    const size_t got =
        block.empty() ? 0 : readRemotePartial(process, p.environment, block.data(), block.size() * sizeof(wchar_t));
    block.resize(got / sizeof(wchar_t));
    return block;
}

// Splits a block of zero-terminated "name=value" entries that ends with an empty one. Returns false
// when not all of it is in `out`: too much of it, or no end.
bool parseBlock(const std::vector<wchar_t>& block, std::vector<EnvVar>& out) {
    bool whole = true;
    size_t at = 0;
    while (at < block.size() && block[at]) {
        if (out.size() >= kMaxVariables) return false;
        const size_t length = wcsnlen(block.data() + at, block.size() - at);
        std::wstring_view entry(block.data() + at, length);
        at += length;
        if (at < block.size())
            ++at;   // past its terminator; without one it was cut off here
        else
            whole = false;
        if (entry.size() > kMaxVariableChars) {
            entry = entry.substr(0, kMaxVariableChars);
            whole = false;
        }
        // "=C:=C:\dir" and friends are cmd.exe's hidden per-drive directories, not variables.
        const size_t eq = entry.find(L'=', 1);
        if (entry[0] != L'=' && eq != std::wstring_view::npos)
            out.push_back({std::wstring(entry.substr(0, eq)), std::wstring(entry.substr(eq + 1))});
    }
    return whole && at < block.size();
}

bool readEnvironmentOf(const ProcRef& target, std::vector<EnvVar>& out, std::wstring& currentDir, InspectResult& r) {
    const Handle process = openInspected(target, PROCESS_QUERY_INFORMATION | PROCESS_VM_READ,
                                         PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, r);
    if (!process) return false;
    RemotePebs pebs;
    if (!queryPebs(process.get(), pebs, r)) return false;

    // A WOW64 process keeps its live environment in the 32-bit PEB; the 64-bit copy is the startup snapshot.
    RemoteParams params;
    const bool read =
        (pebs.wow64 &&
         readParams<Params32, u32>(process.get(), pebs.wow64 + offsetof(Peb32, processParameters), params) &&
         params.environment) ||
        readParams<Params64, u64>(process.get(), pebs.native + offsetof(Peb64, processParameters), params);
    if (!read) {
        if (hasExited(process.get())) return failExited(r);
        return fail(r, InspectFailure::NotAvailable,
                    L"The process parameters could not be read (the process may be starting or exiting).");
    }

    currentDir = readRemoteString(process.get(), params.cwdBuffer, params.cwdBytes);
    while (currentDir.size() > 3 && currentDir.back() == L'\\')
        currentDir.pop_back();   // "C:\dir\" -> "C:\dir"

    if (params.environment) {
        bool whole = true;
        const std::vector<wchar_t> block = readBlock(process.get(), params, whole);
        if (block.empty()) {
            if (hasExited(process.get())) return failExited(r);
            return fail(r, InspectFailure::NotAvailable,
                        L"The environment of the process could not be read (it may be changing or exiting).");
        }
        if (!parseBlock(block, out)) whole = false;
        if (!whole) {
            if (hasExited(process.get())) return failExited(r);
            r.incomplete =
                L"Not all of the environment could be read: it is larger than any real one, or it changed meanwhile.";
        }
    }
    std::sort(out.begin(), out.end(), [](const EnvVar& a, const EnvVar& b) {
        const int c = CompareStringOrdinal(a.name.data(), (int)a.name.size(), b.name.data(), (int)b.name.size(), TRUE);
        return c != CSTR_EQUAL ? c == CSTR_LESS_THAN : a.name < b.name;
    });
    return true;
}

}   // namespace

InspectResult readEnvironment(const ProcRef& target, std::vector<EnvVar>& out, std::wstring& currentDir) {
    out.clear();
    currentDir.clear();
    InspectResult r =
        guarded([&](InspectResult& result) { return readEnvironmentOf(target, out, currentDir, result); });
    if (!r) {
        out.clear();
        currentDir.clear();
    }
    return r;
}

}   // namespace tw
