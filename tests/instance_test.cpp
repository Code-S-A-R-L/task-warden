// Tests for app/instance: how a copy of the program that is started finds the one that already runs.
// Here the copies are this test program, started again in one of the roles below; they look for each
// other under a name of the test's own, so that no real copy of Task Warden is asked or found. None
// of them has a window that anybody could see.
#include "harness.h"

#include "app/instance.h"
#include "core/hardening.h"
#include "hooks/app_instance.h"

using namespace tests;
using app::Instance;
using Standing = Instance::Standing;

namespace {

constexpr UINT kComeForward = WM_APP + 1;
constexpr int kStoodAt = 100;   // exit codes of the copies: this, and where they stood

const wchar_t* standingName(Standing s) {
    switch (s) {
        case Standing::Registered: return L"registered";
        case Standing::HandedOver: return L"handed over";
        case Standing::AlreadyThere: return L"already there";
        case Standing::OnItsOwn: return L"on its own";
    }
    return L"?";
}

// What the test and the copies tell each other.
struct Signals {
    explicit Signals(const std::wstring& name)
        : ready(CreateEventW(nullptr, TRUE, FALSE, (name + L"_ready").c_str())),
          quit(CreateEventW(nullptr, TRUE, FALSE, (name + L"_quit").c_str())),
          called(CreateSemaphoreW(nullptr, 0, 1000, (name + L"_called").c_str())) {
        if (!ready || !quit || !called) abandon(L"no events: " + errorMessage(GetLastError()));
    }
    const Handle ready, quit, called;   // `called`: once for each request that a window has answered
};
std::wstring newName() {
    return kPrefix + randomName();
}

// copy <role> <instance name> <signals>
//   answers: takes the place and comes forward when it is asked
//   hangs:   takes the place, and its window never looks at a message again
//   races:   like answers, but begins when it sees `quit` (the starting signal of all), and ends by itself
//   squats<n>: is not Task Warden, and takes so many of its names
int copyMain(const std::wstring& role, const std::wstring& instanceName, const std::wstring& signalName) {
    prepareProcess();
    Signals signals(signalName);
    app::hooks::setInstanceName(instanceName);
    if (role.starts_with(L"squats")) {
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        std::vector<Handle> pipes;
        for (int i = 0; i < _wtoi(role.c_str() + 6); ++i) {
            // (as pipeName in app/instance.cpp has it)
            const std::wstring pipe =
                format(L"\\\\.\\pipe\\TaskWarden%s.%lu.%d", app::instanceSuffix().c_str(), session, i);
            pipes.emplace_back(CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_DUPLEX,
                                                PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 256, 256, 0, nullptr));
            if (!pipes.back()) return 1;
        }
        SetEvent(signals.ready.get());
        WaitForSingleObject(signals.quit.get(), 120000);
        return 0;
    }
    const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!window) return 2;
    if (role == L"races") {
        SetEvent(signals.ready.get());
        WaitForSingleObject(signals.quit.get(), 60000);
    }
    Instance instance;
    const Standing standing = instance.enter(false);
    if (standing != Standing::Registered) return kStoodAt + static_cast<int>(standing);
    instance.attach(window, kComeForward);
    SetEvent(signals.ready.get());
    if (role == L"hangs") {
        WaitForSingleObject(signals.quit.get(), 120000);
        return kStoodAt + static_cast<int>(standing);
    }
    // The one that has the place in a race stays for as long as the others can still be asking.
    const u64 until = GetTickCount64() + (role == L"races" ? 8000 : 120000);
    const HANDLE quit = signals.quit.get();
    while (GetTickCount64() < until) {
        const DWORD woke = role == L"races" ? MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT)
                                            : MsgWaitForMultipleObjects(1, &quit, FALSE, 1000, QS_ALLINPUT);
        if (role != L"races" && woke == WAIT_OBJECT_0) break;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.hwnd == window && msg.message == kComeForward) {
                instance.acknowledge();
                ReleaseSemaphore(signals.called.get(), 1, nullptr);
            }
            DispatchMessageW(&msg);
        }
    }
    return kStoodAt + static_cast<int>(standing);
}

// A copy in one of these roles, once it is where it should be.
struct Copy {
    Copy(const wchar_t* role, const std::wstring& instanceName, const std::wstring& program = exePath())
        : signalName(newName()), signals(signalName) {
        process.start(program, std::wstring(L"copy ") + role + L" " + instanceName + L" " + signalName);
        const HANDLE either[] = {signals.ready.get(), process.handle()};
        if (WaitForMultipleObjects(2, either, FALSE, 60000) != WAIT_OBJECT_0)
            abandon(std::wstring(role) + format(L": the copy did not get ready (exit code %lu)", process.exitCode()));
    }
    bool wasCalled(DWORD ms = 20000) const { return WaitForSingleObject(signals.called.get(), ms) == WAIT_OBJECT_0; }
    const std::wstring signalName;
    const Signals signals;
    Child process;
};

// The name under which this program and the copies it starts look for each other. A program decides on it
// once, so it is the same for all cases: each leaves the place as it found it, with nobody in it.
const std::wstring& ourName() {
    static const std::wstring name = [] {
        const std::wstring made = newName();
        app::hooks::setInstanceName(made);
        return made;
    }();
    return name;
}

void check(Standing got, Standing wanted, const wchar_t* what,
           const std::source_location& at = std::source_location::current()) {
    expect(got == wanted, std::wstring(what) + L": " + standingName(wanted), standingName(got), at);
}

void testAlone() {
    ourName();
    Instance only;
    check(only.enter(false), Standing::Registered, L"nobody else is there");
    CHECK(!only.stuckCopyLeft() && !only.beside());
    only.release();
    only.release();   // (twice is no harm)
    Instance next;
    check(next.enter(true), Standing::Registered, L"the place of one that has left is free");
}

void testRunningCopy() {
    Copy running(L"answers", ourName());
    for (int i = 0; i < 3; ++i) {   // somebody who presses the keys again and again
        Instance second;
        const double t0 = monotonicSeconds();
        check(second.enter(false), Standing::HandedOver, L"a copy runs, and answers");
        const double took = monotonicSeconds() - t0;
        expect(running.wasCalled() && took < Instance::kAnswerMs / 1000.0,
               L"it was asked to come forward, and nobody had to wait", format(L"%.2f s", took));
    }
    Instance quiet;
    check(quiet.enter(true), Standing::AlreadyThere, L"a start nobody waits for");
    expect(!running.wasCalled(500) && running.process.running(), L"it is left alone then");
    // Copies under another name do not know of it. (One is ready when it has taken a place, see copyMain; had it
    // found this one, it would have handed over and ended.)
    const Copy other(L"answers", newName());
    expect(other.process.running() && !running.wasCalled(500),
           L"under another name it has a place of its own, and asks nobody");
}

void testHungCopy() {
    {
        Copy hung(L"hangs", ourName());
        Instance second;
        const double t0 = monotonicSeconds();
        check(second.enter(false), Standing::Registered, L"a copy whose window does not react");
        const double took = monotonicSeconds() - t0;
        expect(!hung.process.running() && !second.stuckCopyLeft(), L"it is ended, and its place taken");
        expect(took >= Instance::kAnswerMs / 1000.0 - 0.1 && took < 30, L"after it had its time to answer",
               format(L"%.2f s", took));
    }
    {   // frozen as a whole: not even its listener answers
        Copy frozen(L"answers", ourName());
        if (!CHECK(action::suspend(frozen.process.ref(), action::IfCritical::Refuse).ok())) return;
        Instance second;
        check(second.enter(false), Standing::Registered, L"a copy that is suspended");
        CHECK(!frozen.process.running());
    }
}

// Several starts at the very same moment: one of them has the place, the others find it.
void testRace() {
    const std::wstring signalName = newName();
    const Signals signals(signalName);
    constexpr size_t kCopies = 6;
    std::vector<std::unique_ptr<Child>> copies;
    for (size_t i = 0; i < kCopies; ++i) {
        copies.push_back(std::make_unique<Child>());
        copies.back()->start(exePath(), L"copy races " + ourName() + L" " + signalName);
    }
    Sleep(1500);   // (they wait at the start)
    SetEvent(signals.quit.get());
    size_t registered = 0, handedOver = 0;
    std::wstring all;
    for (const auto& c : copies) {
        if (!c->waitForEnd(60000)) abandon(L"a copy did not end");
        const int stood = static_cast<int>(c->exitCode()) - kStoodAt;
        registered += stood == static_cast<int>(Standing::Registered);
        handedOver += stood == static_cast<int>(Standing::HandedOver);
        all += format(L"%d ", stood);
    }
    expect(registered == 1 && handedOver == kCopies - 1,
           L"of six copies started at once one has the place, and the others handed over to it", all);
}

// The names can be taken by any program. (A copy of this one under another name and in another place, which
// does not say that it is Task Warden.)
void testStranger() {
    const TempFolder folder(L"stranger");
    const std::wstring program = folder.file(L"stranger.exe");
    if (!CopyFileW(exePath().c_str(), program.c_str(), TRUE))
        abandon(L"no copy of this program: " + errorMessage(GetLastError()));
    {
        Copy stranger(L"squats2", ourName(), program);
        Instance mine;
        check(mine.enter(false), Standing::Registered, L"two of the names are in other hands");
        expect(stranger.process.running() && !mine.beside(), L"whoever has them is neither asked nor ended");
        // The next copy finds this one all the same: seen from there, this process is the running copy.
        Child next;
        next.start(exePath(), L"copy answers " + ourName() + L" " + newName());
        // ("starting": there is no window yet)
        CHECK(next.waitForEnd(60000) &&
              next.exitCode() == static_cast<DWORD>(kStoodAt + static_cast<int>(Standing::HandedOver)));
    }
    {
        Copy stranger(L"squats4", ourName(), program);
        Instance mine;
        check(mine.enter(false), Standing::OnItsOwn, L"all names are in other hands");
        CHECK(stranger.process.running());
        SetEvent(stranger.signals.quit.get());
        CHECK(stranger.process.waitForEnd(20000));
        Instance later;
        check(later.enter(false), Standing::Registered, L"once they are free again");
    }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && !wcscmp(argv[1], L"copy")) return copyMain(argv[2], argv[3], argv[4]);
    return runCases(argc, argv, L"instance_test",
                    {{L"alone", L"the first copy", testAlone},
                     {L"running", L"a second copy while the first runs", testRunningCopy},
                     {L"hung", L"a copy that hangs, or is frozen", testHungCopy},
                     {L"race", L"several copies started at once", testRace},
                     {L"stranger", L"names that another program has taken", testStranger}});
}
