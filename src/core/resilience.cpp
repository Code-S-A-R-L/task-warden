#include "core/resilience.h"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <new>
#include <vcruntime_startup.h>

#include "core/etw_session.h"
#include "core/hardening_files.h"
#include "core/install.h"
#include "core/resilience_resources.h"
#include "core/set_once.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace tw {
namespace {

// ================================================================ crash recovery
// Everything the crash path needs is prepared while the program is healthy: when it runs, the heap
// may be corrupt, a lock may be held forever, and the crashing thread may have no stack left. All of it
// is prepared by armCrashRecovery, which runs once in the life of a process, before g_armed says so.
std::atomic<bool> g_prepared{false};   // armCrashRecovery has been called
// The file the next copy is started from, and its command line: in pages of their own, as large as the
// two are (a path may have 32,767 characters, and hardly ever has a hundred).
std::atomic<wchar_t*> g_program{nullptr};
std::atomic<wchar_t*> g_relaunch{nullptr};
std::atomic<HANDLE> g_noteFolder{nullptr};
std::atomic<HANDLE> g_crashEvent{nullptr};
std::atomic<bool> g_crashed{false};
std::atomic<DWORD> g_crashCode{0};
std::atomic<void*> g_crashAddress{nullptr};
constexpr int kTraceFrames = 32;
// who had called what failed, the innermost first; written before g_crashEvent is set
void* g_crashTrace[kTraceFrames];
std::atomic<int> g_crashTraceCount{0};
// What was thrown, when the failure is a C++ exception nobody caught: the name of its type as the compiler
// writes it (".?AVbad_alloc@std@@"). Empty: it was something else.
char g_thrown[96];
std::atomic<RecoveryRung> g_rung{RecoveryRung::Everything};
std::atomic<bool> g_handlers{false};   // the handlers below are in place
std::atomic<bool> g_armed{false};
std::atomic<bool> g_restart{false};       // a failure is followed by the next copy, and not only noted
std::atomic<HANDLE> g_orderly{nullptr};   // set when this process ends on purpose: the watcher then does nothing
std::atomic<HANDLE> g_watcher{nullptr};   // the watcher process (see below); null: there is none

const wchar_t kNoteName[] = L"last-crash.txt";
constexpr DWORD kOwnFailure = 0xE0000001;          // the exit code of a failure that has no code of its own
constexpr DWORD kUncaughtException = 0xE06D7363;   // the code the C++ runtime raises its exceptions with
constexpr DWORD kRecoveryLimitMs = 5000;
// how long an exit waits for the note of a failure that happened just before it
constexpr DWORD kNoteLimitMs = 2000;

// Did a process end because something went wrong in it? Windows' failure statuses (0xC0000005
// access violation, 0xC0000409 a stack check or a fail-fast, 0xC0000374 a corrupted heap, ...)
// and the C++ runtime's and our own (0xE...) all have the top bit set. A process ended by a
// person carries the code their tool chose: 1 from Task Manager and taskkill, 0 from others,
// -1 from PowerShell's Stop-Process - and that one is not a failure either.
bool endedByFailure(DWORD exitCode) {
    return exitCode >= 0x80000000 && exitCode != 0xFFFFFFFF;
}

// How much memory, from __ImageBase on, is this program.
ULONG_PTR imageSize() {
    const auto* headers =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const BYTE*>(&__ImageBase) + __ImageBase.e_lfanew);
    return headers->OptionalHeader.SizeOfImage;
}

// Writes a line about the failure for the copy that starts next, and under it, for whoever looks for
// the cause, the places in this program that had called what failed (`trace`, the innermost first).
// Uses nothing but the kernel and memory that was set aside beforehand. With `onlyIfNone`, a note that
// is already there is kept (the failing process itself knew more than whoever writes afterwards).
void writeNote(HANDLE folder, DWORD code, void* address, void* const* trace, int traced, bool onlyIfNone) {
    if (!folder) return;
    wchar_t text[768];
    const ULONG_PTR base = (ULONG_PTR)&__ImageBase, size = imageSize(), at = (ULONG_PTR)address;
    int n;
    if (!address)
        n = _snwprintf_s(text, _countof(text), _TRUNCATE,
                         L"\xFEFF"
                         L"0x%08X",
                         code);
    else if (at >= base && at - base < size)
        n = _snwprintf_s(text, _countof(text), _TRUNCATE,
                         L"\xFEFF"
                         L"0x%08X at program+0x%IX",
                         code, at - base);
    else
        n = _snwprintf_s(text, _countof(text), _TRUNCATE,
                         L"\xFEFF"
                         L"0x%08X at 0x%IX (outside the program)",
                         code, at);
    if (n <= 0) return;
    bool first = true;
    for (int i = 0; i < traced; ++i) {
        const ULONG_PTR frame = (ULONG_PTR)trace[i];
        if (frame < base || frame - base >= size) continue;   // (Windows' own code in between says nothing here)
        const int more = _snwprintf_s(text + n, _countof(text) - (size_t)n, _TRUNCATE,
                                      first ? L"\r\ncalled from program+0x%IX" : L", +0x%IX", frame - base);
        if (more <= 0) break;
        n += more;
        first = false;
    }
    if (g_thrown[0]) {
        const int more = _snwprintf_s(text + n, _countof(text) - (size_t)n, _TRUNCATE, L"\r\nthrown: %S", g_thrown);
        if (more > 0) n += more;
    }
    const HANDLE f = openOwnFileIn(folder, kNoteName, GENERIC_WRITE, 0, onlyIfNone ? CREATE_NEW : CREATE_ALWAYS);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, text, (DWORD)n * sizeof(wchar_t), &written, nullptr);
    CloseHandle(f);
}

// Pages of its own for a text that is needed when the heap may be broken. Null: there is no memory.
wchar_t* keptText(const std::wstring& text) {
    auto* const kept = static_cast<wchar_t*>(
        VirtualAlloc(nullptr, (text.size() + 1) * sizeof(wchar_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (kept) memcpy(kept, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    return kept;
}

bool startCopy(const wchar_t* program, wchar_t* commandLine) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(program, commandLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Runs on a thread of its own with a healthy stack, started long before anything went wrong.
DWORD WINAPI recoveryThread(void*) {
    WaitForSingleObject(g_crashEvent.load(), INFINITE);
    const DWORD code = g_crashCode.load();
    writeNote(g_noteFolder.load(), code, g_crashAddress.load(), g_crashTrace, g_crashTraceCount.load(), false);
    // The watcher starts the next copy once this process has gone: it is healthy, and this
    // process may hold a lock that starting a program needs. Only without a watcher (it could not
    // be started, or somebody ended it) is the next copy started from here.
    const HANDLE watcher = g_watcher.load();
    const bool watched = watcher && WaitForSingleObject(watcher, 0) == WAIT_TIMEOUT;
    if (g_restart.load() && !watched) startCopy(g_program.load(), g_relaunch.load());
    TerminateProcess(GetCurrentProcess(), endedByFailure(code) ? code : kOwnFailure);
    return 0;
}

[[noreturn]] void die(DWORD code, void* address) {
    if (!endedByFailure(code)) code = kOwnFailure;   // (the exit code is how the watcher tells a failure from an exit)
    const bool armed = g_armed.load();
    if (!g_crashed.exchange(true)) {
        g_crashCode.store(code);
        g_crashAddress.store(address);
        // (Not after a stack overflow: finding the callers takes stack, and there is hardly any.)
        if (code != (DWORD)STATUS_STACK_OVERFLOW)
            g_crashTraceCount.store((int)RtlCaptureStackBackTrace(1, kTraceFrames, g_crashTrace, nullptr));
        if (armed) SetEvent(g_crashEvent.load());
    }
    // The recovery thread ends the process. Should it be stuck (it writes a file, and without a
    // watcher starts a program: a crash can leave a lock held that either needs), give up after a
    // moment rather than hang around half dead.
    if (armed) Sleep(kRecoveryLimitMs);
    TerminateProcess(GetCurrentProcess(), code);
    for (;;)
        Sleep(1000);
}

// ================================================================ the watcher
// Some failures end a process without running another line of its code: a corrupted heap, a
// failed stack or control-flow check, a stack overflow on a thread with no room left to report
// it - the very checks this program is built with. No handler inside the process sees those. So a
// second, tiny copy of the program does nothing but hold a handle to the first and wait: when the
// first ends with a failure code and did not say that it meant to end, the watcher starts the
// next copy, one rung down the ladder. It needs nothing but the kernel for that, opens no window, and
// costs a process that sleeps. (The last thing it does is to clear away the trace sessions a copy with
// administrator rights has left behind, however that one ended.)
constexpr u32 kWatchMagic = 0x54574157;
// What the watcher is told, through a block of memory only the two processes share (no names, no
// quoting, nothing another program can supply: the handles are inherited, and only these).
struct WatchOrder {
    u32 magic = 0;
    u32 pid = 0;                         // the process to watch
    u64 process = 0;                     // a handle to it, valid in the watcher
    u64 orderly = 0;                     // an event the watched process sets when it ends on purpose
    u64 noteFolder = 0;                  // a handle to the folder the note goes into; 0: none
    u32 holdProgram = 0;                 // the program file has to be held in place (see relaunchFile)
    wchar_t relaunch[kPathCapacity]{};   // the command line to start if it ends any other way
};

bool startWatcher(const wchar_t* exe, bool holdProgram) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE me = GetCurrentProcess();
    HANDLE self = nullptr, folder = nullptr;
    if (!DuplicateHandle(me, me, me, &self, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)) return false;
    // (without it: a crash without a note)
    if (const HANDLE own = g_noteFolder.load()) DuplicateHandle(me, own, me, &folder, 0, TRUE, DUPLICATE_SAME_ACCESS);
    HANDLE orderly = CreateEventW(&inherit, TRUE, FALSE, nullptr);
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(WatchOrder), nullptr);
    auto* order =
        map ? static_cast<WatchOrder*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(WatchOrder))) : nullptr;
    bool started = false;
    alignas(16) char attributes[256];
    std::wstring cmd = format(L"\"%s\" --watch %llu", exe, (unsigned long long)(ULONG_PTR)map);
    SIZE_T attributesSize = sizeof(attributes);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes);
    if (orderly && order && InitializeProcThreadAttributeList(list, 1, 0, &attributesSize)) {
        order->magic = kWatchMagic;
        order->pid = GetCurrentProcessId();
        order->process = (u64)(ULONG_PTR)self;
        order->orderly = (u64)(ULONG_PTR)orderly;
        order->noteFolder = (u64)(ULONG_PTR)folder;
        order->holdProgram = holdProgram ? 1 : 0;
        wcsncpy_s(order->relaunch, g_relaunch.load(), _TRUNCATE);
        HANDLE pass[4] = {self, orderly, map, folder};   // the watcher inherits these and nothing else
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = list;
        PROCESS_INFORMATION pi{};
        if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass,
                                      (folder ? 4 : 3) * sizeof(HANDLE), nullptr, nullptr) &&
            cmd.size() < kPathCapacity &&
            CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | HIGH_PRIORITY_CLASS,
                           nullptr, nullptr, &si.StartupInfo, &pi)) {
            CloseHandle(pi.hThread);
            SetHandleInformation(orderly, HANDLE_FLAG_INHERIT, 0);   // (for the watcher, and nobody started later)
            g_watcher.store(pi.hProcess);
            g_orderly.store(orderly);
            started = true;
        }
        DeleteProcThreadAttributeList(list);
    }
    if (order) UnmapViewOfFile(order);
    if (map) CloseHandle(map);
    if (folder) CloseHandle(folder);
    CloseHandle(self);
    if (!started && orderly) CloseHandle(orderly);
    return started;
}

// Takes the name of the type of a C++ exception out of the record Windows has of it, for the note: the
// record names the compiler's description of what was thrown, and that the list of types it can be
// caught as, the first of which is its own. Nothing is believed that cannot be read.
void noteThrownType(const EXCEPTION_RECORD& record) noexcept {
    constexpr DWORD kCppException = 0xE06D7363;
    constexpr ULONG_PTR kFirstMagic = 0x19930520, kLastMagic = 0x19930522;
    enum { Magic, Object, Description, ImageBase, Parameters };
    if (record.ExceptionCode != kCppException || record.NumberParameters < Parameters) return;
    if (record.ExceptionInformation[Magic] < kFirstMagic || record.ExceptionInformation[Magic] > kLastMagic) return;
    __try {
        const auto* const image = reinterpret_cast<const BYTE*>(record.ExceptionInformation[ImageBase]);
        // attributes, unwind function, forward compatibility, list of types: the last three as offsets into the image
        const auto* const description = reinterpret_cast<const DWORD*>(record.ExceptionInformation[Description]);
        if (!image || !description) __leave;
        const auto* const types =
            reinterpret_cast<const DWORD*>(image + description[3]);   // how many, then where each is
        if (!types[0]) __leave;
        const auto* const type =
            reinterpret_cast<const DWORD*>(image + types[1]);   // properties, then where its name is
        // (the name stands behind two pointers of the runtime's)
        const char* const name = reinterpret_cast<const char*>(image + type[1]) + 2 * sizeof(void*);
        strncpy_s(g_thrown, name, _TRUNCATE);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                 : EXCEPTION_CONTINUE_SEARCH) {
        g_thrown[0] = 0;   // (a record that points nowhere: then there is no name)
    }
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS* info) {
    if (info && info->ExceptionRecord) noteThrownType(*info->ExceptionRecord);
    die(info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : kOwnFailure,
        info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr);
}
void onTerminate() {
    die(kUncaughtException, nullptr);
}
void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    die(0xC000000D, nullptr);
}
void onPureCall() {
    die(0xC0000025, nullptr);
}
void onAbort(int) {
    die(0xC0000409, nullptr);
}

// A trace session belongs to the machine: one that a copy did not get to stop goes on recording after it,
// and nobody reads it. Stops those of copies that are gone. (Only a copy with administrator rights can have
// started one; without them there is nothing to do, and no library is loaded for it.)
void stopTracesLeftBehind() {
    if (!isElevated()) return;
    try {
        stopLeftoverTraceSessions();
    } catch (const std::bad_alloc&) {
        // The next copy that starts a trace finds them, too.
    }
}

// Does whoever can change this program's file have fewer rights than this copy? Only the installed
// copy is in a folder that takes administrator rights to change.
bool isExposed() {
    return isElevated() && !runningInstalledCopy();
}

// Sets aside what the next copy is started with after a crash. False, with the reason in the start-up
// marks: there is nothing to start it with.
bool prepareNextCopy(RecoveryRung rung, const std::wstring& args) {
    const std::wstring& exe = relaunchFile();
    if (exe.empty() || exe.size() >= kPathCapacity) {
        startupMark(L"no copy is started after a crash: there is no program file to start it from");
        return false;
    }
    // "--after <our id>": the replacement waits until this process has really gone before it looks
    // for other copies. Without that it can find the dying one still holding the place, ask it to
    // come forward, and sit out the whole wait for an answer that cannot come.
    const std::wstring relaunch =
        format(L"\"%s\" --recover %d --after %lu %s", exe.c_str(), (int)rung + 1, GetCurrentProcessId(), args.c_str());
    if (relaunch.size() >= kPathCapacity) {   // (more than Windows starts a program with)
        startupMark(L"no copy is started after a crash: the command line is too long to be started again");
        return false;
    }
    g_program.store(keptText(exe));
    g_relaunch.store(keptText(relaunch));
    if (!g_program.load() || !g_relaunch.load()) {
        startupMark(L"no copy is started after a crash: there is no memory to keep its command line in");
        return false;
    }
    return true;
}

}   // namespace

// ================================================================ crash recovery
const std::wstring& relaunchFile() {
    static OwnImage& held = *new OwnImage;   // until the process has ended, whatever happens to the rest of it
    static const std::wstring& file = *new std::wstring([] {
        if (!isExposed()) return exePath();
        const std::wstring why = holdOwnImage(held);
        if (!why.empty()) startupMark(L"no other copy will be started from this program's file: " + why);
        return held.path;
    }());
    return file;
}

void armCrashRecovery(RecoveryRung rung, const std::wstring& args, bool restart) {
    if (g_prepared.exchange(true)) endOnMisuse("armCrashRecovery() was called twice");
    g_rung.store(rung);
    // (Programs this one starts for the user do not inherit this: see core/process_start.h.)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(onUnhandledException);
    _set_invalid_parameter_handler(onInvalidParameter);
    _set_purecall_handler(onPureCall);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    signal(SIGABRT, onAbort);
    g_handlers.store(true);
    guardThreadStack();
    // At the bottom of the ladder, and in a test run, a crash ends the program and leaves its note; anywhere
    // else the next copy follows it, if there is something to start it from.
    const bool again = restart && rung != RecoveryRung::Console && prepareNextCopy(rung, args);
    if (const std::wstring dir = appDataDir(); !dir.empty()) {
        const HANDLE folder = openOwnFolder(dir);   // kept open until the process ends: the note is written through it
        if (folder != INVALID_HANDLE_VALUE) g_noteFolder.store(folder);
    }
    // From inside: a thread that notes where it happened (and, as long as there is no watcher, starts
    // the next copy itself). The watcher comes later: see startCrashWatcher.
    g_crashEvent.store(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    HANDLE thread =
        g_crashEvent.load() ? CreateThread(nullptr, 128 * 1024, recoveryThread, nullptr, 0, nullptr) : nullptr;
    if (!thread) {
        startupMark(L"crash recovery has no thread of its own: a crash is not noted, and nothing is started after it");
        return;
    }
    SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
    SetThreadDescription(thread, L"" TW_PRODUCT_NAME L" crash recovery");
    CloseHandle(thread);
    g_restart.store(again);
    g_armed.store(true);
}

// From outside: the watcher, for the failures no code in this process gets to see. It is a process
// of its own, and starting one is the slowest thing a start does: so not before this copy knows that
// it stays. (A start that only brings a running copy forward, as most presses of Ctrl+Shift+Esc do,
// ends before it gets here.)
void startCrashWatcher() {
    static std::atomic<bool> asked{false};
    if (!g_armed.load() || !g_restart.load() || asked.exchange(true)) return;
    bool started = false;
    try {
        started = startWatcher(g_program.load(), isExposed());
    } catch (const std::bad_alloc&) {
        // No memory for its command line: no watcher.
    }
    if (!started)
        startupMark(L"crash recovery has no watcher: failures that end the process at once are not recovered from");
}

void disarmCrashRecovery() {
    g_armed.store(false);
    // whatever ends this process from here on, the watcher starts nothing
    if (const HANDLE orderly = g_orderly.load()) SetEvent(orderly);
}
RecoveryRung recoveryRung() {
    return g_rung.load();
}

void endProcess(int exitCode) {
    // Nothing is started after this, whatever happens. A failure on another thread that is being noted
    // at this very moment is let finish: its note is worth having, and it ends the process with its code.
    g_restart.store(false);
    if (const HANDLE orderly = g_orderly.load()) SetEvent(orderly);
    if (g_armed.load() && g_crashed.load()) Sleep(kNoteLimitMs);
    disarmCrashRecovery();
    TerminateProcess(GetCurrentProcess(), (UINT)exitCode);
    for (;;)
        Sleep(INFINITE);
}

int runCrashWatcher(const wchar_t* orderHandle) {
    // Everything in the order is checked: this mode can be asked for by anybody who starts the
    // program, with any number in place of the handle.
    // (What this mode needs is asked for here, where it runs, and not set aside in every copy of the
    // program: the order, and two paths of the greatest length there is.)
    struct Room {
        WatchOrder order;
        wchar_t own[kPathCapacity], theirs[kPathCapacity];
    };
    void* const pages = VirtualAlloc(nullptr, sizeof(Room), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!pages) return 2;
    Room* const room = new (pages) Room;
    WatchOrder& order = room->order;
    wchar_t* const own = room->own;
    wchar_t* const theirs = room->theirs;
    {
        const HANDLE map = (HANDLE)(ULONG_PTR)_wcstoui64(orderHandle, nullptr, 10);
        void* view = map ? MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(WatchOrder)) : nullptr;
        MEMORY_BASIC_INFORMATION region{};
        if (!view || !VirtualQuery(view, &region, sizeof(region)) || region.RegionSize < sizeof(WatchOrder)) return 2;
        memcpy(&order, view, sizeof(order));
        UnmapViewOfFile(view);
        CloseHandle(map);
    }
    order.relaunch[_countof(order.relaunch) - 1] = 0;
    const HANDLE process = (HANDLE)(ULONG_PTR)order.process, orderly = (HANDLE)(ULONG_PTR)order.orderly;
    if (order.magic != kWatchMagic || !order.pid || GetProcessId(process) != order.pid) return 2;
    // The process to watch runs from the very file this one does. (Both as the kernel names them: the
    // path either was started by may lead through a link.)
    DWORD ownLength = kPathCapacity, theirLength = kPathCapacity;
    if (!QueryFullProcessImageNameW(GetCurrentProcess(), 0, own, &ownLength) ||
        !QueryFullProcessImageNameW(process, 0, theirs, &theirLength))
        return 2;
    if (_wcsicmp(own, theirs) != 0) return 2;
    // And what is started after it is the program this one was started as.
    ownLength = GetModuleFileNameW(nullptr, own, kPathCapacity);
    if (!ownLength || ownLength >= kPathCapacity) return 2;
    if (order.relaunch[0] != L'"' || _wcsnicmp(order.relaunch + 1, own, ownLength) != 0 ||
        order.relaunch[1 + ownLength] != L'"')
        return 2;
    // For a copy with administrator rights the file has to stay what it is until the next copy has
    // been started from it: the watched process holds it, but only as long as it lives.
    static OwnImage image;
    if (order.holdProgram && (!holdOwnImage(image).empty() || !equalsI(image.path, own))) return 2;

    // nothing to do but wait: give the memory back
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    if (WaitForSingleObject(process, INFINITE) != WAIT_OBJECT_0) return 2;
    if (WaitForSingleObject(orderly, 0) == WAIT_OBJECT_0) return 0;   // it meant to end
    DWORD code = 0;
    bool started = true;
    if (GetExitCodeProcess(process, &code) && endedByFailure(code)) {   // (else somebody ended it: their choice)
        writeNote((HANDLE)(ULONG_PTR)order.noteFolder, code, nullptr, nullptr, 0, true);
        started = startCopy(own, order.relaunch);
    }
    // Last, because it is the only thing here that takes more than the kernel: should the security library
    // be what is broken, the next copy is on its way already. (That one's own session has its own name.)
    stopTracesLeftBehind();
    return started ? 0 : 1;
}

std::wstring takeCrashNote() {
    const std::wstring dir = appDataDir();
    if (dir.empty()) return {};
    const Handle f(openOwnFile(dir + L"\\" + kNoteName, GENERIC_READ | DELETE, FILE_SHARE_READ, OPEN_EXISTING));
    if (!f) return {};
    wchar_t text[256] = L"";
    DWORD got = 0;
    if (!ReadFile(f.get(), text, sizeof(text) - sizeof(wchar_t), &got, nullptr)) got = 0;
    FILE_DISPOSITION_INFO gone{TRUE};   // the file that was read, whatever is at that path by now
    SetFileInformationByHandle(f.get(), FileDispositionInfo, &gone, sizeof(gone));
    std::wstring note(text, wcsnlen(text, got / sizeof(wchar_t)));
    if (!note.empty() && note[0] == 0xFEFF) note.erase(0, 1);
    // (what follows the first line is for whoever looks for the cause)
    note.erase(std::min(note.size(), note.find_first_of(L"\r\n")));
    // (Anything of this user's could have written it, and it is shown: one line of plain characters.)
    std::erase_if(note, [](wchar_t ch) { return ch < L' '; });
    return note;
}

void guardThreadStack() {
    // Room for the exception filter to run in after a stack overflow - and most of a small stack left
    // to the thread itself.
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    ULONG bytes = (ULONG)std::min<ULONG_PTR>(48 * 1024, (high - low) / 4);
    SetThreadStackGuarantee(&bytes);
    if (g_handlers.load()) std::set_terminate(onTerminate);
    // The C++ runtime keeps a block of memory for each thread that throws or catches an exception, and asks
    // for it when the thread first does. If that first exception is the one that says "out of memory", there
    // is none to be had for the block either, and the runtime ends the whole program on the spot (abort).
    // So the block is asked for here, while the thread starts. __vcrt_thread_attach is the runtime's own
    // way of giving a new thread its block, and the one way that says when it could not: asking how many
    // exceptions are under way, say, looks at the block and never makes it.
    //
    // A thread without it must not go on to anything that can throw. It waits here until there is memory
    // for the block (what is held back for bad times goes first), which is all a thread can do for a
    // program that has none: whatever it was started for is late, and the program is still there.
    constexpr DWORD kWaitForBlockMs = 100;
    for (bool first = true; !__vcrt_thread_attach(); first = false) {
        if (first) releaseMemoryReserve();
        Sleep(kWaitForBlockMs);
    }
}

}   // namespace tw
