#include "app/rescue_screen.h"

#include "app/args.h"
#include "app/instance.h"
#include "core/hardening.h"
#include "core/process.h"
#include "core/resilience.h"

namespace app::rescue {

using namespace tw;

namespace {

constexpr DWORD kStartMs = 10000;   // for the copy shown to have a window up
constexpr DWORD kPollMs = 500;
// the copy shown says "still responding" four times a second; silence for this long: it is stuck
constexpr DWORD kSilentMs = 8000;
constexpr DWORD kGuardMs = 12000;     // ... and for this long: the watcher ought to have acted, and has not
constexpr DWORD kRetryMs = 250;       // between two attempts to switch desktops
constexpr DWORD kEndMs = 3000;        // for a process, or a window, to go once it was told to
constexpr int kPatientTries = 8;      // attempts before the window's thread leaves the rest to somebody else
constexpr size_t kNameLength = 256;   // longer than any desktop name Windows makes

// A desktop, closed at the end.
class Desktop {
public:
    explicit Desktop(HDESK h) : h_(h) {}
    ~Desktop() {
        if (h_) CloseDesktop(h_);
    }
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;
    HDESK get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }

private:
    HDESK h_;
};

bool nameOf(HDESK desk, wchar_t (&name)[kNameLength]) noexcept {
    DWORD need = 0;
    name[0] = 0;
    return desk && GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &need) && name[0];
}

std::wstring desktopPrefix() {
    return std::wstring(product::kId) + L"Rescue" + instanceSuffix() + L"-";
}

// One opening of the rescue screen. Its desktop and the two events of its watchdog carry a name that
// did not exist before and could not be guessed, so that no other program can be there first with a
// desktop of that name (and its own windows on it), or sit on the events.
struct Names {
    std::wstring desktop, ready, beat;
    static Names of(const std::wstring& id) {
        const std::wstring events = std::wstring(L"Local\\") + product::kId + instanceSuffix() + L".Rescue.";
        return Names{desktopPrefix() + id, events + L"Ready." + id, events + L"Beat." + id};
    }
};

bool isId(const std::wstring& id) {   // what tw::randomName makes: 32 hex digits
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](wchar_t ch) { return iswxdigit(ch) != 0; });
}

// ---------------------------------------------------------------- the way back
enum class Where { Rescue, Elsewhere, Unknown };

// Where is the user? Unknown: one of Windows' own secure screens (locked, Ctrl+Alt+Del, the
// administrator question). It goes back to where it came from, which may be the rescue screen.
Where userIsAt(const wchar_t* rescueDesktop) noexcept {
    const Desktop now(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
    wchar_t name[kNameLength];
    if (!nameOf(now.get(), name) || _wcsicmp(name, L"Winlogon") == 0 || _wcsicmp(name, L"Screen-saver") == 0)
        return Where::Unknown;
    return _wcsicmp(name, rescueDesktop) == 0 ? Where::Rescue : Where::Elsewhere;
}

// Takes the user from the rescue screen to `home`, and does not take the word of one call for it: it
// goes on until the user is seen to be elsewhere, or until `giveUp` (asked between two attempts) says
// to stop. Allocates nothing and throws nothing: it must work when nothing else does.
template <class GiveUp>
bool bringHome(const wchar_t* rescueDesktop, const wchar_t* home, GiveUp giveUp) noexcept {
    for (;;) {
        Where at = userIsAt(rescueDesktop);
        if (at == Where::Rescue) {
            // Opened by name each time: whatever became of a handle opened earlier does not matter.
            for (const wchar_t* name : {home, L"Default"}) {
                const Desktop to(OpenDesktopW(name, 0, FALSE, DESKTOP_SWITCHDESKTOP));
                if (to && SwitchDesktop(to.get())) break;
            }
            at = userIsAt(rescueDesktop);
        }
        if (at == Where::Elsewhere) return true;
        if (giveUp()) return false;
        heartbeat();
        Sleep(kRetryMs);
    }
}

// ---------------------------------------------------------------- the watcher
std::atomic<bool> g_open{false};

u64 creationTime(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? fileTimeToU64(created) : 0;
}

std::wstring childCommandLine(const std::wstring& program, const Opening& how, const std::wstring& id,
                              const std::wstring& back) {
    std::wstring cmd = quoteArg(program) + L" --rescue-child --rescue-id " + id;
    cmd += format(L" --rescue-parent %lu:%llu", GetCurrentProcessId(), creationTime(GetCurrentProcess()));
    cmd += L" --return-desktop " + quoteArg(back);
    if (how.recover != RecoveryRung::Everything) cmd += format(L" --recover %d", (int)how.recover);
    if (how.safeGraphics) cmd += L" --safe-mode";
    if (how.selectPid) cmd += format(L" --select %u", how.selectPid);
    if (!how.arguments.empty()) cmd += L" " + how.arguments;
    return cmd;
}

// Waits while the copy shown is there and responds. False: this program is ending meanwhile.
bool watch(HANDLE child, HANDLE beat, const Executor& workers) noexcept {
    const HANDLE both[2] = {child, beat};
    // counted in waits, not by the clock: a computer that slept for an hour is not a copy that was
    // silent for one
    DWORD silent = 0;
    while (silent < kSilentMs) {
        heartbeat();
        const DWORD r = WaitForMultipleObjects(2, both, FALSE, kPollMs);
        if (r == WAIT_OBJECT_0 + 1)
            silent = 0;
        else if (r == WAIT_TIMEOUT)
            silent += kPollMs;
        else
            return true;   // it has ended (or cannot be waited for)
        if (workers.ending()) return false;
    }
    TerminateProcess(child, 1);   // it is stuck
    return true;
}

// Runs for as long as the rescue screen is open. Returns why it did not work, or nothing when the
// user has been there and is back.
std::wstring stay(const Opening& how, const Executor& workers) {
    // Where the user is now: the place to come back to. Without knowing it there is no going away.
    std::wstring back;
    {
        const Desktop now(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
        wchar_t name[kNameLength];
        if (!nameOf(now.get(), name))
            return L"The rescue screen could not be opened: Windows does not say which desktop to come back to (" +
                   errorMessage(GetLastError()) + L")";
        back = name;
    }

    // The desktop is for the system, administrators and this user. When this copy runs as
    // administrator, programs with fewer rights cannot open windows on it: what is shown there is
    // ours alone. Without those rights any program of the same user could, once it knows the name.
    const std::wstring id = randomName();
    if (!isId(id)) return L"The rescue screen could not be prepared: Windows has no random numbers to name it with";
    const Names names = Names::of(id);
    ObjectSecurity own(true);
    if (!own.valid()) return L"The rescue screen could not be prepared: Windows would not say who may open it";
    const Desktop desk(CreateDesktopW(names.desktop.c_str(), nullptr, nullptr, 0, GENERIC_ALL, own.get()));
    if (!desk) return L"The rescue screen could not be created: " + errorMessage(GetLastError());
    const Handle ready(CreateEventW(own.get(), TRUE, FALSE, names.ready.c_str())),
        beat(CreateEventW(own.get(), FALSE, FALSE, names.beat.c_str()));
    if (!ready || !beat) return L"The rescue screen could not be prepared: " + errorMessage(GetLastError());

    const std::wstring& program = relaunchFile();
    if (program.empty())
        return L"The rescue screen could not be opened: Windows does not say for sure that the file this copy was "
               L"started from is still the same";
    std::wstring cmd = childCommandLine(program, how, id, back), where = L"WinSta0\\" + names.desktop;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = where.data();
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(program.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return L"The rescue screen could not be started: " + errorMessage(GetLastError());
    CloseHandle(pi.hThread);
    const Handle child(pi.hProcess);

    // Only switch once it has a window up: never show the user an empty screen.
    const HANDLE starting[2] = {ready.get(), child.get()};
    if (WaitForMultipleObjects(2, starting, FALSE, kStartMs) != WAIT_OBJECT_0) {
        TerminateProcess(child.get(), 1);
        return L"The rescue screen did not start.";
    }
    if (!SwitchDesktop(desk.get())) {
        const DWORD err = GetLastError();
        TerminateProcess(child.get(), 1);
        return L"Windows refused to switch to the rescue screen: " + errorMessage(err);
    }

    // From here on the user is on the rescue screen, and nothing below can fail for want of memory:
    // they get their desktop back.
    if (watch(child.get(), beat.get(), workers)) {
        bringHome(names.desktop.c_str(), back.c_str(), [] { return false; });
        WaitForSingleObject(child.get(), kEndMs);
    } else {
        // This program is ending and has only a moment. Where that is not enough (the computer is
        // locked), the copy shown is left running: it notices that its watcher has gone and takes
        // the user back itself.
        int tries = 0;
        if (bringHome(names.desktop.c_str(), back.c_str(), [&] { return ++tries >= kPatientTries; }))
            TerminateProcess(child.get(), 1);
    }
    return {};
}

}   // namespace

bool open(Opening how, const std::shared_ptr<Executor>& workers) {
    if (g_open.exchange(true)) return false;
    const auto closed = how.closed;
    const bool started = workers->run([how = std::move(how), workers] {
        setThreadRole(ThreadRole::Interactive);   // (the thread is this stay's alone, and ends with it)
        std::wstring problem;
        try {
            problem = stay(how, *workers);
        } catch (const std::bad_alloc&) {
            problem = L"The rescue screen could not be opened: out of memory";
        } catch (const std::exception&) {
            problem = L"The rescue screen could not be opened";
        }
        g_open.store(false);
        if (how.closed) how.closed(problem);
    });
    if (!started) {
        // It is not opened without somebody to watch over it.
        g_open.store(false);
        if (closed) closed(L"The rescue screen could not be opened: Windows has no thread to watch over it with");
    }
    return started;
}

bool isOpen() {
    return g_open.load();
}

// ================================================================ the copy shown there
namespace {
struct Child {
    Names names;
    std::wstring home;
    bool watcherNamed = false;   // (a build older than this one does not say who it is)
    Handle watcher;              // null although it was named: it has gone
    u32 watcherPid = 0;
    std::function<void()> close;
    std::atomic<u32> beats{0};           // how often the window's thread has said that it responds
    std::atomic<bool> onScreen{false};   // its window has shown its first picture
    Handle beat;                         // window's thread only
    bool saidReady = false;              // window's thread only
};
// Made by beginChild before there is a second thread that uses it, and never destroyed: the guard may
// outlive everything else.
Child* g_child = nullptr;

bool watcherIsThere(const Child& c) noexcept {
    return !c.watcherNamed || (c.watcher && WaitForSingleObject(c.watcher.get(), 0) == WAIT_TIMEOUT);
}

// Looks after this copy from the inside, on a thread that does not depend on its window: for when the
// watcher is not there, or is stuck itself.
DWORD WINAPI guard(void*) {
    setThreadRole(ThreadRole::Interactive);
    Child& c = *g_child;
    u32 heard = 0;
    DWORD silent = 0;
    for (;;) {
        heartbeat();
        Sleep(kPollMs);
        const u32 now = c.beats.load();
        silent = now == heard && now ? silent + kPollMs : 0;   // (nothing to miss before the first)
        heard = now;
        if (!watcherIsThere(c) || silent >= kGuardMs) break;
    }
    bringHome(c.names.desktop.c_str(), c.home.c_str(), [] { return false; });
    // Nobody can see this copy any more. An orderly end, if its window still can.
    try {
        if (c.close) c.close();
    } catch (const std::exception&) {}
    Sleep(kEndMs);
    endProcess(0);
}

void sayReady(Child& c) {
    if (c.saidReady) return;
    const Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, c.names.ready.c_str()));
    c.saidReady = ready && SetEvent(ready.get());
}
}   // namespace

bool beginChild(const std::wstring& id, const std::wstring& parent, const std::wstring& returnDesktop,
                std::function<void()> close) {
    if (g_child || !isId(id) || returnDesktop.empty() || returnDesktop.size() >= kNameLength) return false;
    auto c = std::make_unique<Child>();
    c->names = Names::of(id);
    c->home = returnDesktop;
    c->close = std::move(close);
    // The watcher, if it is what it says it is: a copy of this program, and the one that has that id
    // now is the one that wrote it down.
    c->watcherNamed = !parent.empty();
    const size_t colon = parent.find(L':');
    const std::optional<u32> pid = pidTyped(std::wstring_view(parent).substr(0, colon));
    if (pid && colon != std::wstring::npos) {
        const u64 created = _wcstoui64(parent.c_str() + colon + 1, nullptr, 10);
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, *pid));
        if (process && created && isSameProcess(process.get(), ProcRef(*pid, created)) && isCopyOfUs(process.get())) {
            c->watcher = std::move(process);
            c->watcherPid = *pid;
        }
    }
    g_child = c.release();
    // (Without a thread for the guard, childBeat() looks after the watcher.)
    if (const Handle thread{
            CreateThread(nullptr, 256 * 1024, guard, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)})
        SetThreadDescription(thread.get(), L"" TW_PRODUCT_NAME L" rescue screen guard");
    return true;
}

void childOnScreen() {
    if (!g_child) return;
    g_child->onScreen = true;
    sayReady(*g_child);
}

void childBeat() {
    if (!g_child) return;
    Child& c = *g_child;
    ++c.beats;
    if (c.onScreen) sayReady(c);   // (should it not have worked the first time)
    if (!c.beat) c.beat.reset(OpenEventW(EVENT_MODIFY_STATE, FALSE, c.names.beat.c_str()));
    if (c.beat) SetEvent(c.beat.get());
    if (!watcherIsThere(c) && c.close) c.close();
}

void leave() {
    if (!g_child) return;
    const Child& c = *g_child;
    // This copy may end once the user is back, or when there is a watcher to see to it. When there
    // is not, this is the only one who can.
    int tries = 0;
    bringHome(c.names.desktop.c_str(), c.home.c_str(), [&] { return ++tries >= kPatientTries && watcherIsThere(c); });
}

u32 watcherPid() {
    return g_child ? g_child->watcherPid : 0;
}

// ================================================================ any copy
std::wstring inputDesktopName() {
    const Desktop now(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
    wchar_t name[kNameLength];
    return nameOf(now.get(), name) ? std::wstring(name) : std::wstring();
}

bool somethingShown() {
    const std::wstring there = inputDesktopName();
    if (!startsWithI(there, desktopPrefix())) return false;
    const Desktop desk(OpenDesktopW(there.c_str(), 0, FALSE, DESKTOP_READOBJECTS | DESKTOP_ENUMERATE));
    bool shown = false;
    if (desk) {
        EnumDesktopWindows(
            desk.get(),
            [](HWND w, LPARAM found) -> BOOL {
                if (!IsWindowVisible(w)) return TRUE;
                *reinterpret_cast<bool*>(found) = true;
                return FALSE;
            },
            reinterpret_cast<LPARAM>(&shown));
    }
    return shown;
}

void leaveOrphaned() {
    const std::wstring prefix = desktopPrefix(), there = inputDesktopName();
    wchar_t mine[kNameLength];
    // (this one is not ours to close)
    const bool started = nameOf(GetThreadDesktop(GetCurrentThreadId()), mine) && startsWithI(mine, prefix);
    if (started) {
        // This copy was started on that desktop, and its windows would be made there. The thread is
        // moved while it has none; the desktop stays open for as long as the program runs.
        const HDESK normal = OpenDesktopW(L"Default", 0, FALSE, MAXIMUM_ALLOWED);
        if (normal && SetThreadDesktop(normal))
            setWindowDesktop(L"Default");
        else if (normal)
            CloseDesktop(normal);
    }
    if (!startsWithI(there, prefix)) return;
    int tries = 0;
    bringHome(there.c_str(), L"Default", [&] { return ++tries >= kPatientTries; });
}

}   // namespace app::rescue
