// Trace sessions as the tracing code uses them (the live kernel trace in core/etw.cpp, the
// recorded ones in core/tracefile.cpp and core/bootcapture.cpp): one way to fill in the structure
// Windows wants, owner objects that stop and close what they started, and the names by which the
// sessions of different copies of this program are told apart.
//
// A trace session belongs to the machine, not to the process that started it: it is visible to
// every program under its name, and it goes on when its process ends without stopping it. Several
// copies of this program may trace at the same time (the window, the rescue screen's copy, `tw
// trace`), so each session they start for themselves carries the process id of its copy in its
// name. A copy never stops the session of another copy that is alive; what a copy that is gone has
// left behind is found by that name and stopped (stopLeftoverTraceSessions).
#pragma once

#include "core/common.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <evntrace.h>
#include <evntcons.h>
// clang-format on

namespace tw {

// Room for each of the two names Windows writes back: the most it documents for either.
constexpr u32 kTraceNameChars = 1024;

// EVENT_TRACE_PROPERTIES with room for the session's name and the name of its file behind it.
class TraceProperties {
public:
    TraceProperties();
    EVENT_TRACE_PROPERTIES* get() { return reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf_.data()); }
    const EVENT_TRACE_PROPERTIES* get() const { return reinterpret_cast<const EVENT_TRACE_PROPERTIES*>(buf_.data()); }
    EVENT_TRACE_PROPERTIES* operator->() { return get(); }
    const EVENT_TRACE_PROPERTIES* operator->() const { return get(); }

    void withoutFile() { get()->LogFileNameOffset = 0; }   // for starting or changing a real-time session
    bool setFile(const std::wstring& path);                // false: longer than Windows takes
    // What Windows wrote back.
    std::wstring sessionName() const;
    std::wstring file() const;
    // Whatever the session could not deliver, as a number of events: a lost buffer held many, but
    // nobody knows how many, and counts as one.
    u64 lost() const { return (u64)get()->EventsLost + get()->RealTimeBuffersLost + get()->LogBuffersLost; }

private:
    // In the object itself, so that a session can still be stopped when there is no memory left.
    alignas(EVENT_TRACE_PROPERTIES)
        std::array<BYTE, sizeof(EVENT_TRACE_PROPERTIES) + 2 * kTraceNameChars * sizeof(wchar_t)> buf_{};
};

// By name. Each returns a Win32 error code: ERROR_SUCCESS, ERROR_WMI_INSTANCE_NOT_FOUND when there
// is no such session, or why Windows refused. `out` (may be null) gets the session's state.
u32 stopTraceSession(const std::wstring& name, TraceProperties* out = nullptr);
u32 queryTraceSession(const std::wstring& name, TraceProperties& out);
u32 flushTraceSession(const std::wstring& name);   // hands over what is still in the session's buffers

// A session this process started. It is stopped when the object goes.
class TraceSession {
public:
    TraceSession() = default;
    ~TraceSession();
    TraceSession(const TraceSession&) = delete;
    TraceSession& operator=(const TraceSession&) = delete;

    // `sharedName`: the name is not ours alone (Windows' "NT Kernel Logger"), so once the session
    // is known to have ended, one of that name is somebody else's.
    u32 start(const std::wstring& name, TraceProperties& properties, bool sharedName = false);
    u32 stop(TraceProperties* out = nullptr);
    void forget() { handle_ = 0; }   // it has ended already: there is nothing to stop
    explicit operator bool() const { return handle_ != 0; }
    TRACEHANDLE handle() const { return handle_; }
    const std::wstring& name() const { return name_; }

private:
    TRACEHANDLE handle_ = 0;
    std::wstring name_;
    bool shared_ = false;
};

// An open trace, live or from a file. It is closed when the object goes; closing it also makes
// ProcessTrace, on whatever thread that runs, come to an end.
class TraceConsumer {
public:
    TraceConsumer() = default;
    ~TraceConsumer() { close(); }
    TraceConsumer(TraceConsumer&& o) noexcept : handle_(o.handle_) { o.handle_ = INVALID_PROCESSTRACE_HANDLE; }
    TraceConsumer& operator=(TraceConsumer&&) = delete;

    // False: GetLastError() says why.
    bool openLive(const std::wstring& session, PEVENT_RECORD_CALLBACK onEvent, PEVENT_TRACE_BUFFER_CALLBACKW onBuffer,
                  void* context);
    // `bufferBytes` (may be null) receives the size of the pieces the file was written in, by its header.
    bool openFile(const std::wstring& file, PEVENT_RECORD_CALLBACK onEvent, void* context, u32* bufferBytes = nullptr);
    void close();
    TRACEHANDLE handle() const { return handle_; }

private:
    bool open(EVENT_TRACE_LOGFILEW& log);
    TRACEHANDLE handle_ = INVALID_PROCESSTRACE_HANDLE;
};

// ---------------------------------------------------------------- whose session is it
// The sessions a copy of this program starts for itself, for as long as it runs. (The boot-time
// sessions are not among them: they belong to the machine and have one fixed name each.)
enum class OwnSession : u8 { KernelTrace, NameRundown, BootTrial, BootTrialKernel, Count };

struct SessionIdentity {
    // a fixed prefix and the id of this process (a second one of the kind gets ".2" behind it, and
    // so on)
    std::wstring name;
    GUID guid{};   // tells the kind, and when this process started: with its id that is this process and no other
};
// A name and a GUID no other session has. Every call returns a different pair.
SessionIdentity newSessionIdentity(OwnSession kind);

// True when `name` is a name newSessionIdentity() makes and the process it was made for is no
// longer running. False for every other name, and whenever that cannot be told.
bool sessionOwnerIsGone(const std::wstring& name);

// Stops the sessions that copies of this program left running when they ended without stopping them
// (a crash, or somebody ended the process). The sessions of copies that are still alive, and
// everybody else's, are left alone. Needs administrator rights; without them it finds nothing.
// Returns how many it stopped. For the start of a trace, and for whoever outlives a crashed copy.
u32 stopLeftoverTraceSessions();

}   // namespace tw
