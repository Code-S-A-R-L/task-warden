#include "app/instance.h"

#include <utility>

#include "app/seams.h"
#include "core/fileinfo.h"
#include "core/hardening.h"
#include "core/install.h"
#include "core/process.h"
#include "core/resilience.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace app {

using namespace tw;

namespace {

constexpr int kNames = 4;   // names a copy can be registered under: the first that is free
// starts that can be answered at the same time (a key pressed again and again, impatiently)
constexpr int kLines = 16;
constexpr int kRounds = 20;   // how often enter() looks again when somebody was quicker
constexpr DWORD kRoundMs = 50;
constexpr ULONGLONG kUnsettledMs = 700;   // how long it waits for something that is just changing
constexpr ULONGLONG kConnectMs = 150;     // to get through to a name whose lines are all busy
constexpr ULONGLONG kRequestMs = 1000;    // a caller that has said nothing for this long is dropped
constexpr ULONGLONG kGoodbyeMs = 2000;    // ... and one that has not read its answer
constexpr DWORD kSayMs = 100;             // for the few bytes of an answer to fit into the pipe
constexpr DWORD kEndMs = 3000;            // for a process that was ended to be gone
constexpr DWORD kReleaseMs = 1000;        // for the listener to close its pipes
constexpr DWORD kProofMs = 1000;          // to find something out about another copy's file: the user is waiting

// What goes through the pipe. A fixed size, and nothing in it is trusted further than its meaning:
// who is speaking is known from the pipe, never from what it says.
constexpr u32 kMagic = 0x31495754;   // "TWI1": Task Warden, instances, version 1
enum class Say : u32 {
    ComeForward = 1,   // to the running copy
    Received = 2,      // from its listener, at once; `ms`: how long its window has left an earlier request unanswered
    Coming = 3,        // alive, and on its way: from its window, or while that is still being made
};
struct Message {
    u32 magic = kMagic;
    Say say = Say::ComeForward;
    u32 ms = 0;
};

// Pipe names are the same for the whole computer; a copy is looked for in its own session only.
std::wstring pipeName(int name) {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return format(L"\\\\.\\pipe\\%s%s.%lu.%d", product::kId, instanceSuffix().c_str(), session, name);
}

// `own` is this program's file. Is `other` the same, or what an update renamed it to?
bool sameProgram(std::wstring_view other, std::wstring_view own) {
    constexpr std::wstring_view kAside = L".old-";
    if (own.empty() || !startsWithI(other, own)) return false;
    const std::wstring_view rest = other.substr(own.size());
    if (rest.empty()) return true;
    return rest.size() > kAside.size() && startsWithI(rest, kAside) &&
           std::all_of(rest.begin() + (ptrdiff_t)kAside.size(), rest.end(),
                       [](wchar_t ch) { return iswxdigit(ch) != 0; });
}

// Is this the installed copy? The folder it is in takes an administrator's rights to change, so what
// is there and says that it is Task Warden was put there by somebody who may install it.
bool isInstalledCopy(const std::wstring& file) {
    BuildId id;   // (whichever it is: that it has one shows that the file is Task Warden)
    return sameProgram(file, installedExePath()) && buildOfFile(file, id);
}

// The answer to a question about somebody else's program file, which may lie on a share that does not
// answer: asked on a thread of its own. Nothing: there was no answer in time.
template <class T, class Work>
std::optional<T> inTime(Work work) {
    struct Answer {
        Handle given;
        T value{};
    };
    const auto answer = std::make_shared<Answer>();
    answer->given.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!answer->given) return std::nullopt;
    const bool asked = startDetached([answer, work = std::move(work)] {
        answer->value = work();
        SetEvent(answer->given.get());
    });
    if (!asked || WaitForSingleObject(answer->given.get(), kProofMs) != WAIT_OBJECT_0) return std::nullopt;
    return answer->value;
}

// Are this program and `file` signed with the same certificate? (Verifying also goes through Windows'
// cryptography, which on a damaged system may never answer.)
bool signedAsWeAre(const std::wstring& file) {
    const auto* headers =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const BYTE*>(&__ImageBase) + __ImageBase.e_lfanew);
    // this one is not signed at all
    if (!headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY].Size) return false;
    return inTime<bool>([file, own = exePath()] { return sameSigner(verifySignature(own), verifySignature(file)); })
        .value_or(false);
}

enum class Kinship {
    None,         // somebody else, or nothing shows for sure that it is not
    OtherBuild,   // this program for sure, from another file
    SameFile,
};
// (Both paths as the kernel tells them, so that a short name or a mapped drive on the command line
// this copy was started with makes no difference.)
Kinship kinshipOf(HANDLE process, const std::wstring& file) {
    if (!process || file.empty()) return Kinship::None;
    // A program confined to less than ordinary rights (a browser's sandbox) can start a copy of
    // this one and do with it as it likes. Such a copy speaks for nobody. When its rights cannot be
    // read it has more of them than this copy - unless this copy has them all.
    const Integrity level = processIntegrity(process);
    if (level == Integrity::Unknown ? isElevated() : level < Integrity::Medium) return Kinship::None;
    if (sameProgram(file, processImagePath(GetCurrentProcess()))) return Kinship::SameFile;
    return isInstalledCopy(file) || signedAsWeAre(file) ? Kinship::OtherBuild : Kinship::None;
}

}   // namespace

constinit SetOnce<std::wstring> seam::instanceSuffix;
std::wstring instanceSuffix() {
    return seam::instanceSuffix.get();
}

bool isCopyOfUs(HANDLE process) {
    return process && kinshipOf(process, processImagePath(process)) != Kinship::None;
}

// ================================================================ the running copy's side
// One thread that waits on all the lines of the pipe at once. It never touches the window, only
// posts to it: that it answers while the window does not is what tells a hung window from a copy
// that is merely hard to reach.
struct Instance::Listener {
    struct Line {
        enum class State { Dead, Listening, Reading, Asking, Closing } state = State::Dead;
        Handle pipe, event;
        OVERLAPPED io{};
        bool pending = false;   // the kernel has `io` and `in`: they must not be touched
        bool ok = false;        // how an operation went that was over at once
        Message in;
        u64 request = 0;       // Asking: the request the window has to answer
        ULONGLONG since = 0;   // when this state began
    };
    Line lines[kLines];
    Handle stop, answered, written, finished;

    std::mutex mu;   // guards what follows
    HWND target = nullptr;
    UINT message = 0;
    bool owed = false;            // somebody asked before there was a window
    u64 asked = 0, done = 0;      // requests posted to the window, and how many of them it has answered
    ULONGLONG waitingSince = 0;   // when the oldest unanswered one was posted (0: there is none)

    // ---- the listening thread
    void begin(Line& line, Line::State state) {
        line.state = state;
        line.since = GetTickCount64();
        line.pending = line.ok = false;
        line.io = OVERLAPPED{};
        line.io.hEvent = line.event.get();
        ResetEvent(line.event.get());
    }
    void listen(Line& line) {
        begin(line, Line::State::Listening);
        const BOOL now = ConnectNamedPipe(line.pipe.get(), &line.io);
        const DWORD err = now ? ERROR_PIPE_CONNECTED : GetLastError();
        if (err == ERROR_IO_PENDING) {
            line.pending = true;
        } else if (err == ERROR_PIPE_CONNECTED) {   // a caller was quicker than this call
            line.ok = true;
            SetEvent(line.event.get());
        } else {
            line.state = Line::State::Dead;   // (left alone: trying for ever would keep a processor busy)
        }
    }
    // Waits for what the caller sends. In the state Closing nothing is expected: it ends when the
    // caller has read its answer and hangs up.
    void read(Line& line, Line::State state) {
        begin(line, state);
        if (ReadFile(line.pipe.get(), &line.in, sizeof(line.in), nullptr, &line.io) ||
            GetLastError() == ERROR_IO_PENDING)
            line.pending = true;
        else
            SetEvent(line.event.get());
    }
    void abandon(Line& line) {
        if (!line.pending) return;
        DWORD ignored = 0;
        CancelIoEx(line.pipe.get(), &line.io);
        GetOverlappedResult(line.pipe.get(), &line.io, &ignored, TRUE);   // (cancelled, or finished just before)
        line.pending = false;
    }
    void hangUp(Line& line) {
        abandon(line);
        DisconnectNamedPipe(line.pipe.get());
        listen(line);
    }
    bool say(Line& line, Say what, u32 ms) {
        Message out;
        out.say = what;
        out.ms = ms;
        OVERLAPPED io{};
        io.hEvent = written.get();
        DWORD sent = 0;
        ResetEvent(written.get());
        if (!WriteFile(line.pipe.get(), &out, sizeof(out), nullptr, &io) && GetLastError() != ERROR_IO_PENDING)
            return false;
        // The pipe has room for the few bytes there are to say. If not, this caller does not read.
        if (WaitForSingleObject(written.get(), kSayMs) != WAIT_OBJECT_0) CancelIoEx(line.pipe.get(), &io);
        return GetOverlappedResult(line.pipe.get(), &io, &sent, TRUE) && sent == sizeof(out);
    }
    void answer(Line& line) {
        if (say(line, Say::Coming, 0))
            read(line, Line::State::Closing);
        else
            hangUp(line);
    }

    void onRequest(Line& line) {
        // the user wants this program now: whatever it is busy with, it is ahead of the others from
        // here on
        stayInFront();
        bool starting = false;
        u32 silent = 0;
        // (posting can fail: the window has gone, or its queue is full. No answer is the right
        // answer then)
        u64 request = ~0ull;
        {
            std::lock_guard lk(mu);
            if (waitingSince) silent = (u32)std::min<ULONGLONG>(GetTickCount64() - waitingSince, 0xFFFFFFFF);
            if (!target) {
                starting = owed = true;
            } else if (PostMessageW(target, message, 0, 0)) {
                request = ++asked;
                if (!waitingSince) waitingSince = GetTickCount64();
            }
        }
        if (!say(line, Say::Received, silent)) return hangUp(line);
        if (starting) return answer(line);   // no window yet: alive, and on screen in a moment
        begin(line, Line::State::Asking);
        line.request = request;
    }

    void onLine(Line& line) {
        bool ok = line.ok;
        DWORD got = 0;
        if (line.pending) {
            ok = GetOverlappedResult(line.pipe.get(), &line.io, &got, FALSE) != 0;
            line.pending = false;
        }
        if (ok && line.state == Line::State::Listening)
            read(line, Line::State::Reading);
        else if (ok && line.state == Line::State::Reading && got == sizeof(line.in) && line.in.magic == kMagic &&
                 line.in.say == Say::ComeForward)
            onRequest(line);
        else
            hangUp(line);   // it hung up, or does not speak our language
    }

    void run() {
        HANDLE waits[2 + kLines] = {stop.get(), answered.get()};
        for (int i = 0; i < kLines; ++i) {
            listen(lines[i]);
            waits[2 + i] = lines[i].event.get();
        }
        for (;;) {
            // Asleep for good while nobody is connected; a line in use has a limit.
            heartbeat();
            const bool talking = std::any_of(std::begin(lines), std::end(lines),
                                             [](const Line& l) { return l.state > Line::State::Listening; });
            const DWORD woke = WaitForMultipleObjects(2 + kLines, waits, FALSE, talking ? 250 : INFINITE);
            if (woke == WAIT_OBJECT_0 || woke == WAIT_FAILED) break;
            if (woke >= WAIT_OBJECT_0 + 2 && woke < WAIT_OBJECT_0 + 2 + kLines) onLine(lines[woke - WAIT_OBJECT_0 - 2]);
            u64 answeredUpTo = 0;
            {
                std::lock_guard lk(mu);
                answeredUpTo = done;
            }
            const ULONGLONG now = GetTickCount64();
            for (Line& line : lines) {
                if (line.state == Line::State::Asking && line.request <= answeredUpTo) answer(line);
                ULONGLONG limit = ~0ull;
                if (line.state == Line::State::Reading) limit = kRequestMs;
                // (the caller has given up by then)
                else if (line.state == Line::State::Asking)
                    limit = kAnswerMs + kRequestMs;
                else if (line.state == Line::State::Closing)
                    limit = kGoodbyeMs;
                if (now > line.since && now - line.since > limit) hangUp(line);
            }
        }
        for (Line& line : lines) {
            abandon(line);
            line.pipe.reset();   // (the name is free when the last one is closed)
        }
        SetEvent(finished.get());
    }

    static DWORD WINAPI thread(void* param) {
        const std::unique_ptr<std::shared_ptr<Listener>> self(static_cast<std::shared_ptr<Listener>*>(param));
        setThreadRole(ThreadRole::Interactive);
        (*self)->run();
        return 0;
    }
};

// Takes a name, if nobody has it. The first pipe of a name can only be made by one: of two copies
// that try at the same moment, one gets it.
Instance::Claim Instance::claim(int name) {
    auto l = std::make_shared<Listener>();
    ObjectSecurity security;   // the system, administrators and this user
    const std::wstring path = pipeName(name);
    for (int i = 0; i < kLines; ++i) {
        // Every line there can be is made here and kept: nobody can add one of their own.
        Listener::Line& line = l->lines[i];
        line.pipe.reset(CreateNamedPipeW(
            path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (i == 0 ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, kLines, 256, 256, 0,
            security.get()));
        if (!line.pipe) {
            const DWORD err = GetLastError();
            return err == ERROR_ACCESS_DENIED || err == ERROR_PIPE_BUSY ? Claim::Taken : Claim::Unable;
        }
        line.event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!line.event) return Claim::Unable;
    }
    l->stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    l->answered.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    l->written.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    l->finished.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!l->stop || !l->answered || !l->written || !l->finished) return Claim::Unable;
    auto theirs = std::make_unique<std::shared_ptr<Listener>>(l);
    // (The size is what is set aside, not what is used: the thread needs very little.)
    Handle thread(
        CreateThread(nullptr, 256 * 1024, Listener::thread, theirs.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!thread) return Claim::Unable;   // a name nobody answers for would be worse than none
    theirs.release();                    // (the thread's now)
    SetThreadDescription(thread.get(), L"" TW_PRODUCT_NAME L" summon listener");
    listener_ = std::move(l);
    return Claim::Yes;
}

void Instance::attach(HWND window, UINT message) {
    if (!listener_) return;
    std::lock_guard lk(listener_->mu);
    listener_->target = window;
    listener_->message = message;
    if (window && std::exchange(listener_->owed, false)) PostMessageW(window, message, 0, 0);
}

void Instance::acknowledge() {
    if (!listener_) return;
    {
        std::lock_guard lk(listener_->mu);
        listener_->done = listener_->asked;
        listener_->waitingSince = 0;
    }
    SetEvent(listener_->answered.get());
}

void Instance::release() {
    if (!listener_) return;
    const std::shared_ptr<Listener> l = std::exchange(listener_, nullptr);
    SetEvent(l->stop.get());
    // Should the thread not get to it in time, it still owns everything it uses and closes it later.
    WaitForSingleObject(l->finished.get(), kReleaseMs);
}

// ================================================================ the side of a copy that was just started
struct Instance::Peer {
    enum class State {
        Free,         // nobody has the name
        Stranger,     // somebody else has it
        OtherBuild,   // this program has it, running from another file: not asked yet
        Unclear,      // there was no getting through, or a copy of ours is just leaving
        Running,      // (a quiet start) a copy of ours has it
        Coming,       // a copy of ours, which answered
        Hung,         // a copy of ours, which was asked and did not react
    } state = State::Unclear;
    Handle process;
    std::wstring file;   // the program file of that process
    bool mayEnd = false;
};

// `otherBuilds`: also ask a copy that runs from another file than this one.
Instance::Peer Instance::ask(int name, bool quiet, bool otherBuilds) {
    using State = Peer::State;
    Peer peer;
    const std::wstring path = pipeName(name);
    Handle pipe;
    for (const ULONGLONG began = GetTickCount64(); !pipe;) {
        // Whoever is at the other end may learn who we are, not act as us.
        constexpr DWORD kHow = FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
        pipe.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, kHow, nullptr));
        if (pipe) break;
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY && GetTickCount64() - began < kConnectMs) {
            WaitNamedPipeW(path.c_str(), kRoundMs);
            continue;
        }
        if (err == ERROR_FILE_NOT_FOUND)
            peer.state = State::Free;
        else if (err != ERROR_PIPE_BUSY)
            peer.state = State::Stranger;   // (a copy of ours lets us in)
        return peer;
    }

    // Who made this pipe? The kernel knows; and while the process is held open here, its id cannot
    // come to mean another one.
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe.get(), &pid) || pid == GetCurrentProcessId()) return peer;
    constexpr DWORD kLook = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    peer.process.reset(OpenProcess(kLook | PROCESS_TERMINATE, FALSE, pid));
    peer.mayEnd = (bool)peer.process;
    if (!peer.process) {
        peer.process.reset(OpenProcess(kLook, FALSE, pid));
        if (!peer.process && GetLastError() == ERROR_INVALID_PARAMETER) return peer;   // it has just ended
    }
    if (peer.process) peer.file = processImagePath(peer.process.get());
    const Kinship kin = kinshipOf(peer.process.get(), peer.file);
    if (kin == Kinship::None || (kin == Kinship::OtherBuild && !otherBuilds)) {
        peer.state = kin == Kinship::None ? State::Stranger : State::OtherBuild;
        return peer;
    }
    if (quiet) {
        peer.state = State::Running;
        return peer;
    }

    // The user started this copy a moment ago, so Windows lets it take the foreground. That right
    // is handed on before the running copy is asked to use it.
    AllowSetForegroundWindow(pid);
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return peer;
    const ULONGLONG until = GetTickCount64() + kAnswerMs;
    Message out, in;
    // One message, sent or received whole before the time is up.
    enum class Moved { Yes, TooLate, Gone };
    auto transfer = [&](bool sending) {
        OVERLAPPED io{};
        io.hEvent = event.get();
        ResetEvent(event.get());
        const BOOL begun = sending ? WriteFile(pipe.get(), &out, sizeof(out), nullptr, &io)
                                   : ReadFile(pipe.get(), &in, sizeof(in), nullptr, &io);
        if (!begun && GetLastError() != ERROR_IO_PENDING) return Moved::Gone;
        const ULONGLONG now = GetTickCount64();
        const bool late = WaitForSingleObject(event.get(), now < until ? (DWORD)(until - now) : 0) != WAIT_OBJECT_0;
        if (late) CancelIoEx(pipe.get(), &io);
        DWORD moved = 0;
        if (GetOverlappedResult(pipe.get(), &io, &moved, TRUE) && moved == sizeof(Message)) return Moved::Yes;
        return late ? Moved::TooLate : Moved::Gone;
    };
    Moved moved = transfer(true);
    while (moved == Moved::Yes) {
        moved = transfer(false);
        if (moved != Moved::Yes) break;
        if (in.magic != kMagic) return peer;
        if (in.say == Say::Coming) {
            peer.state = State::Coming;
            return peer;
        }
        // Its listener has passed the request on. When its window has left an earlier one
        // unanswered for this long already, there is no need to sit the time out again.
        if (in.say == Say::Received && in.ms >= kAnswerMs) moved = Moved::TooLate;
    }
    // A line that went dead: the copy is just leaving, or has ended. Otherwise it was reached, and
    // neither its window nor (in a process that is frozen whole) its listener has answered.
    if (moved == Moved::TooLate && WaitForSingleObject(peer.process.get(), 0) == WAIT_TIMEOUT) peer.state = State::Hung;
    return peer;
}

// Somebody has a name who is not shown to be this program. When it says that it is, the user is told
// about it: they may have started it themselves.
void Instance::passOver(Peer& peer) {
    if (beside() || !peer.process || peer.file.empty()) return;
    const auto build = inTime<std::optional<BuildId>>([file = peer.file]() -> std::optional<BuildId> {
        BuildId id;
        return buildOfFile(file, id) ? std::optional<BuildId>(std::move(id)) : std::nullopt;
    });
    if (build && *build) beside_ = OtherCopy{std::move(peer.file), **build, std::move(peer.process)};
}

const OtherCopy* Instance::beside() {
    if (!beside_.process) return nullptr;
    if (WaitForSingleObject(beside_.process.get(), 0) == WAIT_TIMEOUT) return &beside_;
    beside_ = {};
    return nullptr;
}

Instance::Standing Instance::enter(bool quiet) {
    using State = Peer::State;
    bool stuck[kNames] = {};   // names of copies that neither react nor can be ended: not asked twice
    ULONGLONG unsettledSince = 0;
    for (int round = 0; round < kRounds; ++round) {
        int target = -1;         // the first name this copy could have
        bool changing = false;   // something is just changing: look again rather than decide
        bool otherBuild[kNames] = {};
        // A copy of the very file that was started is what was meant, if one runs; only then another
        // build of the program.
        for (const bool otherBuilds : {false, true}) {
            // From the last name to the first. One further on is only ever taken because those before
            // it were in other hands or their copy was stuck: the copy most likely to answer has the last.
            for (int name = kNames - 1; name >= 0; --name) {
                if (stuck[name] || otherBuild[name] != otherBuilds) continue;
                Peer peer = ask(name, quiet, otherBuilds);
                switch (peer.state) {
                    case State::Running: return Standing::AlreadyThere;
                    case State::Coming: return Standing::HandedOver;
                    case State::Free: target = name; break;
                    case State::Unclear: changing = true; break;
                    case State::OtherBuild: otherBuild[name] = true; break;
                    case State::Stranger: passOver(peer); break;
                    case State::Hung:
                        // Take its place, the way the original Task Manager never left anybody without
                        // one. (Another copy started at the same moment may be doing the same;
                        // whichever comes second finds it gone.)
                        if (peer.mayEnd && TerminateProcess(peer.process.get(), 1))
                            WaitForSingleObject(peer.process.get(), kEndMs);
                        if (WaitForSingleObject(peer.process.get(), 0) == WAIT_OBJECT_0) {
                            changing = true;
                            unsettledSince = 0;
                        } else {
                            stuck[name] = stuckCopyLeft_ = true;
                        }
                        break;
                }
            }
        }
        // Something unsettled gets a moment. It settles at once when a copy was leaving or has just
        // been ended, and never when somebody keeps all the lines of a name busy: such a name is
        // then passed over like a stranger's.
        if (changing) {
            const ULONGLONG now = GetTickCount64();
            if (!unsettledSince) unsettledSince = now;
            if (now - unsettledSince < kUnsettledMs) {
                Sleep(kRoundMs);
                continue;
            }
        }
        if (target < 0) return Standing::OnItsOwn;
        switch (claim(target)) {
            case Claim::Yes: return Standing::Registered;
            case Claim::Unable: return Standing::OnItsOwn;
            // free a moment ago: another copy was started at the same time. Asked again, it answers
            case Claim::Taken: break;
        }
        Sleep(kRoundMs);
    }
    return Standing::OnItsOwn;
}

}   // namespace app
