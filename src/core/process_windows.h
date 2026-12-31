// From a window to the program behind it, and from a program to its windows.
//
// What a window says about itself is up to the program that made it: any program may register a
// window class called "Ghost" or "WorkerW". Wherever such a name decides something here, the
// process that owns the window is checked as well.
#pragma once

#include <exception>
#include <new>
#include <system_error>
#include <type_traits>

#include "core/common.h"
#include "core/resilience_resources.h"

namespace tw {

// ---------------------------------------------------------------- the rescue screen's view of windows
// The rescue screen runs on a desktop of its own, from which other programs' windows cannot be seen.
// Threads that look at those windows attach to the user's normal desktop instead (a thread can do
// that as long as it owns no windows itself), and programs are started there. Which desktop that is
// holds for the whole process and is set once, by the copy that shows the rescue screen. It takes
// effect whenever it is set: a sampler that is already running moves over with its next sample.
void setWindowDesktop(const std::wstring& name);   // "" = the desktop this program's threads are on
std::wstring windowDesktop();

// Attaches the calling thread to the user's normal desktop for as long as the object lives, then
// takes it back and closes the desktop. Does nothing when no other desktop was named.
class WindowDesktopScope {
public:
    WindowDesktopScope();
    ~WindowDesktopScope();
    WindowDesktopScope(const WindowDesktopScope&) = delete;
    WindowDesktopScope& operator=(const WindowDesktopScope&) = delete;
    bool attached() const { return attached_; }   // the thread sees the user's windows
    bool current() const;                         // no other desktop has been named since

private:
    u32 generation_;
    HDESK before_ = nullptr, desk_ = nullptr;
    bool attached_ = false;
};

// The desktop a program is started on, as STARTUPINFO takes it ("WinSta0\Default"): the user's normal
// one when this program runs on the rescue screen, or its window would vanish with that screen. ""
// otherwise: this program's own.
std::wstring desktopForPrograms();

enum class WindowReach : u8 {
    Ran,
    NoThread,   // Windows has no thread to give
    NoDesktop   // the user's desktop cannot be opened from here
};
// Runs `work` where it can see other programs' windows: right here, or, when another desktop was named,
// on a short-lived thread attached to that one (this one cannot attach once it owns a window). Unless
// the answer is Ran, `work` has not run. An exception out of it is passed on.
template <class F>
WindowReach onWindowDesktop(F&& work) {
    if (windowDesktop().empty()) {
        work();
        return WindowReach::Ran;
    }
    WindowReach reach = WindowReach::NoDesktop;
    std::exception_ptr thrown;
    try {
        std::thread([&] {
            try {
                setThreadRole(ThreadRole::Background);   // (as every thread of ours: see core/resilience_resources.h)
                const WindowDesktopScope there;
                if (!there.attached()) return;
                reach = WindowReach::Ran;
                work();
            } catch (...) {
                thrown = std::current_exception();   // it must not leave its thread by itself
            }
        }).join();
    } catch (const std::system_error&) {
        return WindowReach::NoThread;
    }
    if (thrown) std::rethrow_exception(thrown);
    return reach;
}

// ---------------------------------------------------------------- whose window is it
// Windows shows a "ghost" in place of a window that has stopped responding, and the ghost belongs to
// the Desktop Window Manager. Returns the hung window a ghost stands for (the window itself when it
// is not a ghost, or when Windows will not say).
HWND resolveGhostWindow(HWND hwnd);

// The process behind a top-level window: the hung program behind a ghost, the hosted app behind the
// frame Windows draws around packaged apps. 0 when it cannot be told: a ghost that Windows will not
// explain is never blamed on the window manager.
u32 processOfWindow(HWND topLevel);

// The desktop and the taskbar: windows of the shell that stand for no program.
bool isShellFurniture(HWND topLevel);

// A window that stands for a program the way the taskbar sees it: visible, with a title, not a tool
// window, not owned by another window, not hidden by the compositor, not a part of the shell. Never
// blocks, whatever state the window's program is in.
bool isAppWindow(HWND hwnd, std::wstring* title, u32* pid);

// The process that owns the window at a point on the screen (0 if none, or if it cannot be told).
u32 processFromPoint(POINT screenPoint);

// ---------------------------------------------------------------- the windows of a program
// Calls fn(HWND) for every top-level window on this thread's desktop, topmost first, until fn returns
// false. fn may run out of memory: the exception is held back while Windows' own code is on the
// stack, which it must not pass through, and thrown again from here.
template <class F>
void forEachTopWindow(F&& fn) {
    struct Walk {
        std::remove_reference_t<F>* fn;
        bool failed;
    } walk{&fn, false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) noexcept -> BOOL {
            auto* w = reinterpret_cast<Walk*>(lp);
            try {
                return (*w->fn)(hwnd) ? TRUE : FALSE;
            } catch (...) {
                w->failed = true;
                return FALSE;
            }
        },
        reinterpret_cast<LPARAM>(&walk));
    if (walk.failed) throw std::bad_alloc();   // an allocation is the only thing that fails in there
}

enum class WindowSet : u8 {
    App,         // the windows the user would name as the program's (isAppWindow): to be closed or brought to the front
    AnyVisible   // tool windows and dialogs too: any of them leads the window manager to the program
};
// Topmost first, at most `most` of them.
std::vector<HWND> windowsOfProcess(u32 pid, WindowSet which, size_t most = SIZE_MAX);

// Tells the window manager to end the program that owns a window, by force if need be. False when
// this Windows does not offer that, or refused.
bool endTaskOfWindow(HWND hwnd);

}   // namespace tw
