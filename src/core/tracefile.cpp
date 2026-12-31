#include "core/tracefile.h"

#include "core/etw_session.h"
#include "core/fileinfo_files.h"
#include "core/nt_version.h"
#include "core/tracefile_events.h"

namespace tw {

// ================================================================ sessions
// {22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}
const GUID kKernelProcessProvider = {0x22fb2cd6, 0x0e7b, 0x422b, {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};
// {151F55DC-467D-471F-83B5-5F889D46FF66} (SystemProcessProviderGuid)
const GUID kSystemProcessProvider = {0x151f55dc, 0x467d, 0x471f, {0x83, 0xb5, 0x5f, 0x88, 0x9d, 0x46, 0xff, 0x66}};

u32 traceFileMode(bool kernelEvents) {
    // A ring, so the size on disk is fixed. It carries on over a "fast startup" shutdown, which
    // hibernates the kernel rather than starting it anew - on most machines that is what switching
    // off and on again does, and boot-time sessions are not started again after it.
    return EVENT_TRACE_FILE_MODE_CIRCULAR | EVENT_TRACE_PERSIST_ON_HYBRID_SHUTDOWN |
           (kernelEvents ? EVENT_TRACE_SYSTEM_LOGGER_MODE : 0u);
}

bool systemProcessProviderAvailable() {
    constexpr u32 kServer2022 = 20348;   // the first build that has it; Windows 11 began at 22000
    return osBuildNumber() >= kServer2022;
}

namespace {

// Is this the file that was asked for? A session reports it as whoever started it wrote it, and
// one started while Windows was starting possibly by its device.
bool sameFile(const std::wstring& reported, const std::wstring& wanted) {
    const std::wstring path = ntPathToDos(reported);
    if (equalsI(path, wanted)) return true;
    const bool absolute = path.size() > 2 && path[1] == L':';
    return !absolute && equalsI(baseName(path), baseName(wanted));   // (nothing to compare the folder with)
}

// A session of this name (or with this GUID) is running. Nothing, if it is the one that was wanted.
std::wstring whatIsRunning(const TraceFileSession& s) {
    TraceProperties p;
    if (const u32 rc = queryTraceSession(s.name, p); rc != ERROR_SUCCESS)
        return L"Another trace session is in the way of " + s.name + L" (looking at it: " + errorMessage(rc) + L")";
    constexpr ULONG kKind = EVENT_TRACE_FILE_MODE_CIRCULAR | EVENT_TRACE_SYSTEM_LOGGER_MODE;
    if (sameFile(p.file(), s.file) && (p->LogFileMode & kKind) == (traceFileMode(s.kernelEvents) & kKind)) return {};
    return L"A trace session named " + s.name + L" is running already, but not with these settings (it writes to " +
           p.file() + L").";
}

}   // namespace

std::wstring startTraceFileSession(const TraceFileSession& s) {
    if (!haveDll(L"advapi32.dll")) return L"Windows' tracing interface is not available.";
    if (!isElevated()) return L"Starting a trace session needs administrator rights.";
    if (s.kernelEvents) {
        if (!systemProcessProviderAvailable())
            return L"This version of Windows cannot record the kernel's process events in a private session (it takes "
                   L"Windows 11 or Windows Server 2022).";
        enablePrivilege(SE_SYSTEM_PROFILE_NAME);   // (without it Windows refuses the session, and says so below)
    }
    TraceProperties p;
    p->Wnode.Guid = s.guid;
    p->BufferSize = kTraceBufferKb;
    p->FlushTimer = kTraceFlushSeconds;
    p->MaximumFileSize = s.maxFileMb;
    p->LogFileMode = traceFileMode(s.kernelEvents);
    if (!p.setFile(s.file)) return L"The path of the trace file is too long: " + s.file;
    TRACEHANDLE session = 0;
    ULONG rc = StartTraceW(&session, s.name.c_str(), p.get());
    if (rc == ERROR_ALREADY_EXISTS) return whatIsRunning(s);   // (normally ours: Windows started it at boot)
    if (rc != ERROR_SUCCESS) return L"The trace session " + s.name + L" could not be started: " + errorMessage(rc);
    rc = EnableTraceEx2(session, s.kernelEvents ? &kSystemProcessProvider : &kKernelProcessProvider,
                        EVENT_CONTROL_CODE_ENABLE_PROVIDER, kTraceEventLevel,
                        s.kernelEvents ? kSystemProcessKeywords : kKernelProcessKeywords, 0, 0, nullptr);
    if (rc != ERROR_SUCCESS) {
        stopTraceSession(s.name);
        return L"The trace session " + s.name + L" could not be given its event source: " + errorMessage(rc);
    }
    return {};
}

// ================================================================ reading
namespace {

// Called by Windows' code, through which no exception may pass. The only one there can be is a
// failed allocation: that event is lost, and counted; the rest of the file is still read.
void WINAPI onRecord(PEVENT_RECORD event) noexcept {
    auto* const reader = static_cast<tracefile::LifeReader*>(event->UserContext);
    if (!reader) return;
    try {
        reader->onEvent(*event);
    } catch (...) {
        reader->lost();
    }
}

u64 sizeOfFile(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    return GetFileAttributesExW(longPath(path).c_str(), GetFileExInfoStandard, &info)
               ? static_cast<u64>(info.nFileSizeHigh) << 32 | info.nFileSizeLow
               : 0;
}

}   // namespace

TraceReading readProcessTrace(const std::vector<std::wstring>& etlFiles, std::vector<ProcLife>& out) {
    out.clear();
    TraceReading result;
    if (!haveDll(L"advapi32.dll") || !haveDll(L"tdh.dll")) {
        result.error = L"Windows' trace reading interface is not available.";
        return result;
    }
    const auto missing = [&](const std::wstring& what) {
        result.incomplete += (result.incomplete.empty() ? L"" : L" ") + what;
    };
    tracefile::LifeReader reader;
    std::vector<TraceConsumer> files;
    std::vector<TRACEHANDLE> handles;
    for (const std::wstring& file : etlFiles) {
        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES)
            if (const DWORD why = GetLastError(); why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND) continue;
        TraceConsumer opened;
        u32 bufferBytes = 0;
        if (!opened.openFile(file, onRecord, &reader, &bufferBytes)) {
            missing(L"Could not read " + file + L": " + errorMessage(GetLastError()));
            continue;
        }
        // (Windows reads such a file up to the last whole buffer, and does not mention the rest.)
        if (tracefile::breaksOff(sizeOfFile(file), bufferBytes))
            missing(file + L" breaks off in the middle: what came after that is missing.");
        handles.push_back(opened.handle());
        files.push_back(std::move(opened));
    }
    if (handles.empty()) {
        result.error = std::move(result.incomplete);
        result.incomplete.clear();
        return result;
    }
    // merges the files by time
    const ULONG rc = ProcessTrace(handles.data(), static_cast<ULONG>(handles.size()), nullptr, nullptr);
    files.clear();
    return reader.finish(rc, std::move(result.incomplete), out);
}

}   // namespace tw
