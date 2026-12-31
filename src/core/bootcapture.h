// Capture from boot: Windows itself records every process start and end into a small trace file
// from the moment it starts - before any service or sign-in program runs, and whether or not Task
// Warden is running. An elevated copy of Task Warden later reads the file into the process history.
//
// How it is done, and why this way (the alternatives were a service of our own, or an entry that
// starts a recorder at sign-in):
//   - A boot-time trace session ("AutoLogger") is a registry entry that tells the kernel to start
//     a trace session while it starts up. Nothing of ours runs: no service with SYSTEM rights
//     that could be attacked or could fail, no program that has to win a race against the things
//     it is meant to catch. A sign-in entry starts after the first sign-in programs, a service
//     after the first services; the kernel's own session is there before either.
//   - It costs a fixed amount of disk (the files are rings: see bootCaptureMaxMb) and no memory
//     or processor time of ours.
//
// Its limits:
//   - Turning it on or off, and reading what it recorded, need administrator rights (the trace
//     holds every account's command lines, so the file is not made readable to everyone).
//   - A ring forgets its oldest events once it is full.
//   - Each start of Windows begins a new ring in the place of the last one. What a session of
//     Windows recorded has to be read by an elevated copy of Task Warden in that same session;
//     what nobody has read when Windows starts again is gone. ("Fast startup" is no such start.)
//   - Command lines are recorded on Windows 11 and Windows Server 2022 or later; on older versions
//     the full path, parent, times and exit code.
//
// Building or running the program registers nothing: the capture is switched on in Settings. Once
// it is on, every start of the program looks at its state, and one with administrator rights reads
// what has been recorded, for which it stops the sessions for a moment and starts them again.
#pragma once

#include "core/machine.h"

namespace tw {

class ProcessHistory;   // core/history.h
struct ProcLife;        // core/etw.h

// The sessions the capture consists of.
enum BootSession : size_t {
    BootMain,           // starts and ends with full paths, on every Windows: without it there is no capture
    BootKernelEvents,   // the kernel's own events, for the command lines
    BootSessionCount
};

struct BootCaptureState {
    bool on = false;             // registered to start with Windows
    bool commandLines = false;   // the session that records command lines is registered too
    struct Session {
        std::wstring name, file;
        bool registered = false;   // completely: Windows starts it, into this file, with its event source
        // Windows is told to start it, but the rest is missing or different. Turning the capture on
        // or off puts that right
        bool incomplete = false;
        bool running = false;   // only an elevated copy can tell
        bool statusKnown = false;
        u32 lastStartError = 0;   // how starting it went when Windows last started (a Win32 error code; 0: fine)
        u64 fileBytes = 0;
    };
    std::array<Session, BootSessionCount> sessions;   // by BootSession
};
BootCaptureState bootCaptureState();
// Why this copy cannot say whether the sessions are running, nor read what they have recorded (it takes
// administrator rights); empty: it can.
std::wstring bootCaptureRefusal();
// the most the trace files take on disk, together (the rings, and one ring each set aside while it
// is read)
u32 bootCaptureMaxMb();

// For a process that has administrator rights: registers the sessions and starts them now (so
// recording begins without a restart), or stops and removes them and deletes their files. Each
// appends what it did to `log` and returns an error message, or nothing. Turning it on either
// works or leaves it off; turning it off says what could not be removed.
std::wstring setBootCapture(bool on, std::vector<std::wstring>& log);
// From an ordinary process: Windows is asked for administrator rights. Blocks while the question is
// on screen: call from a background thread.
std::wstring setBootCaptureFromHere(bool on, std::vector<std::wstring>& log);

// Reads what the sessions have recorded into the history (and lets them carry on recording).
// Needs administrator rights. `added`: how many processes the history did not know. Returns what
// went wrong, or nothing; something can have been added all the same.
//
// Nothing recorded is lost on the way: a session's file is set aside under another name while the
// session carries on with a new ring, and is deleted only once the history has taken all of it and
// written it down. If that does not happen - the history is stopping, the program is closed, the
// file cannot be read, or only in part - the file stays and the next import begins with it. (A file
// that cannot be read the second time either is let go.) One import runs at a time, across all
// copies of the program; a second one is told so.
std::wstring importBootCapture(ProcessHistory& history, size_t& added);

// The way to see on a given machine what the capture records: runs sessions made exactly like the
// boot-time ones (under names of their own, with files of their own beside the real ones) for
// `seconds` (at most ten minutes), or until `cancelled` (may be empty; asked ten times a second)
// says so, then reads them back and deletes the files. Registers nothing. Needs administrator
// rights. Returns what went wrong, or nothing; `out` holds what could be read all the same.
std::wstring bootCaptureTrial(u32 seconds, std::vector<ProcLife>& out, const std::function<bool()>& cancelled = {});

}   // namespace tw
