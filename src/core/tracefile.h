// Process starts and ends recorded into a trace file by Windows itself, for the time when this
// program is not running (or not running with administrator rights): the boot-time capture.
//
// Two kinds of session are used, because each has something the other lacks:
//   - one that enables the Microsoft-Windows-Kernel-Process provider. Documented for boot-time
//     (AutoLogger) sessions on every supported Windows. Its events carry the full path of the
//     program, the exact creation time, the parent and the exit code - but not the command line.
//   - one in system-logger mode that enables the system process provider, which delivers the
//     kernel's own process events: the same ones a live trace gets, with the command line and the
//     account. Enabling it by provider GUID needs Windows 11 or Windows Server 2022.
// Reading folds the two back into one record per process.
//
// Starting, stopping (see core/etw_session.h) and reading these sessions needs administrator rights.
#pragma once

#include "core/common.h"
#include "core/etw.h"

namespace tw {

struct TraceFileSession {
    std::wstring name;           // the session's name (also its key under ...\WMI\Autologger)
    GUID guid{};                 // the session's own GUID
    std::wstring file;           // the .etl file
    u32 maxFileMb = 16;          // the file is a ring of this size: the oldest events are overwritten
    bool kernelEvents = false;   // the system-logger kind (command lines)
};

// What a session of each kind is made of. The boot-time registration writes the same values.
extern const GUID kKernelProcessProvider;      // Microsoft-Windows-Kernel-Process
constexpr u64 kKernelProcessKeywords = 0x10;   // WINEVENT_KEYWORD_PROCESS: process starts and stops only
extern const GUID kSystemProcessProvider;      // the kernel's process events, enabled by GUID
constexpr u64 kSystemProcessKeywords = 0x1;    // SYSTEM_PROCESS_KW_GENERAL: process starts and ends only
constexpr u8 kTraceEventLevel = 4;             // informational, for either provider
// EVENT_TRACE_PROPERTIES::LogFileMode / the LogFileMode registry value
u32 traceFileMode(bool kernelEvents);
constexpr u32 kTraceBufferKb = 64;
constexpr u32 kTraceFlushSeconds = 1;
bool systemProcessProviderAvailable();   // this Windows can enable the kernel kind by GUID

// Starts such a session now (the boot-time registration starts it when Windows starts). Returns
// an error message, or nothing. One of that name that is running already and records the same kind
// of events into the same file is left running; one that does not is reported, not replaced.
std::wstring startTraceFileSession(const TraceFileSession& s);

struct TraceReading {
    std::wstring error;   // nothing could be read, and why
    // Something was read, but not everything the files hold: a file that could not be opened or
    // broke off, events that could not be decoded. Not a reason to throw the files away.
    std::wstring incomplete;
};
// Reads the process starts and ends that trace files hold, in the order they happened. Files that
// do not exist are skipped.
TraceReading readProcessTrace(const std::vector<std::wstring>& etlFiles, std::vector<ProcLife>& out);

}   // namespace tw
