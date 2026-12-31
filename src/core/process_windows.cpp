#include "core/process_windows.h"

#include <dwmapi.h>

#include "core/process_facts.h"

namespace tw {

// ================================================================ the rescue screen's view of windows
namespace {
std::mutex g_desktopMu;
std::wstring g_desktopName;                // the desktop other programs' windows live on, when not ours
std::atomic<u32> g_desktopGeneration{0};   // counts how often that was changed
}   // namespace

void setWindowDesktop(const std::wstring& name) {
    std::lock_guard lk(g_desktopMu);
    g_desktopName = name;
    ++g_desktopGeneration;
}

std::wstring windowDesktop() {
    std::lock_guard lk(g_desktopMu);
    return g_desktopName;
}

std::wstring desktopForPrograms() {
    const std::wstring name = windowDesktop();
    return name.empty() ? name : L"WinSta0\\" + name;
}

WindowDesktopScope::WindowDesktopScope() : generation_(g_desktopGeneration.load()) {
    const std::wstring name = windowDesktop();
    if (name.empty()) {
        attached_ = true;
        return;
    }
    before_ = GetThreadDesktop(GetCurrentThreadId());   // (not ours to close)
    desk_ = OpenDesktopW(name.c_str(), 0, FALSE, DESKTOP_READOBJECTS | DESKTOP_ENUMERATE | DESKTOP_WRITEOBJECTS);
    attached_ = desk_ && SetThreadDesktop(desk_);
}

WindowDesktopScope::~WindowDesktopScope() {
    if (!desk_) return;
    if (attached_ && before_) SetThreadDesktop(before_);
    CloseDesktop(desk_);   // a desktop handle belongs to the process: left open, it would outlive the thread
}

bool WindowDesktopScope::current() const {
    return generation_ == g_desktopGeneration.load(std::memory_order_relaxed);
}

// ================================================================ two functions of user32 that need care
// Neither is a supported interface, so both are looked up by name when they are used: a Windows without
// them loses a convenience and nothing else. Both are there in user32 of Windows 11 (build 26300).
//  - HungWindowFromGhostWindow is not documented: a window in, a window out, null when the first is
//    not a ghost. What it returns is only compared, and passed to functions that check window
//    handles themselves. Without it a hung window stays "cannot tell whose it is".
//  - EndTask is documented as not for general use; the form is the one winuser.h gives. It is the last
//    resort of ending a program. Without it that step is left out.
namespace {
using GhostLookup = HWND(WINAPI*)(HWND ghost);
using EndTaskCall = BOOL(WINAPI*)(HWND hwnd, BOOL shutDown, BOOL force);

template <class Fn>
Fn user32Function(const char* name) {
    if (!haveDll(L"user32.dll")) return nullptr;
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 ? reinterpret_cast<Fn>(GetProcAddress(user32, name)) : nullptr;
}
}   // namespace

bool endTaskOfWindow(HWND hwnd) {
    const auto endTask = user32Function<EndTaskCall>("EndTask");
    return endTask && endTask(hwnd, FALSE, TRUE);
}

// ================================================================ whose window is it
namespace {
constexpr int kMaxTitle = 300;   // characters of a window's title that are kept

// The name of a window's class. Longer ones are cut off, which cannot make them equal to the short
// ones looked for here.
struct ClassName {
    wchar_t text[64] = L"";
    explicit ClassName(HWND hwnd) { GetClassNameW(hwnd, text, _countof(text)); }
    bool is(const wchar_t* name) const { return wcscmp(text, name) == 0; }
};

u32 ownerOf(HWND hwnd) {
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    return pid;
}

// Is that process Windows' own compositor? (Asked only about windows that call themselves ghosts.)
bool isWindowManager(u32 pid) {
    std::wstring name;
    if (!pid || !facts::imageNameById(pid, name)) return false;
    const facts::CoreProgram* core = facts::coreProgram(ntPathToDos(name));
    return core && core->owner == facts::CoreProgram::Owner::WindowManager;
}

// The window and the process that are really meant by a top-level window. pid 0: cannot tell.
struct Behind {
    HWND hwnd;
    u32 pid;
};
Behind behindWindow(HWND hwnd, const ClassName& cls) {
    Behind b{hwnd, ownerOf(hwnd)};
    bool frame = cls.is(L"ApplicationFrameWindow");
    if (cls.is(L"Ghost")) {
        const HWND real = resolveGhostWindow(hwnd);
        if (real != hwnd) {
            b = {real, ownerOf(real)};
            frame = ClassName(real).is(L"ApplicationFrameWindow");
        } else if (isWindowManager(b.pid)) {
            b.pid = 0;
        }   // (otherwise a program chose this name for a window of its own)
    }
    if (frame) {
        // The frame belongs to ApplicationFrameHost; the app itself owns the window inside it.
        if (const u32 app = ownerOf(FindWindowExW(b.hwnd, nullptr, L"Windows.UI.Core.CoreWindow", nullptr)))
            b.pid = app;
    }
    return b;
}

bool isFurniture(HWND hwnd, const ClassName& cls) {
    if (!cls.is(L"Progman") && !cls.is(L"WorkerW") && !cls.is(L"Shell_TrayWnd") && !cls.is(L"Shell_SecondaryTrayWnd"))
        return false;
    const u32 shell = ownerOf(GetShellWindow());
    return shell && ownerOf(hwnd) == shell;
}
}   // namespace

HWND resolveGhostWindow(HWND hwnd) {
    if (!hwnd || !ClassName(hwnd).is(L"Ghost")) return hwnd;
    const auto lookup = user32Function<GhostLookup>("HungWindowFromGhostWindow");
    const HWND real = lookup ? lookup(hwnd) : nullptr;
    return real ? real : hwnd;
}

u32 processOfWindow(HWND topLevel) {
    return topLevel ? behindWindow(topLevel, ClassName(topLevel)).pid : 0;
}

bool isShellFurniture(HWND topLevel) {
    return topLevel && isFurniture(topLevel, ClassName(topLevel));
}

namespace {
// Whether windows can be cloaked at all, and asked about it. A yes is kept: this comes up for every
// window in every sample. A no may be a shortage that passes, so that is asked again.
bool haveCompositor() {
    static std::atomic<bool> yes{false};
    if (yes.load(std::memory_order_relaxed)) return true;
    const bool have = haveDll(L"dwmapi.dll");
    if (have) yes.store(true, std::memory_order_relaxed);
    return have;
}
}   // namespace

bool isAppWindow(HWND hwnd, std::wstring* title, u32* pid) {
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return false;
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    int cloaked = 0;
    if (haveCompositor() && SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    wchar_t text[kMaxTitle];
    int length = InternalGetWindowText(hwnd, text, _countof(text));   // never blocks on a hung target
    if (length <= 0) return false;
    const ClassName cls(hwnd);
    if (isFurniture(hwnd, cls)) return false;
    const Behind real = behindWindow(hwnd, cls);
    if (!real.pid) return false;
    if (title) {
        if (real.hwnd != hwnd) {   // the hung window's own title, not the "(Not Responding)" of its ghost
            wchar_t own[kMaxTitle];
            const int n = InternalGetWindowText(real.hwnd, own, _countof(own));
            if (n > 0) {
                wmemcpy(text, own, static_cast<size_t>(n));
                length = n;
            }
        }
        title->assign(text, static_cast<size_t>(length));
    }
    if (pid) *pid = real.pid;
    return true;
}

u32 processFromPoint(POINT screenPoint) {
    const HWND hwnd = WindowFromPoint(screenPoint);
    if (!hwnd) return 0;
    const HWND top = GetAncestor(hwnd, GA_ROOT);
    return processOfWindow(top ? top : hwnd);
}

// ================================================================ the windows of a program
std::vector<HWND> windowsOfProcess(u32 pid, WindowSet which, size_t most) {
    std::vector<HWND> found;
    if (!pid || !most) return found;
    forEachTopWindow([&](HWND hwnd) {
        if (which == WindowSet::App) {
            u32 owner = 0;
            if (isAppWindow(hwnd, nullptr, &owner) && owner == pid) found.push_back(hwnd);
        } else if (IsWindowVisible(hwnd)) {
            const Behind real = behindWindow(hwnd, ClassName(hwnd));
            if (real.pid == pid) found.push_back(real.hwnd);
        }
        return found.size() < most;
    });
    return found;
}

}   // namespace tw
