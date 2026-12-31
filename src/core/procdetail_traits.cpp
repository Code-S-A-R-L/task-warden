// What a process is allowed, protected from and set to: mitigations, priorities, affinity, DPI
// awareness, debugger, job.
#include "core/procdetail_internal.h"
#include "core/process_facts.h"

namespace tw {
namespace {
using namespace procdetail;

// Needs PROCESS_QUERY_INFORMATION, which a standard user does not get for other users' processes.
template <class Policy>
bool mitigation(HANDLE process, PROCESS_MITIGATION_POLICY which, Policy& policy) {
    return GetProcessMitigationPolicy(process, which, &policy, sizeof(policy)) != 0;
}

void readMitigations(HANDLE h, ProcessExtra& out) {
    BOOL wow64 = FALSE;
    PROCESS_MITIGATION_DEP_POLICY dep{};
    if (IsWow64Process(h, &wow64) && !wow64) {
        out.known.dep = out.dep = out.depPermanent = true;   // native 64-bit code cannot opt out of DEP
    } else if (mitigation(h, ProcessDEPPolicy, dep)) {
        out.known.dep = true;
        out.dep = dep.Enable != 0;
        out.depPermanent = dep.Permanent != 0;
    }
    PROCESS_MITIGATION_ASLR_POLICY aslr{};
    if (mitigation(h, ProcessASLRPolicy, aslr)) {
        out.known.aslr = true;
        out.aslr = aslr.EnableBottomUpRandomization || aslr.EnableForceRelocateImages;
        out.highEntropyAslr = aslr.EnableHighEntropy != 0;
    }
    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg{};
    out.known.cfg = mitigation(h, ProcessControlFlowGuardPolicy, cfg);
    out.cfg = cfg.EnableControlFlowGuard != 0;
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamicCode{};
    out.known.dynamicCode = mitigation(h, ProcessDynamicCodePolicy, dynamicCode);
    out.dynamicCodeProhibited = dynamicCode.ProhibitDynamicCode != 0;
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY syscalls{};
    out.known.win32k = mitigation(h, ProcessSystemCallDisablePolicy, syscalls);
    out.win32kDisabled = syscalls.DisallowWin32kSystemCalls != 0;
    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadowStack{};
    out.known.cet = mitigation(h, ProcessUserShadowStackPolicy, shadowStack);
    out.cet = shadowStack.EnableUserShadowStack != 0;
}

// How many GDI or USER objects a process has. 0 is a possible answer, so the error code tells
// whether it is one. (Of a process that never used the window system, Windows says that it is an
// invalid parameter: it has none.)
bool guiObjects(HANDLE process, DWORD which, u32& count) {
    SetLastError(ERROR_SUCCESS);
    count = GetGuiResources(process, which);
    if (count) return true;
    const DWORD error = GetLastError();
    return error == ERROR_SUCCESS || error == ERROR_INVALID_PARAMETER;
}

// Asked for by name: GetDpiAwarenessContextForProcess exists since Windows 10 1803 only.
DpiAwareness dpiAwarenessOf(HANDLE process) {
    using ContextForProcess = DPI_AWARENESS_CONTEXT(WINAPI*)(HANDLE);
    using AwarenessFromContext = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
    using ContextsEqual = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT, DPI_AWARENESS_CONTEXT);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return DpiAwareness::Unknown;
    const auto contextForProcess =
        reinterpret_cast<ContextForProcess>(GetProcAddress(user32, "GetDpiAwarenessContextForProcess"));
    const auto awarenessFromContext =
        reinterpret_cast<AwarenessFromContext>(GetProcAddress(user32, "GetAwarenessFromDpiAwarenessContext"));
    const auto contextsEqual = reinterpret_cast<ContextsEqual>(GetProcAddress(user32, "AreDpiAwarenessContextsEqual"));
    if (!contextForProcess || !awarenessFromContext || !contextsEqual) return DpiAwareness::Unknown;
    const DPI_AWARENESS_CONTEXT context = contextForProcess(process);
    if (!context) return DpiAwareness::Unknown;
    if (contextsEqual(context, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return DpiAwareness::PerMonitorV2;
    switch (awarenessFromContext(context)) {
        case DPI_AWARENESS_UNAWARE: return DpiAwareness::Unaware;
        case DPI_AWARENESS_SYSTEM_AWARE: return DpiAwareness::System;
        case DPI_AWARENESS_PER_MONITOR_AWARE: return DpiAwareness::PerMonitor;
        default: return DpiAwareness::Unknown;
    }
}

bool readTraits(const ProcRef& target, ProcessExtra& out, InspectResult& r) {
    Handle process = openInspected(target, PROCESS_QUERY_INFORMATION, 0, r);
    const bool limited = r.failure == InspectFailure::AccessDenied;
    if (limited) {
        r = {};
        process = openInspected(target, PROCESS_QUERY_LIMITED_INFORMATION, 0, r);
    }
    if (!process) return false;
    const HANDLE h = process.get();
    ProcessExtra::Known& known = out.known;

    readMitigations(h, out);

    ULONG priority = 0;
    if ((known.ioPriority =
             nt::ok(nt::NtQueryInformationProcess(h, nt::ProcessIoPriority, &priority, sizeof(priority), nullptr))))
        out.ioPriority = priority;
    if ((known.pagePriority =
             nt::ok(nt::NtQueryInformationProcess(h, nt::ProcessPagePriority, &priority, sizeof(priority), nullptr))))
        out.pagePriority = priority;

    DWORD_PTR processMask = 0, systemMask = 0;
    if ((known.affinity = GetProcessAffinityMask(h, &processMask, &systemMask) != 0)) {
        out.affinityMask = processMask;
        out.systemAffinityMask = systemMask;
    }

    BOOL flag = FALSE;
    if ((known.debugged = CheckRemoteDebuggerPresent(h, &flag) != 0)) out.beingDebugged = flag != 0;
    flag = FALSE;
    if ((known.job = IsProcessInJob(h, nullptr, &flag) != 0)) out.isInJob = flag != 0;
    if (out.isInJob) out.jobName = jobNameOf(h, ProcRef(target.pid, facts::creationTime(h)));

    if (haveDll(L"user32.dll")) {
        known.guiObjects =
            guiObjects(h, GR_GDIOBJECTS, out.gdiObjects) && guiObjects(h, GR_USEROBJECTS, out.userObjects);
        out.dpi = dpiAwarenessOf(h);
        out.dpiAwareness = dpiAwarenessName(out.dpi);
    }

    // (much of the above has no answer then, which is not a matter of rights)
    if (hasExited(h)) return failExited(r);
    if (!known.all())
        r.incomplete = !limited ? L"This version of Windows does not know some of this."
                       : haveSecurityDll() && isElevated()
                           ? L"Protected process: some details are not available, even to an administrator."
                           : L"Some of this can only be read with administrator rights.";
    return true;
}

}   // namespace

const wchar_t* dpiAwarenessName(DpiAwareness awareness) {
    switch (awareness) {
        case DpiAwareness::Unaware: return L"Unaware";
        case DpiAwareness::System: return L"System";
        case DpiAwareness::PerMonitor: return L"Per-monitor";
        case DpiAwareness::PerMonitorV2: return L"Per-monitor v2";
        case DpiAwareness::Unknown: break;
    }
    return L"";
}

InspectResult readProcessExtra(const ProcRef& target, ProcessExtra& out) {
    out = ProcessExtra{};
    InspectResult r = guarded([&](InspectResult& result) { return readTraits(target, out, result); });
    if (!r) out = ProcessExtra{};
    return r;
}

}   // namespace tw
