// Wait chains: what a thread is waiting for, and what that is waiting for in turn.
#include "core/procdetail_internal.h"

#include <wct.h>

namespace tw {
namespace {
using namespace procdetail;

constexpr double k100nsPerMs = 1e4;

// Lets the wait chain functions follow COM calls from one apartment to another; ole32 exports the
// two state callbacks for this purpose. Without ole32 there are no such calls to follow.
void registerComCallbacks() {
    if (!haveDll(L"ole32.dll")) return;
    static std::once_flag once;
    std::call_once(once, [] {
        const HMODULE ole = GetModuleHandleW(L"ole32.dll");
        if (!ole) return;
        const auto callState = reinterpret_cast<PCOGETCALLSTATE>(GetProcAddress(ole, "CoGetCallState"));
        const auto activationState =
            reinterpret_cast<PCOGETACTIVATIONSTATE>(GetProcAddress(ole, "CoGetActivationState"));
        if (callState && activationState) RegisterWaitChainCOMCallback(callState, activationState);
    });
}

struct ThreadFacts {
    DWORD openError = ERROR_SUCCESS;   // why the thread could not be opened
    u32 pid = 0;
    u64 created = 0;   // 0 when not known
};
ThreadFacts factsOf(u32 tid) {
    ThreadFacts facts;
    const Handle thread(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid));
    if (!thread) {
        facts.openError = GetLastError();
        return facts;
    }
    facts.pid = GetProcessIdOfThread(thread.get());
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetThreadTimes(thread.get(), &created, &exited, &kernel, &user)) facts.created = fileTimeToU64(created);
    return facts;
}

// Although it is called WaitTime, what Windows hands back is the clock tick at which the wait began
// (KTHREAD.WaitTime), not a duration. Neither that, nor that the tick is the clock interrupt whose
// length GetSystemTimeAdjustment gives, is documented. So the result is held against what must be
// true whatever the number means: no thread has waited for longer than it exists. 0 when the
// figure makes no sense.
u32 waitDurationMs(DWORD waitStartTick, u32 tid) {
    DWORD adjustment = 0, increment = 0;
    BOOL disabled = FALSE;
    if (!GetSystemTimeAdjustment(&adjustment, &increment, &disabled) || !increment) return 0;
    const double msPerTick = increment / k100nsPerMs;
    const u64 uptimeMs = GetTickCount64();
    const u32 nowTick = (u32)(u64)((double)uptimeMs / msPerTick + 0.5);
    const u32 elapsed = nowTick - waitStartTick;   // modulo 2^32, like the kernel's counter
    if (elapsed > 0x7FFFFFFFu) return 0;           // off by one at a tick boundary
    const double waitedMs = elapsed * msPerTick;
    const u64 created = factsOf(tid).created, now = nowFileTime();
    const double livedMs = created && now > created ? (double)(now - created) / k100nsPerMs : (double)uptimeMs;
    if (waitedMs > livedMs + 2 * msPerTick) return 0;
    return (u32)std::min(waitedMs, 4294967295.0);
}

WaitKind kindOf(WCT_OBJECT_TYPE type) {
    switch (type) {
        case WctCriticalSectionType: return WaitKind::CriticalSection;
        case WctSendMessageType: return WaitKind::SendMessage;
        case WctMutexType: return WaitKind::Mutex;
        case WctAlpcType: return WaitKind::Alpc;
        case WctComType: return WaitKind::Com;
        case WctThreadWaitType: return WaitKind::ThreadWait;
        case WctProcessWaitType: return WaitKind::ProcessWait;
        case WctThreadType: return WaitKind::Thread;
        case WctComActivationType: return WaitKind::ComActivation;
        case WctSocketIoType: return WaitKind::SocketIo;
        case WctSmbIoType: return WaitKind::SmbIo;
        default: return WaitKind::Unknown;
    }
}

WaitStatus statusOf(WCT_OBJECT_STATUS status) {
    switch (status) {
        case WctStatusNoAccess: return WaitStatus::NoAccess;
        case WctStatusRunning: return WaitStatus::Running;
        case WctStatusBlocked: return WaitStatus::Blocked;
        case WctStatusPidOnly: return WaitStatus::PidOnly;
        case WctStatusPidOnlyRpcss: return WaitStatus::PidOnlyRpcss;
        case WctStatusOwned: return WaitStatus::Owned;
        case WctStatusNotOwned: return WaitStatus::NotOwned;
        case WctStatusAbandoned: return WaitStatus::Abandoned;
        case WctStatusError: return WaitStatus::Error;
        default: return WaitStatus::Unknown;
    }
}

bool failThreadExited(InspectResult& r) {
    return fail(r, InspectFailure::Exited, L"The thread does not exist (it may have exited).");
}

bool readChain(const ThreadRef& target, std::vector<WaitNode>& chain, bool& deadlock, InspectResult& r) {
    if (!haveSecurityDll())
        return fail(
            r, InspectFailure::NotAvailable,
            L"The security library of Windows (advapi32.dll), which knows about wait chains, is not available.");
    if (target.created || target.pid) {
        const ThreadFacts facts = factsOf(target.tid);
        if (facts.openError == ERROR_INVALID_PARAMETER) return failThreadExited(r);
        if (facts.openError != ERROR_SUCCESS) return failWin32(r, facts.openError);
        if ((target.pid && facts.pid && facts.pid != target.pid) ||
            (target.created && facts.created && facts.created != target.created))
            return failThreadExited(r);
    }
    registerComCallbacks();
    const HWCT session = OpenThreadWaitChainSession(0, nullptr);   // synchronous session
    if (!session) return failWin32(r, GetLastError());
    const ScopeExit closeSession{[&] {
        CloseThreadWaitChainSession(session);
    }};

    WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT]{};
    DWORD count = WCT_MAX_NODE_COUNT;
    BOOL cycle = FALSE;
    if (!GetThreadWaitChain(session, 0, WCT_OUT_OF_PROC_FLAG | WCT_OUT_OF_PROC_COM_FLAG | WCT_OUT_OF_PROC_CS_FLAG,
                            target.tid, &count, nodes, &cycle)) {
        const DWORD error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER) return failThreadExited(r);
        if (error != ERROR_MORE_DATA) return failWin32(r, error);
        // The chain is longer than the longest array Windows takes; what is in the array is good.
        count = WCT_MAX_NODE_COUNT;
        r.incomplete =
            format(L"The chain is longer than Windows follows: only its first %d links are known.", WCT_MAX_NODE_COUNT);
    }
    count = std::min<DWORD>(count, WCT_MAX_NODE_COUNT);
    chain.reserve(count);
    for (DWORD i = 0; i < count; ++i) {
        const WAITCHAIN_NODE_INFO& node = nodes[i];
        if (!node.ObjectType) break;   // (not filled in)
        WaitNode wn;
        wn.kind = kindOf(node.ObjectType);
        wn.state = statusOf(node.ObjectStatus);
        wn.objectType = waitKindName(wn.kind);
        wn.status = waitStatusName(wn.state);
        if (wn.kind == WaitKind::Thread) {
            wn.pid = node.ThreadObject.ProcessId;
            wn.tid = node.ThreadObject.ThreadId;
            if (wn.state == WaitStatus::Blocked) wn.waitTimeMs = waitDurationMs(node.ThreadObject.WaitTime, wn.tid);
            wn.contextSwitches = node.ThreadObject.ContextSwitches;
            wn.processName = processImageName(wn.pid);
        } else {
            wn.objectName = boundedText(node.LockObject.ObjectName);
        }
        chain.push_back(std::move(wn));
    }
    deadlock = cycle != FALSE;
    return true;
}

}   // namespace

const wchar_t* waitKindName(WaitKind kind) {
    switch (kind) {
        case WaitKind::CriticalSection: return L"Critical section";
        case WaitKind::SendMessage: return L"Send message";
        case WaitKind::Mutex: return L"Mutex";
        case WaitKind::Alpc: return L"ALPC";
        case WaitKind::Com: return L"COM";
        case WaitKind::ThreadWait: return L"Thread wait";
        case WaitKind::ProcessWait: return L"Process wait";
        case WaitKind::Thread: return L"Thread";
        case WaitKind::ComActivation: return L"COM activation";
        case WaitKind::SocketIo: return L"Socket I/O";
        case WaitKind::SmbIo: return L"SMB I/O";
        case WaitKind::Unknown: break;
    }
    return L"Unknown";
}

const wchar_t* waitStatusName(WaitStatus status) {
    switch (status) {
        case WaitStatus::NoAccess: return L"No access";
        case WaitStatus::Running: return L"Running";
        case WaitStatus::Blocked: return L"Blocked";
        case WaitStatus::PidOnly: return L"PID only";
        case WaitStatus::PidOnlyRpcss: return L"PID only (RPCSS)";
        case WaitStatus::Owned: return L"Owned";
        case WaitStatus::NotOwned: return L"Not owned";
        case WaitStatus::Abandoned: return L"Abandoned";
        case WaitStatus::Error: return L"Error";
        case WaitStatus::Unknown: break;
    }
    return L"Unknown";
}

InspectResult analyzeWaitChain(const ThreadRef& target, std::vector<WaitNode>& chain, bool& deadlock) {
    chain.clear();
    deadlock = false;
    InspectResult r = guarded([&](InspectResult& result) { return readChain(target, chain, deadlock, result); });
    if (!r) {
        chain.clear();
        deadlock = false;
    }
    return r;
}

}   // namespace tw
