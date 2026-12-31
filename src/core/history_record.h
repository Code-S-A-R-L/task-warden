// One process as the process history knows it: when it ran, who started it, how that is known, and
// how it ended. Facts only: recording them is in core/history.h, storing them in core/history_store.h.
#pragma once

#include "core/common.h"

namespace tw {

enum class Integrity : u8;   // core/process.h
enum class SignState : u8;   // core/fileinfo.h

constexpr u64 kFileTimeSecond = 10'000'000;   // FILETIME units in a second

// What really set a process going. The parent Windows records is often only a broker (the service
// manager, the Task Scheduler, a COM launcher, Explorer); this names what stood behind it.
enum class OriginKind : u8 {
    Unknown,         // nothing recorded: its parent was gone before the history began
    Parent,          // an ordinary program started it
    Shell,           // the Windows shell: Start menu, taskbar, desktop, a double-click
    StartupEntry,    // a Run key or Startup folder entry, at sign-in
    Service,         // the Service Control Manager, as a service
    ScheduledTask,   // the Task Scheduler
    Wmi,             // WMI (Win32_Process.Create)
    ComServer,       // COM started it as a server for some client
    PackagedApp,     // activation of a packaged (Store) app
    Elevation,       // a User Account Control prompt
    SignIn,          // part of signing in or of Windows starting
    Count
};
const wchar_t* originKindName(OriginKind k);

// Something registered with Windows that starts programs by itself, and that can be switched off.
struct OriginEntry {
    enum class Kind : u8 { None, Service, Task, Startup, Count };
    Kind kind = Kind::None;
    std::wstring where;   // a task's folder, a startup entry's location; empty for a service
    std::wstring name;
    bool empty() const { return kind == Kind::None; }
    bool operator==(const OriginEntry&) const = default;
};
// Is this what such an entry can look like? (What is read from a file could be anything.)
bool wellFormed(const OriginEntry& e);

struct ProcOrigin {
    // what started it has been looked into (kind Unknown then means: it could not be told)
    bool described = false;
    OriginKind kind = OriginKind::Unknown;
    // the service, task, startup entry, COM class, app or program, when there is one to name
    std::wstring name;
    // the entry that started it, as Windows named it at the time. What is done about it is decided
    // from what is registered at that moment, never from this alone (see disableOriginEntry).
    OriginEntry target;
    // besides the one named: services in the same process, or tasks that run the same program
    u32 others = 0;
    std::wstring parentName;      // the recorded parent's program, when the history has a record of it
    std::wstring parentCommand;   // the beginning of what the parent was run as, when that is a script host
    // all of that as a sentence for a person (originSentence). Made from the above, never stored
    std::wstring detail;

    // `target` as one text, for exports: "service|<name>", "task|<folder>|<name>", "startup|<location>|<name>".
    std::wstring entryText() const;
};
bool sameFacts(const ProcOrigin& a, const ProcOrigin& b);
std::wstring originLabel(const ProcOrigin& o);   // for a column: "Service: Spooler", "Windows shell"

// How a process ended, as far as the history can tell.
enum class EndKind : u8 {
    Running,       // it has not ended
    Exact,         // the kernel reported it: `end` is the moment
    Approximate,   // it was gone at a sample: it ended shortly before `end`
    NotSeen,       // it was gone when the history was next looked at. When it ended is not known, and `end` is 0
    Count
};

struct ProcRecord {
    // made from `start` and `pid` when the record is made (recordId), and never changed after that
    u64 id = 0;
    u32 pid = 0;
    u32 ppid = 0;                  // the parent Windows recorded
    u64 start = 0;                 // FILETIME (UTC): the creation time Windows keeps for the process ...
    bool startFromEvent = false;   // ... or, when it was gone before it could be asked, the time of the kernel's event,
                                   // which can lie a little beside it. So: compare with startedAt(), not with ==
    u64 end = 0;                   // FILETIME (UTC), when that is known: see EndKind
    EndKind endKind = EndKind::Running;
    u64 parentId = 0;      // the parent's record, when the history has it
    u64 parentStart = 0;   // when the process that held the parent's id at that time had started; 0: not known.
                           // Tells the real parent from a later process that was given the same id.
    u32 creatorPid = 0;    // set when the process that made the call is not the recorded parent
    std::wstring creatorName;
    u32 session = 0;
    bool hasExitCode = false;
    u32 exitCode = 0;
    bool exact = false;      // the start was reported as it happened; false: it was found at a sample
    bool fromBoot = false;   // read from the boot-time trace
    Integrity integrity{};   // (Unknown, until something is known)
    std::wstring name;       // file name of the program
    std::wstring path;       // its full path, when known
    // the path was read off the command line, which can say anything: good for showing only
    bool pathGuessed = false;
    std::wstring commandLine;
    std::wstring user;   // DOMAIN\name, or the SID when it has no name here
    SignState sign{};    // of the file that was at `path` when it was looked at (Unknown: nobody has) ...
    std::wstring signer;
    std::wstring sha256;   // ... in lower-case hex; empty when it could not be read ...
    // ... and that file was written after the process had started: it may not be what ran
    bool fileChanged = false;
    ProcOrigin origin;

    bool isEnded() const { return endKind != EndKind::Running; }
    bool isEndApprox() const { return endKind == EndKind::Approximate || endKind == EndKind::NotSeen; }
    bool endNotSeen() const { return endKind == EndKind::NotSeen; }

    // How long it has run: until its end, or until `now` while it runs. Nothing when nobody saw it
    // end. A clock that was set back gives 0, not a negative time.
    std::optional<double> lifetime(u64 now) const;

    // Is this the record of the process with this id that was created at that time?
    bool startedAt(u64 createTime) const;
};

u64 recordId(u64 start, u32 pid);
const wchar_t* signStateName(SignState s);   // "valid", "not signed", ... ("not checked" for Unknown)

// What is known of the origin of `r`, in words ("Started by the Service Control Manager as the
// service Spooler."). Empty as long as nobody has looked into it.
std::wstring originSentence(const ProcRecord& r);

namespace hist {

// Text that comes from other programs is kept up to this many characters; what is longer is cut
// and ends in an ellipsis. (A command prompt itself takes no more than 8,191.)
constexpr size_t kCommandLineChars = 8191, kPathChars = 4096, kNameChars = 512, kExcerptChars = 200;
std::wstring cutText(std::wstring text, size_t longest);   // (NUL characters become blanks)
void cutTexts(ProcRecord& r);

}   // namespace hist
}   // namespace tw
