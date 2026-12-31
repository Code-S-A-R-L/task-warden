// The frame every test program in this folder is built on: named cases, checks that say where they
// failed, skips that are counted, one summary line and one set of exit codes.
//
//   <name>_test                 runs the program's cases
//   <name>_test <case> ...      runs those cases only
//   <name>_test --all           also the cases that are left out by default (each says why: it needs
//                               the network, compares with a moving target, writes to the disk)
//   <name>_test --list          names the cases
//   <name>_test --verbose       prints the checks that passed as well
//
// Exit code: 0 every check that was made passed; 1 a check failed, or the program crashed or hung;
// 2 the command line was not understood; 4 nothing was checked, because all of it was skipped.
//
// What a test may do:
//   - It changes nothing on the machine it runs on. What it creates is named TaskWardenTest_...,
//     lies in a folder or a registry sandbox of its own, and is removed again. The processes it
//     starts are in a job that Windows ends together with the test, however the test ends.
//   - It needs no network, no particular installed program and no particular state of the machine.
//   - What cannot be checked on this machine is skipped, with the reason. A skip is counted on its
//     own and never as a pass.
//
// Built by CMake with -DTW_BUILD_TESTS=ON and run by ctest.
#pragma once

#include "core/common.h"
#include "core/machine.h"
#include "core/process.h"
#include "hooks/core_sandbox.h"

#include <crtdbg.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <source_location>

namespace tests {

using namespace tw;

inline constexpr wchar_t kPrefix[] = L"TaskWardenTest_";   // of everything a test creates
// far above any id Windows hands out, for processes and threads alike
inline constexpr u32 kNoSuchPid = 0xFFFFFFF0u;

// (3 is what abort() exits with)
enum ExitCode : int { kExitPassed = 0, kExitFailed = 1, kExitUsage = 2, kExitNothingChecked = 4 };

// ---------------------------------------------------------------- reporting
struct Tally {
    int passed = 0, failed = 0, skipped = 0;
    int made() const { return passed + failed + skipped; }
};
struct Report {
    std::mutex mu;   // checks are made from several threads
    Tally tally;
    bool verbose = false;
    const wchar_t* running = L"";   // the case that is running
};
inline Report& report() {
    static Report r;
    return r;
}

// Names and messages come from other programs. On a console their control characters would be orders
// to it, and half of a surrogate pair makes the C library drop the whole line.
inline std::wstring printable(std::wstring_view text, size_t limit = 400) {
    std::wstring out;
    for (size_t i = 0; i < text.size() && out.size() < limit; ++i) {
        const wchar_t c = text[i];
        if (IS_HIGH_SURROGATE(c) && i + 1 < text.size() && IS_LOW_SURROGATE(text[i + 1])) {
            out += c;
            out += text[++i];
        } else if (IS_HIGH_SURROGATE(c) || IS_LOW_SURROGATE(c)) {
            out += L'?';
        } else {
            out += c < 0x20 || (c >= 0x7F && c < 0xA0) ? L' ' : c;
        }
    }
    if (text.size() > limit) out += L"...";
    return out;
}

// One check. `what` says what was expected to be true, `detail` what was found.
inline bool expect(bool ok, const std::wstring& what, const std::wstring& detail = {},
                   const std::source_location& at = std::source_location::current()) {
    Report& r = report();
    std::lock_guard lk(r.mu);
    ++(ok ? r.tally.passed : r.tally.failed);
    if (ok && !r.verbose) return true;
    wprintf(L"  %s  %s", ok ? L"pass" : L"FAIL", printable(what).c_str());
    if (!detail.empty()) wprintf(L" -- %s", printable(detail).c_str());
    if (!ok) wprintf(L"  [%s:%u]", baseName(widen(at.file_name())).c_str(), static_cast<unsigned>(at.line()));
    wprintf(L"\n");
    fflush(stdout);
    return ok;
}
// The same with the condition itself as the description.
#define CHECK(...) ::tests::expect(static_cast<bool>(__VA_ARGS__), L"" #__VA_ARGS__)

// A check that cannot be made on this machine.
inline void skip(const std::wstring& what, const std::wstring& why) {
    Report& r = report();
    std::lock_guard lk(r.mu);
    ++r.tally.skipped;
    wprintf(L"  SKIP  %s: %s\n", printable(what).c_str(), printable(why).c_str());
    fflush(stdout);
}

// A figure worth seeing that decides nothing: how long something took, how many there were.
inline void note(const wchar_t* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::wstring text = vformat(fmt, args);
    va_end(args);
    Report& r = report();
    std::lock_guard lk(r.mu);
    wprintf(L"        %s\n", printable(text).c_str());
    fflush(stdout);
}

// What a case stands on is missing (a file that cannot be written, a process that does not start).
// The case ends here and counts as failed; its objects clean up behind it.
struct Abandoned {
    std::wstring why;
};
[[noreturn]] inline void abandon(std::wstring why) {
    throw Abandoned{std::move(why)};
}

// Numbers that look random and are the same on every run: a failure can be made to happen again.
class Random {
public:
    explicit Random(u32 seed) : state_(seed * 2654435761u | 1u) {}
    u32 next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }
    u32 below(u32 limit) { return next() % limit; }
    u8 byte() { return static_cast<u8>(next() >> 11); }

private:
    u32 state_;
};

// ---------------------------------------------------------------- waiting
// Waits for something that another thread or process is about to do. The limit is generous: it is
// there to end the wait for what never happens, not to measure how fast it happens.
template <class Condition>
bool eventually(Condition&& condition, DWORD limitMs = 20000) {
    const u64 deadline = GetTickCount64() + limitMs;
    for (;;) {
        if (condition()) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(20);
    }
}

// ---------------------------------------------------------------- files
// The spelling of a full path that has no length limit.
inline std::wstring unlimited(const std::wstring& path) {
    return path.starts_with(L"\\\\") ? path : L"\\\\?\\" + path;
}

inline void writeFile(const std::wstring& path, std::string_view bytes) {
    const Handle f(
        CreateFileW(unlimited(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    if (!f ||
        (!bytes.empty() && (!WriteFile(f.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
                            written != bytes.size())))
        abandon(L"cannot write " + path + L": " + errorMessage(GetLastError()));
}
inline void writeFile(const std::wstring& path, const std::vector<u8>& bytes) {
    writeFile(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

inline std::vector<u8> readFile(const std::wstring& path) {
    const Handle f(CreateFileW(unlimited(path).c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                               nullptr));
    LARGE_INTEGER size{};
    if (!f || !GetFileSizeEx(f.get(), &size)) abandon(L"cannot read " + path + L": " + errorMessage(GetLastError()));
    if (size.QuadPart <= 0 || size.QuadPart > (256ll << 20)) abandon(path + L" is empty or too large for a test");
    std::vector<u8> bytes(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    if (!ReadFile(f.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) || got != bytes.size())
        abandon(L"cannot read " + path + L": " + errorMessage(GetLastError()));
    return bytes;
}

inline bool fileExists(const std::wstring& path) {
    return GetFileAttributesW(unlimited(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

// A folder and everything in it. A link is removed; what it leads to is not touched.
inline void removeTree(const std::wstring& folder) {
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((unlimited(folder) + L"\\*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring_view name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring path = folder + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
                SetFileAttributesW(unlimited(path).c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                DeleteFileW(unlimited(path).c_str());
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                RemoveDirectoryW(unlimited(path).c_str());
            else
                removeTree(path);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    RemoveDirectoryW(unlimited(folder).c_str());
}

// A folder of the test's own under %TEMP%, gone with everything in it when the object goes.
class TempFolder {
public:
    explicit TempFolder(const wchar_t* tag) {
        wchar_t temp[MAX_PATH + 1];
        const DWORD n = GetTempPathW(_countof(temp), temp);
        if (!n || n >= _countof(temp)) abandon(L"there is no temporary folder: " + errorMessage(GetLastError()));
        std::wstring root(temp, n);
        // %TEMP% may be in its short form (8.3); whatever reports a path gives back the long one.
        std::wstring full(1024, L'\0');
        const DWORD m = GetLongPathNameW(root.c_str(), full.data(), static_cast<DWORD>(full.size()));
        if (m && m < full.size()) root.assign(full, 0, m);
        while (!root.empty() && root.back() == L'\\')
            root.pop_back();
        static std::atomic<int> serial{0};
        path_ = root + L"\\" + kPrefix + format(L"%lu_%d_", GetCurrentProcessId(), ++serial) + tag;
        removeTree(path_);   // left by a program that had this process id before and died
        if (!CreateDirectoryW(unlimited(path_).c_str(), nullptr))
            abandon(L"cannot create " + path_ + L": " + errorMessage(GetLastError()));
    }
    ~TempFolder() {
        // A virus scanner may still have a file open that was written a moment ago.
        for (int attempt = 0; attempt < 50; ++attempt) {
            removeTree(path_);
            if (!fileExists(path_)) return;
            Sleep(100);
        }
        wprintf(L"        (left behind: %s)\n", path_.c_str());
    }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    const std::wstring& path() const { return path_; }
    std::wstring file(const std::wstring& name) const { return path_ + L"\\" + name; }

private:
    std::wstring path_;
};

// ---------------------------------------------------------------- registry
// The registry keys and folders that Task Warden's own code changes, moved into a key and a folder
// of this program's own (see hooks/core_sandbox.h). In effect from the first call to the end of the
// program: nothing may ask for a real key once a test has relied on the sandbox.
class Sandbox {
public:
    static Sandbox& get() {
        static Sandbox s;
        return s;
    }
    const std::wstring& folder() const { return folder_.path(); }

private:
    static constexpr wchar_t kRoot[] = L"Software\\TaskWardenTest\\";

    Sandbox() : folder_(L"sandbox") {
        hooks::enterSandbox(folder_.path());
        // Seen to be in effect before anything is written: the difference is the user's own registry.
        const RegPath user = reg::userKey(L"x"), machine = reg::machineKey(L"x");
        const auto inside = [](const RegPath& k) {
            return k.root == HKEY_CURRENT_USER && k.path.starts_with(kRoot);
        };
        if (!hooks::sandboxed() || !inside(user) || !inside(machine)) abandon(L"the registry sandbox is not in effect");
        const size_t nameAt = _countof(kRoot) - 1;
        key_ = user.path.substr(0, user.path.find(L'\\', nameAt));
        if (key_.size() <= nameAt) abandon(L"the registry sandbox has no name of its own");
        removeKey();
    }
    ~Sandbox() { removeKey(); }

    void removeKey() const {
        RegDeleteTreeW(HKEY_CURRENT_USER, key_.c_str());
        // (refused while another test has a key in it)
        RegDeleteKeyExW(HKEY_CURRENT_USER, L"Software\\TaskWardenTest", 0, 0);
    }

    TempFolder folder_;
    std::wstring key_;
};

// ---------------------------------------------------------------- processes
struct ChildOptions {
    std::wstring folder;   // current folder; empty: this program's
    DWORD flags = CREATE_NO_WINDOW;
    HANDLE output = nullptr;                   // inheritable; becomes its standard output and error
    SECURITY_ATTRIBUTES* security = nullptr;   // of the process object
    bool suspended = false;                    // it stays as it was made: it is there, and never runs an instruction
};

// A process of the test's own.
class Child {
public:
    Child() = default;
    ~Child() { end(); }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    void start(const std::wstring& program, const std::wstring& arguments, const ChildOptions& options = {}) {
        // The job is what makes sure of the child's end: Windows closes this program's handle to it
        // even when this program crashes or is ended from outside, and that ends the child.
        job_.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            abandon(L"cannot make a job for a child process: " + errorMessage(GetLastError()));

        std::wstring command = L"\"" + program + L"\"" + (arguments.empty() ? L"" : L" " + arguments);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        if (options.output) {
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = si.hStdError = options.output;
        }
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(program.c_str(), command.data(), options.security, nullptr, options.output != nullptr,
                            options.flags | CREATE_SUSPENDED, nullptr,
                            options.folder.empty() ? nullptr : options.folder.c_str(), &si, &pi))
            abandon(L"cannot start " + program + L": " + errorMessage(GetLastError()));
        process_.reset(pi.hProcess);
        const Handle thread(pi.hThread);
        pid_ = pi.dwProcessId;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!AssignProcessToJobObject(job_.get(), process_.get()) ||
            !GetProcessTimes(process_.get(), &created, &exited, &kernel, &user) ||
            (!options.suspended && ResumeThread(thread.get()) == static_cast<DWORD>(-1)))
            abandon(L"cannot start " + program + L": " + errorMessage(GetLastError()));
        created_ = fileTimeToU64(created);
    }

    u32 pid() const { return pid_; }
    u64 created() const { return created_; }
    ProcRef ref() const { return ProcRef(pid_, created_); }
    HANDLE handle() const { return process_.get(); }
    bool running() const { return process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT; }
    bool waitForEnd(DWORD ms) const { return process_ && WaitForSingleObject(process_.get(), ms) == WAIT_OBJECT_0; }
    DWORD exitCode() const {
        DWORD code = STILL_ACTIVE;
        GetExitCodeProcess(process_.get(), &code);
        return code;
    }
    // Ends it if it is still running. By handle: its id may belong to another process by now.
    void end() {
        if (!process_) return;
        if (running()) {
            TerminateProcess(process_.get(), 0);
            WaitForSingleObject(process_.get(), 5000);
        }
        process_.reset();
        job_.reset();
    }

private:
    Handle job_, process_;
    u32 pid_ = 0;
    u64 created_ = 0;
};

// What one of Windows' own command line tools prints. Used to compare with, so it only counts when
// the tool really gave an answer: `ran` is set when it ended by itself, successfully, with output.
struct ToolOutput {
    bool ran = false;
    std::string text;
    std::wstring why;   // it did not run
};
inline ToolOutput runTool(const wchar_t* fileName, const std::wstring& arguments, DWORD limitMs) {
    ToolOutput out;
    // never whatever has that name on the PATH
    const std::wstring program = windowsDir() + L"\\System32\\" + fileName;
    if (!fileExists(program)) {
        out.why = program + L" is not there";
        return out;
    }
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    Handle read, write;
    if (!CreatePipe(read.put(), write.put(), &inheritable, 0)) {
        out.why = L"no pipe: " + errorMessage(GetLastError());
        return out;
    }
    SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0);
    ChildOptions options;
    options.output = write.get();
    Child tool;
    tool.start(program, arguments, options);
    write.reset();
    std::thread reader([&] {
        char buf[4096];
        DWORD n = 0;
        while (out.text.size() < (16u << 20) && ReadFile(read.get(), buf, sizeof(buf), &n, nullptr) && n)
            out.text.append(buf, n);
    });
    const bool ended = tool.waitForEnd(limitMs);
    const DWORD code = tool.exitCode();
    tool.end();   // whatever still runs lets go of the pipe, and the reader sees its end
    reader.join();
    if (!ended)
        out.why = std::wstring(fileName) + L" did not finish in time";
    else if (code != 0)
        out.why = std::wstring(fileName) + format(L" ended with exit code %lu", code);
    else if (out.text.empty())
        out.why = std::wstring(fileName) + L" printed nothing";
    out.ran = out.why.empty();
    return out;
}

// ---------------------------------------------------------------- leaks
// Calls something many times and looks at how many handles the process has open. One handle left
// open per call is ten times what is allowed for (pools and caches that settle meanwhile).
inline void checkNoHandleLeft(const std::wstring& what, int rounds, const std::function<void()>& call,
                              const std::source_location& at = std::source_location::current()) {
    constexpr int kAllowed = 16;
    rounds = std::max(rounds, kAllowed * 10);
    for (int i = 0; i < 5; ++i)
        call();   // libraries are loaded and caches filled by the first calls
    DWORD before = 0, after = 0;
    const bool haveBefore = GetProcessHandleCount(GetCurrentProcess(), &before) != 0;
    const double t0 = monotonicSeconds();
    for (int i = 0; i < rounds; ++i)
        call();
    const double ms = (monotonicSeconds() - t0) * 1000.0 / rounds;
    const bool haveAfter = GetProcessHandleCount(GetCurrentProcess(), &after) != 0;
    note(L"%s: %d calls, %.2f ms each", what.c_str(), rounds, ms);
    expect(haveBefore && haveAfter && static_cast<i64>(after) - static_cast<i64>(before) <= kAllowed,
           what + format(L" leaves no handle open over %d calls", rounds), format(L"%lu -> %lu", before, after), at);
}

// ---------------------------------------------------------------- running the cases
struct Case {
    const wchar_t* name;
    const wchar_t* about;
    void (*run)();
    const wchar_t* leftOut = nullptr;   // why it does not run unless it is asked for
    DWORD seconds = 180;                // a case that takes longer than this hangs
};

// Ends the program when a case hangs: a run that never ends tells nobody anything.
class Watchdog {
public:
    Watchdog(const wchar_t* name, DWORD seconds)
        : over_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), thread_([this, name, seconds] {
              if (WaitForSingleObject(over_.get(), seconds * 1000) != WAIT_TIMEOUT) return;
              wprintf(L"  FAIL  %s: not finished after %lu seconds; the program is ended here\n", name, seconds);
              fflush(stdout);
              TerminateProcess(GetCurrentProcess(), kExitFailed);
          }) {}
    ~Watchdog() {
        SetEvent(over_.get());
        thread_.join();
    }
    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

private:
    Handle over_;
    std::thread thread_;
};

inline LONG WINAPI onCrash(EXCEPTION_POINTERS* info) {
    wprintf(L"  FAIL  %s: the program crashed (exception 0x%08lX at %p)\n", report().running,
            info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), kExitFailed);
    return EXCEPTION_EXECUTE_HANDLER;
}

[[noreturn]] inline void onTerminate() {
    wprintf(L"  FAIL  %s: the program gave up (an exception that nobody caught)\n", report().running);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), kExitFailed);
    _exit(kExitFailed);
}

// Text in every language on the way out, and a failure that ends the program with an exit code
// instead of a dialog box that waits for somebody.
inline void prepareProcess() {
    _setmode(_fileno(stdout), _O_U8TEXT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    SetUnhandledExceptionFilter(&onCrash);
    std::set_terminate(&onTerminate);
}

inline void runCase(const Case& c) {
    Report& r = report();
    const Tally before = r.tally;
    r.running = c.name;
    wprintf(L"\n== %s: %s\n", c.name, c.about);
    fflush(stdout);
    {
        const Watchdog watchdog(c.name, c.seconds);
        try {
            c.run();
        } catch (const Abandoned& e) {
            expect(false, std::wstring(c.name) + L" could not go on", e.why);
        } catch (const std::exception& e) {
            expect(false, std::wstring(c.name) + L" ended with an exception", widenAnsi(e.what()));
        }
    }
    if (r.tally.made() == before.made()) expect(false, std::wstring(c.name) + L" checked nothing");
    wprintf(L"  %d passed, %d failed, %d skipped\n", r.tally.passed - before.passed, r.tally.failed - before.failed,
            r.tally.skipped - before.skipped);
    fflush(stdout);
}

inline int usage(const wchar_t* program, const std::vector<Case>& cases) {
    wprintf(L"usage: %s [--all] [--verbose] [--list] [case ...]\n", program);
    for (const Case& c : cases) {
        wprintf(L"  %-16s %s\n", c.name, c.about);
        if (c.leftOut) wprintf(L"  %-16s (left out unless it is named, or with --all: %s)\n", L"", c.leftOut);
    }
    fflush(stdout);
    return kExitUsage;
}

inline int runCases(int argc, wchar_t** argv, const wchar_t* program, const std::vector<Case>& cases) {
    prepareProcess();
    bool all = false;
    std::vector<const Case*> asked;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view a = argv[i];
        if (a == L"--all") {
            all = true;
        } else if (a == L"--verbose") {
            report().verbose = true;
        } else if (a == L"--list") {
            usage(program, cases);
            return kExitPassed;
        } else {
            const auto it = std::find_if(cases.begin(), cases.end(), [&](const Case& c) { return a == c.name; });
            if (it == cases.end()) {
                wprintf(L"%s: there is no case or switch \"%s\"\n", program, printable(a).c_str());
                return usage(program, cases);
            }
            asked.push_back(&*it);
        }
    }
    int leftOut = 0;
    if (asked.empty())
        for (const Case& c : cases) {
            if (all || !c.leftOut)
                asked.push_back(&c);
            else
                ++leftOut;
        }
    for (const Case* c : asked)
        runCase(*c);

    const Tally& t = report().tally;
    wprintf(L"\n%s: %d passed, %d failed, %d skipped", program, t.passed, t.failed, t.skipped);
    if (leftOut)
        wprintf(L" (%d case%s left out; --all runs %s)", leftOut, leftOut == 1 ? L"" : L"s",
                leftOut == 1 ? L"it" : L"them");
    wprintf(L"\n");
    fflush(stdout);
    if (t.failed) return kExitFailed;
    return t.passed ? kExitPassed : kExitNothingChecked;
}

}   // namespace tests
