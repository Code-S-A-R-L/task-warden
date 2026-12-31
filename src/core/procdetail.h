// On-demand, per-process inspection (Process Explorer lower pane / properties):
// modules, handles, environment, security token, windows, file-lock lookup, wait chains.
// Everything here may be slow or blocked by access checks; call it off the UI thread.
//
// Which process: the ProcRef of the row that was listed. The process behind the number is opened,
// compared with it and inspected through that same handle, so nothing of another program is ever
// shown under the listed name.
//
// What the target controls (its module list, environment, folder, names) is read as hostile
// input: every length, count and address is bounded, and so is the total. A list that was cut
// short says so (InspectResult::incomplete); a target that exits half way is a plain failure.
#pragma once

#include "core/common.h"
#include "core/process.h"

namespace tw {

// ---------------------------------------------------------------- how it went
enum class InspectFailure : u8 {
    None,           // it worked
    Exited,         // the process, thread or handle has gone, or its number belongs to another one by now
    AccessDenied,   // it takes more rights than this program has here
    Cancelled,      // the caller asked to stop
    NotAvailable,   // there is nothing to look at: no such component on this system, no user-mode part, not set up yet
    BadRequest,     // the question makes no sense: no file named, a folder instead of a file, ...
    Refused,        // this program does not do it, whatever its rights: Windows cannot run without the process
    OutOfMemory,
    Other,   // see systemError and message
};

struct InspectResult {
    InspectFailure failure = InspectFailure::None;
    u32 systemError = 0;    // the Win32 error code behind the failure, 0 when there is none
    std::wstring message;   // the failure in words, for display
    // Set when it worked, but what came back is not all there is (a list cut short, names that
    // could not be read): says what is missing, for display.
    std::wstring incomplete;

    bool ok() const { return failure == InspectFailure::None; }
    explicit operator bool() const { return ok(); }
    operator std::wstring() const { return message; }   // for callers that take an error text, empty for success
};

// ---------------------------------------------------------------- modules
struct ModuleInfo {
    std::wstring name;   // file name
    std::wstring path;   // full DOS path
    u64 base = 0;
    u32 size = 0;
    bool wow64 = false;   // 32-bit module in a WOW64 process
};
// Loaded modules (64- and 32-bit), as the target's own loader lists them. Needs
// PROCESS_QUERY_INFORMATION | PROCESS_VM_READ.
InspectResult enumModules(const ProcRef& target, std::vector<ModuleInfo>& out);

// ---------------------------------------------------------------- handles
struct HandleInfo {
    u32 pid = 0;
    u64 handle = 0;
    u64 object = 0;        // kernel object address (0 when unavailable)
    u32 access = 0;        // granted access mask
    u32 typeIndex = 0;     // the object type, as the kernel numbers it (0 when unknown)
    std::wstring type;     // "File", "Key", "Event", "Mutant", "Section", "Thread", "Process", ...
    std::wstring name;     // object name; files as DOS paths, keys as HKLM\..., may be empty.
                           // Handles to processes, threads and tokens get a label made of the numbers below.
    u64 created = 0;       // creation time of the process that has the handle (0 when it would not say)
    u32 targetPid = 0;     // "Process" and "Thread" handles: the process they refer to
    u32 targetTid = 0;     // "Thread" handles: the thread
    u64 targetLogon = 0;   // "Token" handles: the logon session (a LUID)

    ProcRef owner() const { return ProcRef(pid, created); }
};

struct HandleQuery {
    u32 pid = 0;                       // 0 = every process (system-wide search)
    u64 created = 0;                   // with a pid: when that process was created, if known (see ProcRef)
    std::wstring nameContains;         // case-insensitive substring filter on the name; empty = no filter
    bool namedOnly = true;             // skip handles with an empty name
    std::function<bool()> cancelled;   // polled periodically; return true to abort
    std::function<void(size_t done, size_t total)> progress;   // optional
};
// Enumerates handles. Asking for the name of a pipe or file can hang inside the kernel for as long
// as somebody reads from it. Such questions are asked on a thread of their own, a question counts as
// hung when it is 200 ms old, and none is asked again while the last one hangs. `incomplete` says
// how many names are missing for that reason, and in a system-wide search how many processes may not
// be opened: without administrator rights that is every one of another user, so there it is always set.
// A system-wide search leaves out processes that started after it began.
InspectResult enumHandles(const HandleQuery& q, std::vector<HandleInfo>& out);

// Closes a handle in another process (DuplicateHandle with DUPLICATE_CLOSE_SOURCE): the handle that
// was listed, in the process it was listed for. Handle values are used again, as process ids are:
// nothing is closed unless the process is still the same one and the value still stands for an
// object of the same type, opened with the same access - and, where the kernel says which object
// it is, for the same object. Refused, before anything is opened, for a process Windows cannot run
// without (facts::isVital): one handle less there can stop the computer.
InspectResult closeRemoteHandle(const ProcRef& target, const HandleInfo& listed);

// ---------------------------------------------------------------- environment
struct EnvVar {
    std::wstring name;
    std::wstring value;
};
// Reads the environment block and current directory out of the target's PEB.
InspectResult readEnvironment(const ProcRef& target, std::vector<EnvVar>& out, std::wstring& currentDir);

// ---------------------------------------------------------------- security token
enum class ElevationKind : u8 { Unknown, Default, Full, Limited };
const wchar_t* elevationKindName(ElevationKind kind);   // "Default", "Full (elevated)", "Limited"; "" when unknown
std::wstring groupAttributesText(u32 attributes);       // SE_GROUP_* bits: "Mandatory, Enabled", "Deny only", ...

struct TokenInfo {
    std::wstring user;   // DOMAIN\name
    std::wstring userSid;
    Integrity level = Integrity::Unknown;
    ElevationKind elevation = ElevationKind::Unknown;
    std::wstring integrity;       // `level` in words
    std::wstring elevationType;   // `elevation` in words
    std::wstring logonSid;
    u32 sessionId = 0;
    bool elevated = false;
    bool virtualized = false;   // UAC file/registry virtualization
    bool appContainer = false;
    std::wstring appContainerSid;

    struct Group {
        std::wstring name;   // DOMAIN\name or raw SID
        std::wstring sid;
        std::wstring flags;   // `attributes` in words
        u32 attributes = 0;   // SE_GROUP_* bits
    };
    struct Privilege {
        std::wstring name;          // "SeDebugPrivilege"
        std::wstring description;   // LookupPrivilegeDisplayName
        bool enabled = false;
        bool enabledByDefault = false;
    };
    std::vector<Group> groups;
    std::vector<Privilege> privileges;

    // Which of these Windows really gave. "false", 0 or an empty list means nothing without it.
    // (Texts say so themselves by being empty.)
    struct Known {
        bool sessionId = false, elevated = false, virtualized = false;
        bool appContainer = false, groups = false, privileges = false;
    } known;
};
InspectResult readToken(const ProcRef& target, TokenInfo& out);

// ---------------------------------------------------------------- windows
struct WindowInfo {
    HWND hwnd = nullptr;
    HWND parent = nullptr;   // owner/parent, nullptr for unowned top-level windows
    std::wstring title;
    std::wstring className;
    u32 tid = 0;
    // shown, and so is every window it sits in (a visible control of a hidden window is not)
    bool visible = false;
    bool topLevel = true;
    bool hung = false;
    RECT rect{};
};
// Top-level windows (and optionally their children) that belong to the process: those on the
// user's desktop, also when this program runs on the rescue screen.
InspectResult enumProcessWindows(const ProcRef& target, std::vector<WindowInfo>& out, bool includeChildren = false);

// ---------------------------------------------------------------- mitigations and misc
enum class DpiAwareness : u8 { Unknown, Unaware, System, PerMonitor, PerMonitorV2 };
// "Unaware", "System", "Per-monitor", "Per-monitor v2"; "" when unknown
const wchar_t* dpiAwarenessName(DpiAwareness awareness);

struct ProcessExtra {
    bool dep = false, depPermanent = false;
    bool aslr = false, highEntropyAslr = false;
    bool cfg = false;   // Control Flow Guard
    bool cet = false;   // user shadow stacks
    bool dynamicCodeProhibited = false;
    bool win32kDisabled = false;
    bool isInJob = false;
    bool beingDebugged = false;
    u32 gdiObjects = 0, userObjects = 0;
    u32 ioPriority = kNoPriority;   // 0 very low, 1 low, 2 normal, 3 high, 4 critical
    u32 pagePriority = 0;           // 1..5
    u64 affinityMask = 0, systemAffinityMask = 0;
    DpiAwareness dpi = DpiAwareness::Unknown;
    std::wstring dpiAwareness;   // `dpi` in words
    std::wstring jobName;        // empty when the job has no name, or none that can be found

    static constexpr u32 kNoPriority = ~0u;

    // Which of these Windows really gave. Most of the mitigations may only be asked with rights
    // over the process that a standard user does not have for other users' and system processes,
    // and nobody has for protected ones. "false" or 0 without its mark here is not an answer: say
    // "not available", never "disabled".
    struct Known {
        bool dep = false, aslr = false, cfg = false;
        bool cet = false, dynamicCode = false, win32k = false;
        bool job = false, debugged = false, guiObjects = false;
        bool ioPriority = false, pagePriority = false, affinity = false;
        bool all() const {
            return dep && aslr && cfg && cet && dynamicCode && win32k && job && debugged && guiObjects && ioPriority &&
                   pagePriority && affinity;
        }
    } known;
};
// Works as soon as the process can be opened at all; `known` says what it gave, and `incomplete`
// is set when that is not everything.
InspectResult readProcessExtra(const ProcRef& target, ProcessExtra& out);

// ---------------------------------------------------------------- "what is locking this file?"
struct LockingProcess {
    u32 pid = 0;
    std::wstring appName;
    std::wstring serviceName;   // non-empty when the locker is a service
    u64 startTime = 0;          // FILETIME

    ProcRef ref() const { return ProcRef(pid, startTime); }
};
// Finds the processes holding a file open: asks the Restart Manager, and the file system itself
// when that fails. Files only: for a folder it fails with an explanation (search handles by path
// instead).
InspectResult findLockingProcesses(const std::wstring& path, std::vector<LockingProcess>& out);

// ---------------------------------------------------------------- wait chain traversal (hung threads)
enum class WaitKind : u8 {
    Unknown,
    CriticalSection,
    SendMessage,
    Mutex,
    Alpc,
    Com,
    ThreadWait,
    ProcessWait,
    Thread,
    ComActivation,
    SocketIo,
    SmbIo
};
enum class WaitStatus : u8 {
    Unknown,
    NoAccess,
    Running,
    Blocked,
    PidOnly,
    PidOnlyRpcss,
    Owned,
    NotOwned,
    Abandoned,
    Error
};
// "Thread", "Critical section", "Mutex", "ALPC", "COM", "Send message", ...
const wchar_t* waitKindName(WaitKind kind);
const wchar_t* waitStatusName(WaitStatus status);   // "Blocked", "Running", "Owned", "Abandoned", ...

struct WaitNode {
    WaitKind kind = WaitKind::Unknown;
    WaitStatus state = WaitStatus::Unknown;
    std::wstring objectType;    // `kind` in words
    std::wstring objectName;    // of a lock or port, when it has a name; empty for threads
    std::wstring processName;   // threads: the program they belong to
    std::wstring status;        // `state` in words
    u32 pid = 0;
    u32 tid = 0;
    u32 waitTimeMs = 0;   // blocked threads: for about how long; 0 when that cannot be told
    u32 contextSwitches = 0;
};
// What a thread is waiting for, what that is waiting for, and so on. Windows follows at most 16
// links; `incomplete` is set when there are more.
InspectResult analyzeWaitChain(const ThreadRef& target, std::vector<WaitNode>& chain, bool& deadlock);

}   // namespace tw
