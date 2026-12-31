// Process history: every process that starts is written down and kept after it has gone, with who
// started it, so that "where did that come from?" has an answer after the fact.
//
// Two sources feed it:
//   - kernel process events (EventTracer), which report a process the moment it is created. Nothing
//     is missed, however short-lived. Starting a kernel trace needs administrator rights.
//   - the sampler's snapshots, which show the processes alive when a sample is taken (once a second
//     by default). That works without any rights, and misses whatever starts and ends between two
//     samples. It also fills in details the kernel event does not carry.
//
// This header is the recorder, and brings the rest along:
//   core/history_record.h     what is known of one process
//   core/history_origin.h     working out what started it
//   core/history_store.h      the files (and core/history_format.h, the lines in them)
//   core/history_analysis.h   who started whom; programs that keep starting others
//   core/history_running.h    which recorded processes still run, and what ending a tree would end
//   core/history_export.h     searching, showing, CSV and JSON
//   core/history_action.h     switching off what starts a program: the only part that changes the system
#pragma once

#include "core/history_action.h"
#include "core/history_analysis.h"
#include "core/history_export.h"
#include "core/history_origin.h"
#include "core/history_record.h"
#include "core/history_running.h"
#include "core/history_store.h"

namespace tw {

class EventTracer;   // core/etw.h
struct ProcLife;
struct Snapshot;   // core/process.h

class ProcessHistory {
public:
    // A process that was asked itself.
    struct Alive {
        u64 created = 0;   // FILETIME
        std::wstring path;
        Integrity integrity{};
    };
    // The kernel trace, as far as the recorder asks it anything.
    class Trace {
    public:
        virtual ~Trace() = default;
        virtual bool running() const = 0;
        virtual u64 eventsLost() const = 0;
        // The process that had this id at that moment (FILETIME): its program file, and its name. "" when not known.
        virtual std::wstring processImagePath(u32 pid, u64 time) const = 0;
        virtual std::wstring processName(u32 pid, u64 time) const = 0;
    };
    // A program file, as far as it can be told without reading it.
    struct ProgramFile {
        bool there = false;   // false: it is gone, or may not be looked at
        // tells this file as it is now from every other, and from itself once it has been changed
        std::wstring state;
        u64 size = 0;      // bytes
        u64 changed = 0;   // FILETIME: when it was last written, or put there
    };
    struct CheckedFile {
        SignState sign{};
        std::wstring signer, sha256;   // (the hash is empty when it could not be read to its end)
    };
    // Where the recorder gets its facts about the machine. Left empty, from Windows; a test gives
    // answers of its own.
    struct Sources {
        std::function<u64()> now;   // FILETIME
        // on a clock that is never set: what waits, waits by it
        std::function<double()> seconds;
        std::function<bool(u32 pid, Alive& out)> process;               // the process that has this id now
        std::function<std::wstring(const std::wstring& sid)> account;   // "DOMAIN\name"
        std::function<std::vector<StartupItem>()> startupEntries, scheduledTasks;
        std::function<ProgramFile(const std::wstring& path)> programFile;
        // reads all of it
        std::function<CheckedFile(const std::wstring& path, const std::function<bool()>& giveUp)> check;
        // empty: the tracer that start() is given, if any
        std::shared_ptr<const Trace> trace;
    };
    struct Config {
        // where the history files are; empty: in memory only. What is there is read back even when
        // nothing is to be written
        std::wstring dir;
        bool keepOnDisk = true;   // write to them
        bool sweep = false;       // delete files that are older than keepDays, and the oldest ones beyond maxDiskMb
        u32 keepDays = 7;         // 0: whatever their age
        // all files together, today's included: without `sweep` nothing is written beyond this. 0:
        // no limit
        u32 maxDiskMb = 64;
        // in memory: beyond this the oldest that have ended are dropped. What still runs never is.
        // 0: no limit
        u32 maxRecords = 20000;
        // signer and hash of each program file (put off while the machine is short of resources)
        bool checkFiles = true;
        // read the files, never write or delete them (a second reader beside the program that keeps
        // them)
        bool readOnly = false;
        bool ownThreads = true;   // false: nothing happens by itself, the caller takes each step (see step)
        Sources sources;
    };

    ProcessHistory();
    ~ProcessHistory();
    ProcessHistory(const ProcessHistory&) = delete;
    ProcessHistory& operator=(const ProcessHistory&) = delete;

    // Loads what the files hold and starts recording. Only one recorder at a time writes to a
    // folder: a second one keeps its records in memory, says so in status(), and takes over when
    // the first has gone.
    // With a tracer, its process events come here (it gets a listener, until stop()), and it is
    // asked for the program path of processes that had gone before they could be asked themselves.
    // (When somebody else has a listener there, the history goes by samples alone, and status() says so.)
    // It has to exist until stop() has returned. Whether and when it runs is the caller's affair.
    // stop() may be called from another thread while start() is still reading: start() then gives
    // up, and nothing is started behind its back. After stop(), start() begins anew.
    void start(const Config& config, EventTracer& tracer);
    // Without one (null), or with one whose listener the caller has connected to onLife() itself.
    void start(const Config& config, const EventTracer* tracer);
    // Records the events that have arrived, writes what is waiting, and ends. Takes at most a few
    // seconds: a call into Windows that does not come back is left to itself.
    void stop();
    bool accepting() const;   // started and not stopping: records can be added
    // Takes effect at once. `dir`, `readOnly`, `ownThreads` and `sources` stay what start() was given.
    void configure(const Config& config);
    Config config() const;

    struct Status {
        bool saving = false;        // what is recorded reaches the files
        bool otherWriter = false;   // ... not, because another copy keeps the history in this folder
        std::wstring problem;       // why not (or why the files could not be read); empty when nothing is wrong
        u64 eventsLost = 0;         // process events that arrived faster than they could be recorded
        u64 linesLost = 0;          // facts that never reached the files
        u64 itemsFailed = 0;        // events or look-ups given up because of an error (out of memory)
        HistoryReadResult read;     // what start() found in the files
    };
    Status status() const;

    void onSnapshot(const Snapshot& snap);   // any thread
    void onLife(const ProcLife& life);       // the trace thread
    // Adds what a recorded trace holds (the boot-time trace): process starts and ends in the order
    // they happened, from before this program was running. `added`: how many processes the history
    // did not know. False: it was not taken, or not all of it - the history is not running, it is
    // stopping, or it cannot write what it is told to write. The trace must then be kept and given
    // again later (what was taken already is recognised).
    bool importTrace(const std::vector<ProcLife>& lives, size_t& added);

    u64 revision() const;   // changes whenever a record does
    // Kernel events are arriving and none has been lost since the trace began: every start is seen.
    bool exactCapture() const;
    size_t count() const;
    // The records, in the order they were learned of. A record is never changed once handed out; a
    // change makes a new one under the same id.
    using Shared = std::shared_ptr<const ProcRecord>;
    std::vector<Shared> snapshotRecords() const;
    Shared record(u64 id) const;                        // null: there is none
    std::vector<AncestryStep> ancestry(u64 id) const;   // the process itself first, then upwards
    std::vector<MotherGroup> mothers() const;
    // Forgets everything, the files included. Returns an error message when files are left (or when
    // they are another copy's, and then nothing is forgotten), or nothing.
    std::wstring clear();
    // Waits (at most 20 seconds) until everything that has arrived is recorded and described, and
    // is in the files if it is meant to be. Checks of program files are not waited for. False: not
    // everything is.
    bool flush();
    // For a history without threads of its own (Config::ownThreads): does the next thing that is due by
    // Sources::seconds - records one event, describes or checks one process, writes what waits. False:
    // nothing is due. A test drives it like this: nothing depends on how fast the computer is.
    bool step();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;   // (shared with its threads, one of which may be stuck in a call into Windows)
};

}   // namespace tw
