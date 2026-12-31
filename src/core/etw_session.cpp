#include "core/etw_session.h"

namespace tw {

namespace {

constexpr size_t kNameBytes = kTraceNameChars * sizeof(wchar_t);

std::wstring nameAt(const EVENT_TRACE_PROPERTIES* p, ULONG offset) {
    if (!offset) return {};
    const auto* text = reinterpret_cast<const wchar_t*>(reinterpret_cast<const BYTE*>(p) + offset);
    return std::wstring(text, wcsnlen(text, kTraceNameChars));
}

u32 control(const std::wstring& name, TraceProperties& properties, ULONG what) {
    if (!haveDll(L"advapi32.dll")) return ERROR_MOD_NOT_FOUND;
    const ULONG rc = ControlTraceW(0, name.c_str(), properties.get(), what);
    // "More data": it was done; only the names were too long to be written back.
    return rc == ERROR_MORE_DATA ? ERROR_SUCCESS : rc;
}

}   // namespace

// ================================================================ properties
TraceProperties::TraceProperties() {
    static_assert(sizeof(EVENT_TRACE_PROPERTIES) % alignof(wchar_t) == 0);
    EVENT_TRACE_PROPERTIES* p = get();
    p->Wnode.BufferSize = (ULONG)buf_.size();
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1;   // the clock events are stamped with: the performance counter
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    p->LogFileNameOffset = (ULONG)(sizeof(EVENT_TRACE_PROPERTIES) + kNameBytes);
}

bool TraceProperties::setFile(const std::wstring& path) {
    if (path.size() >= kTraceNameChars) return false;
    memcpy(reinterpret_cast<BYTE*>(get()) + get()->LogFileNameOffset, path.c_str(),
           (path.size() + 1) * sizeof(wchar_t));
    return true;
}

std::wstring TraceProperties::sessionName() const {
    return nameAt(get(), get()->LoggerNameOffset);
}
std::wstring TraceProperties::file() const {
    return nameAt(get(), get()->LogFileNameOffset);
}

// ================================================================ sessions
u32 stopTraceSession(const std::wstring& name, TraceProperties* out) {
    if (out) return control(name, *out, EVENT_TRACE_CONTROL_STOP);
    TraceProperties unused;
    return control(name, unused, EVENT_TRACE_CONTROL_STOP);
}

u32 queryTraceSession(const std::wstring& name, TraceProperties& out) {
    return control(name, out, EVENT_TRACE_CONTROL_QUERY);
}

u32 flushTraceSession(const std::wstring& name) {
    TraceProperties unused;
    return control(name, unused, EVENT_TRACE_CONTROL_FLUSH);
}

TraceSession::~TraceSession() {
    try {
        stop();
    } catch (...) {
        // Out of memory. The next start of a trace finds the session (stopLeftoverTraceSessions).
    }
}

u32 TraceSession::start(const std::wstring& name, TraceProperties& properties, bool sharedName) {
    if (!haveDll(L"advapi32.dll")) return ERROR_MOD_NOT_FOUND;
    if (const u32 rc = stop(); rc != ERROR_SUCCESS) return rc;
    name_ = name;
    shared_ = sharedName;
    const ULONG rc = StartTraceW(&handle_, name_.c_str(), properties.get());
    if (rc != ERROR_SUCCESS) handle_ = 0;
    return rc;
}

u32 TraceSession::stop(TraceProperties* out) {
    if (!handle_) return ERROR_SUCCESS;
    TraceProperties unused;
    if (!out) out = &unused;
    // By name where the name is ours alone. The handle is only the session's number: once a session
    // has ended, Windows gives the number to the next one, whoever starts it.
    u32 rc =
        shared_ ? ControlTraceW(handle_, nullptr, out->get(), EVENT_TRACE_CONTROL_STOP) : stopTraceSession(name_, out);
    // (not found: somebody else has stopped it)
    if (rc == ERROR_MORE_DATA || rc == ERROR_WMI_INSTANCE_NOT_FOUND) rc = ERROR_SUCCESS;
    if (rc == ERROR_SUCCESS) handle_ = 0;   // otherwise it is still ours to stop
    return rc;
}

// ================================================================ consumers
bool TraceConsumer::open(EVENT_TRACE_LOGFILEW& log) {
    close();
    handle_ = OpenTraceW(&log);
    return handle_ != INVALID_PROCESSTRACE_HANDLE;
}

bool TraceConsumer::openLive(const std::wstring& session, PEVENT_RECORD_CALLBACK onEvent,
                             PEVENT_TRACE_BUFFER_CALLBACKW onBuffer, void* context) {
    EVENT_TRACE_LOGFILEW log{};
    log.LoggerName = const_cast<LPWSTR>(session.c_str());
    log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = onEvent;
    log.BufferCallback = onBuffer;
    log.Context = context;
    return open(log);
}

bool TraceConsumer::openFile(const std::wstring& file, PEVENT_RECORD_CALLBACK onEvent, void* context,
                             u32* bufferBytes) {
    EVENT_TRACE_LOGFILEW log{};
    log.LogFileName = const_cast<LPWSTR>(file.c_str());
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = onEvent;
    log.Context = context;
    const bool opened = open(log);
    if (bufferBytes) *bufferBytes = opened ? log.LogfileHeader.BufferSize : 0;
    return opened;
}

void TraceConsumer::close() {
    if (handle_ == INVALID_PROCESSTRACE_HANDLE) return;
    CloseTrace(handle_);   // ("pending" while ProcessTrace is still running, which then ends by itself)
    handle_ = INVALID_PROCESSTRACE_HANDLE;
}

// ================================================================ whose session is it
namespace {

struct SessionKind {
    const wchar_t* prefix;
    u32 tag;   // the first part of the GUIDs of the kind
};
constexpr SessionKind kKinds[] = {
    {L"" TW_PRODUCT_NAME L" Kernel Trace ", 0x5b8e2c41},
    {L"" TW_PRODUCT_NAME L" Name Rundown ", 0x0e6b0b3c},
    {L"" TW_PRODUCT_ID L"BootTrial", 0x7c1e9a54},
    {L"" TW_PRODUCT_ID L"BootKernelTrial", 0x7c1e9a55},
};
static_assert(_countof(kKinds) == (size_t)OwnSession::Count, "one entry for each kind of session, in order");

// 0: no such process, or it does not say.
u64 startTimeOf(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? fileTimeToU64(created) : 0;
}

// What a session's name and GUID say about the process that started it.
struct SessionOwner {
    u32 pid = 0;
    u64 started = 0;   // 0: the GUID is not known, or not one of ours
};

// False: not a name of ours. `guid` may be null.
bool ownerOf(const std::wstring& name, const GUID* guid, SessionOwner& out) {
    for (const SessionKind& kind : kKinds) {
        const size_t prefix = wcslen(kind.prefix);
        if (name.compare(0, prefix, kind.prefix) != 0) continue;
        // Digits, and for a second session of the kind a dot and more digits.
        u64 pid = 0;
        size_t i = prefix;
        for (; i < name.size() && name[i] >= L'0' && name[i] <= L'9' && pid <= 0xFFFFFFFFull; ++i)
            pid = pid * 10 + (name[i] - L'0');
        if (i == prefix || pid == 0 || pid > 0xFFFFFFFFull) return false;
        if (i < name.size()) {
            if (name[i] != L'.' || i + 1 == name.size()) return false;
            for (++i; i < name.size(); ++i)
                if (name[i] < L'0' || name[i] > L'9') return false;
        }
        out.pid = (u32)pid;
        out.started = 0;
        if (guid && guid->Data1 == kind.tag) memcpy(&out.started, guid->Data4, sizeof(out.started));
        return true;
    }
    return false;
}

// Is the process gone? Only a definite answer counts: "no" also stands for "it cannot be told".
bool isGone(const SessionOwner& owner) {
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner.pid));
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;   // no process has the id
    DWORD code = 0;
    // ended; somebody still holds on to what is left of it
    if (GetExitCodeProcess(process.get(), &code) && code != STILL_ACTIVE) return true;
    if (owner.started) {
        const u64 started = startTimeOf(process.get());
        return started && started != owner.started;   // the id has gone to another process
    }
    // Only the id to go by: the session is a copy's of ours if the process with that id is one.
    const std::wstring file = baseName(processImagePath(process.get()));
    return !file.empty() && !equalsI(file, product::kGuiExe) && !equalsI(file, product::kCliExe) &&
           !equalsI(file, baseName(exePath()));
}

}   // namespace

SessionIdentity newSessionIdentity(OwnSession kind) {
    static std::atomic<u32> made[(size_t)OwnSession::Count];
    const u32 number = made[(size_t)kind].fetch_add(1) + 1;
    const u32 pid = GetCurrentProcessId();
    SessionIdentity id;
    id.name = kKinds[(size_t)kind].prefix + std::to_wstring(pid);
    if (number > 1) id.name += L"." + std::to_wstring(number);
    id.guid.Data1 = kKinds[(size_t)kind].tag;
    id.guid.Data2 = (USHORT)number;
    id.guid.Data3 = (USHORT)pid;
    const u64 started = startTimeOf(GetCurrentProcess());
    static_assert(sizeof(started) == sizeof(id.guid.Data4));
    memcpy(id.guid.Data4, &started, sizeof(started));
    return id;
}

bool sessionOwnerIsGone(const std::wstring& name) {
    SessionOwner owner;
    return ownerOf(name, nullptr, owner) && isGone(owner);
}

u32 stopLeftoverTraceSessions() {
    if (!haveDll(L"advapi32.dll")) return 0;
    // Windows runs 64 sessions at most unless it has been told otherwise; it says how many there are.
    constexpr ULONG kUsualSessions = 64, kMostSessions = 1024;
    ULONG room = kUsualSessions, count = 0;
    std::vector<TraceProperties> sessions;
    for (;;) {
        sessions.assign(room, TraceProperties());
        std::vector<EVENT_TRACE_PROPERTIES*> list(room);
        for (ULONG i = 0; i < room; ++i)
            list[i] = sessions[i].get();
        count = 0;
        const ULONG rc = QueryAllTracesW(list.data(), room, &count);
        if (rc == ERROR_MORE_DATA && count > room && count <= kMostSessions) {
            room = count + 8;   // (a few may have been started meanwhile)
            continue;
        }
        if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) return 0;
        break;
    }
    u32 stopped = 0;
    for (ULONG i = 0; i < std::min(count, room); ++i) {
        const std::wstring name = sessions[i].sessionName();
        SessionOwner owner;
        if (!ownerOf(name, &sessions[i]->Wnode.Guid, owner) || !isGone(owner)) continue;
        if (stopTraceSession(name) == ERROR_SUCCESS) ++stopped;
    }
    return stopped;
}

}   // namespace tw
