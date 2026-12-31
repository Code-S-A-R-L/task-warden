#include "core/machine_elevation.h"

#include <shellapi.h>

#include "core/hardening_objects.h"
#include "core/machine.h"
#include "core/machine_com.h"
#include "core/set_once.h"

namespace tw {

// Windows grants administrator rights to a new process, not to this one: a copy of this program is
// started elevated to do the part that needs them.
//
// It reports back through a pipe that this process makes. A pipe, not a file: the elevated copy must
// never write to a path it was handed on its command line - whoever starts it could then point an
// administrator's file write wherever they liked. The pipe has a name nobody can have taken before
// it, lets in the system and administrators only (not this user's own unelevated programs either),
// and what arrives is accepted only from the very process that was started: anybody else who gets
// through is sent away, and the wait goes on.
namespace {

constinit SetOnce<std::wstring> g_reportPipe;   // the elevated copy: the pipe the copy that started it listens on

const wchar_t kPipePrefix[] = L"\\\\.\\pipe\\";
// how long the elevated copy is waited for, from its start to its end
constexpr DWORD kElevatedLimitMs = 5 * 60 * 1000;
constexpr DWORD kPipeBusyLimitMs = 10 * 1000;   // how long that copy tries to get through to a pipe that is taken,
// and how long, once through, for the report to be taken off its hands
constexpr DWORD kPipeWriteLimitMs = 5 * 1000;

// The report as it goes through the pipe: this, then the error text, then the log, a line each.
struct ReportHead {
    u32 magic;
    u32 failed;
    u32 errorBytes;
    u32 logBytes;
};
constexpr u32 kReportMagic = 0x31525754;    // "TWR1"
constexpr size_t kReportLimit = 1u << 20;   // (a report is a few lines)

std::wstring pipeStem() {
    return std::wstring(product::kId) + L"-report-";
}

std::string packReport(const std::vector<std::wstring>& log, const std::wstring& error) {
    std::wstring lines;
    for (auto& line : log)
        lines += line + L"\n";
    std::string text = narrow(error), rest = narrow(lines);
    text.resize(std::min<size_t>(text.size(), 64 * 1024));
    rest.resize(std::min(rest.size(), kReportLimit - sizeof(ReportHead) - text.size()));
    const ReportHead head{kReportMagic, error.empty() ? 0u : 1u, (u32)text.size(), (u32)rest.size()};
    return std::string(reinterpret_cast<const char*>(&head), sizeof(head)) + text + rest;
}

// False unless `bytes` is one whole report.
bool unpackReport(const std::string& bytes, bool& failed, std::wstring& error, std::vector<std::wstring>& log) {
    ReportHead head;
    if (bytes.size() < sizeof(head)) return false;
    memcpy(&head, bytes.data(), sizeof(head));
    const std::string_view body = std::string_view(bytes).substr(sizeof(head));
    if (head.magic != kReportMagic || (u64)head.errorBytes + head.logBytes != body.size()) return false;
    failed = head.failed != 0;
    error = widen(body.substr(0, head.errorBytes));
    log = split(widen(body.substr(head.errorBytes)), L'\n');
    return true;
}

struct Deadline {
    const u64 at;
    explicit Deadline(DWORD ms) : at(GetTickCount64() + ms) {}
    DWORD left() const {
        const u64 now = GetTickCount64();
        return now < at ? (DWORD)(at - now) : 0;
    }
};

// This end of the pipe, with one request at a time under way on it. A request that is given up is
// cancelled, and the cancellation waited for: until then the kernel may still write into `io_`.
class ReportPipe {
public:
    ~ReportPipe() { cancel(); }

    // Empty on success, else what went wrong.
    std::wstring create(const std::wstring& name) {
        ObjectSecurity security(Admit::Administrators);
        if (!security.valid()) return L"the pipe for its report could not be protected";
        ready_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!ready_) return errorMessage(GetLastError());
        pipe_.reset(CreateNamedPipeW((kPipePrefix + name).c_str(),
                                     PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0,
                                     64 * 1024, 0, security.get()));
        if (!pipe_ || !listen()) return errorMessage(GetLastError());
        return {};
    }

    // Waits for the process `child` to connect and reads what it writes until it closes its end. False
    // when it ended, or the time was up, before a whole report could be read.
    bool receive(HANDLE child, const Deadline& deadline, std::string& bytes) {
        for (;;) {
            // (in this order: a child that has reported and ended has reported)
            const HANDLE either[2] = {ready_.get(), child};
            if (WaitForMultipleObjects(2, either, FALSE, deadline.left()) != WAIT_OBJECT_0) return false;
            DWORD ignored = 0;
            if (!finish(ignored)) return false;
            ULONG client = 0;
            if (GetNamedPipeClientProcessId(pipe_.get(), &client) && client == GetProcessId(child))
                return readAll(deadline, bytes);
            DisconnectNamedPipe(pipe_.get());
            if (!listen()) return false;
        }
    }

private:
    bool listen() {
        start();
        if (ConnectNamedPipe(pipe_.get(), &io_)) return true;
        const DWORD why = GetLastError();
        if (why == ERROR_IO_PENDING) return true;
        pending_ = false;
        return why == ERROR_PIPE_CONNECTED && SetEvent(ready_.get());   // (it was there before we asked)
    }

    bool readAll(const Deadline& deadline, std::string& bytes) {
        std::vector<char> buf(16 * 1024);
        while (bytes.size() <= kReportLimit) {
            start();
            DWORD got = 0;
            if (!ReadFile(pipe_.get(), buf.data(), (DWORD)buf.size(), nullptr, &io_) &&
                GetLastError() != ERROR_IO_PENDING) {
                pending_ = false;
                return GetLastError() == ERROR_BROKEN_PIPE;   // the other end is closed: that was all
            }
            if (WaitForSingleObject(ready_.get(), deadline.left()) != WAIT_OBJECT_0) return false;
            if (!finish(got)) return GetLastError() == ERROR_BROKEN_PIPE;
            bytes.append(buf.data(), got);
        }
        return false;
    }

    void start() {
        io_ = {};
        io_.hEvent = ready_.get();
        ResetEvent(ready_.get());
        pending_ = true;
    }
    bool finish(DWORD& bytes) {
        const bool was = std::exchange(pending_, false);
        return !was || GetOverlappedResult(pipe_.get(), &io_, &bytes, TRUE);
    }
    void cancel() {
        if (!pending_) return;
        CancelIoEx(pipe_.get(), &io_);
        DWORD ignored = 0;
        finish(ignored);
    }

    Handle ready_, pipe_;
    OVERLAPPED io_{};
    bool pending_ = false;
};

// Fills in what the end of the copy and its report say together.
void judge(ElevatedRun& run, bool failed, const std::wstring& said) {
    if (run.end == ElevatedRun::End::StillRunning) {
        run.error = format(L"The part that needs administrator rights has not finished after %u minutes. It is still "
                           L"running and may yet complete what it was started for.",
                           kElevatedLimitMs / 60000);
    } else if (run.end == ElevatedRun::End::Unknown) {
        run.error = L"The part that needs administrator rights was started, but Windows gave no means to follow it: "
                    L"whether it did what it was started for is not known.";
    } else if (run.reported && failed) {
        run.error = said.empty() ? format(L"The elevated part failed (code %u).", run.exitCode) : said;
    } else if (!run.reported) {
        run.error = format(L"The elevated part ended without saying what it did (code %u).", run.exitCode);
    } else if (run.exitCode != 0) {
        run.error = format(L"The elevated part did not finish (code %u).", run.exitCode);
    }
}

// Writes the report, or gives up when the time is over. A write into a pipe ends when its buffer has room or
// the other end reads; one that does neither would keep this process, with its administrator rights, waiting
// for ever. (The copy that asked for the report reads it at once: see ReportPipe.)
void writeInTime(HANDLE pipe, const std::string& bytes) {
    const Handle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!done) return;
    OVERLAPPED io{};
    io.hEvent = done.get();
    if (WriteFile(pipe, bytes.data(), (DWORD)bytes.size(), nullptr, &io) || GetLastError() != ERROR_IO_PENDING) return;
    if (WaitForSingleObject(done.get(), kPipeWriteLimitMs) != WAIT_OBJECT_0) CancelIoEx(pipe, &io);
    DWORD written = 0;
    // (until this returns the kernel still uses `io` and `bytes`; what was cancelled ends at once)
    GetOverlappedResult(pipe, &io, &written, TRUE);
}

void writeToPipe(const std::string& bytes) {
    const std::wstring path = kPipePrefix + g_reportPipe.get();
    const Deadline deadline(kPipeBusyLimitMs);
    for (;;) {
        // SECURITY_IDENTIFICATION: whoever is at the other end may learn who we are, not act as us.
        const Handle pipe(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe) {
            if (GetFileType(pipe.get()) == FILE_TYPE_PIPE) writeInTime(pipe.get(), bytes);
            return;
        }
        // (Busy: somebody else got through and is about to be sent away.)
        if (GetLastError() != ERROR_PIPE_BUSY || !deadline.left()) return;
        if (!WaitNamedPipeW(path.c_str(), 200)) Sleep(20);
    }
}

}   // namespace

bool validPipeName(const std::wstring& name) {
    const std::wstring stem = pipeStem();
    if (name.size() != stem.size() + 32 || name.compare(0, stem.size(), stem) != 0) return false;
    return std::all_of(name.begin() + (ptrdiff_t)stem.size(), name.end(),
                       [](wchar_t ch) { return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f'); });
}

HWND elevationOwner() {
    if (!haveDll(L"user32.dll")) return nullptr;
    const HWND front = GetForegroundWindow();
    DWORD pid = 0;
    if (!front || !GetWindowThreadProcessId(front, &pid) || pid != GetCurrentProcessId()) return nullptr;
    return GetAncestor(front, GA_ROOTOWNER);
}

DWORD startAsAdministrator(const AdministratorStart& how, Handle* process) {
    if (process) process->reset();
    if (!haveDll(L"shell32.dll")) return ERROR_MOD_NOT_FOUND;
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = static_cast<ULONG>(SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC | (process ? SEE_MASK_NOCLOSEPROCESS : 0));
    sei.hwnd = elevationOwner();
    sei.lpVerb = L"runas";
    sei.lpFile = how.file;
    sei.lpParameters = how.arguments;
    sei.lpDirectory = how.folder;
    sei.nShow = how.show;
    // (elevation is asked for through the shell; without COM of its own kind it does what it can)
    const ShellApartment com;
    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        return err ? err : ERROR_GEN_FAILURE;
    }
    if (process) process->reset(sei.hProcess);
    return ERROR_SUCCESS;
}

ElevatedRun runElevated(const std::wstring& args) {
    ElevatedRun run;
    if (run.error = thisMachine().rightsRefusal(); !run.error.empty()) return run;
    if (!haveDll(L"shell32.dll")) {
        run.error = L"Administrator rights are asked for through the Windows shell, which is not available. Start Task "
                    L"Warden as administrator and try again.";
        return run;
    }
    // The window program does the elevated part, also when the command line tool asks for it.
    const wchar_t* const window = thisMachine().guiProgram();
    std::wstring exe = exePath();
    if (!equalsI(baseName(exe), window)) exe = dirName(exe) + L"\\" + window;
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        run.error = std::wstring(window) +
                    L" was not found next to this program; it does the part that needs administrator rights.";
        return run;
    }

    const std::wstring secret = randomName(), name = pipeStem() + secret;
    ReportPipe pipe;
    if (std::wstring err = secret.empty() ? std::wstring(L"Windows has no random numbers to offer") : pipe.create(name);
        !err.empty()) {
        run.error = L"The elevated part could not be prepared: " + err;
        return run;
    }

    const std::wstring params = args + L" --report-pipe " + name;
    AdministratorStart how;
    how.file = exe.c_str();
    how.arguments = params.c_str();
    how.show = SW_HIDE;
    if (const DWORD err = startAsAdministrator(how, &run.process); err != ERROR_SUCCESS) {
        const bool declined = err == ERROR_CANCELLED;
        run.end = declined ? ElevatedRun::End::Declined : ElevatedRun::End::NotStarted;
        run.error =
            declined ? std::wstring(L"Administrator rights were declined; nothing was changed.") : errorMessage(err);
        return run;
    }

    bool failed = false;
    std::wstring said;
    if (run.process) {
        const Deadline deadline(kElevatedLimitMs);
        std::string bytes;
        run.reported = pipe.receive(run.process.get(), deadline, bytes) && unpackReport(bytes, failed, said, run.log);
        const bool ended = WaitForSingleObject(run.process.get(), deadline.left()) == WAIT_OBJECT_0;
        run.end = !ended                                                 ? ElevatedRun::End::StillRunning
                  : GetExitCodeProcess(run.process.get(), &run.exitCode) ? ElevatedRun::End::Finished
                                                                         : ElevatedRun::End::Unknown;
    } else {
        run.end = ElevatedRun::End::Unknown;
    }
    judge(run, failed, said);
    return run;
}

std::wstring runElevatedSelf(const std::wstring& args, std::vector<std::wstring>& log) {
    ElevatedRun run = runElevated(args);
    for (auto& line : run.log)
        log.push_back(std::move(line));
    return run.error;
}

void setElevatedReportPipe(const std::wstring& name) {
    if (!g_reportPipe.set(validPipeName(name) ? name : std::wstring()))
        endOnMisuse("setElevatedReportPipe() was called twice, or after a report");
}

void reportElevatedResult(const std::vector<std::wstring>& log, const std::wstring& error) {
    if (!g_reportPipe.get().empty()) writeToPipe(packReport(log, error));
}

}   // namespace tw
