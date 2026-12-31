// The processes the live kernel trace (core/etw.cpp) has seen, each as itself: Windows gives the id
// of a process that has ended to a new one, often within minutes, so nothing that is kept about a
// process may be kept under its id alone. An id leads to its present owner; an id and a moment
// lead to whoever had it then.
#pragma once

#include <deque>

#include "core/etw.h"

namespace tw {

// Not synchronised.
class TracedProcesses {
public:
    struct Process {
        u32 pid = 0;
        u32 serial = 0;                    // never 0, never the same for two processes
        u64 started = 0;                   // FILETIME; 0: before the trace began, and when is not known
        u64 ended = 0;                     // 0: it is running
        u64 firstSeen = 0, lastSeen = 0;   // the first and the latest event about it
        bool listed = false;               // it was running when the trace began
        std::wstring name;                 // the short name the kernel logs
        std::wstring image;                // the full path of its program file
        u8 imagesToLookAt = 0;             // how many of its next image loads may still be that of the program file
        TraceIo io;
    };

    void start(u32 pid, u64 when, const std::wstring& name);
    // One that was running already when the trace began. `created` is 0 when that is not known.
    void running(u32 pid, u64 created, u64 when, const std::wstring& name);
    void end(u32 pid, u64 when);

    // The program file of a process is among the first images it loads: normally the very first,
    // but that event can be lost, and then the first one seen is some DLL.
    bool wantsImage(u32 pid) const;
    void image(u32 pid, const std::wstring& path);

    // The totals to add to for something that happened at `when`. Id 0 stands for "nobody known".
    TraceIo& io(u32 pid, u64 when);

    // Which process has the id now: 0 when none that is known. And whether it still is that one.
    u32 serialOf(u32 pid) const;

    const Process* at(u32 pid, u64 when) const;   // the one that had the id then; null: not known

    const std::unordered_map<u32, Process>& present() const { return present_; }
    const std::deque<Process>& gone() const { return gone_; }   // the last few hundred, the oldest first

private:
    Process& enter(u32 pid, u64 when);
    void retire(std::unordered_map<u32, Process>::iterator it, u64 when);

    std::unordered_map<u32, Process> present_;
    std::deque<Process> gone_;
    u32 lastSerial_ = 0;
};

}   // namespace tw
