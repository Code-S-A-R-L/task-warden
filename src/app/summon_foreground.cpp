#include "app/summon_foreground.h"

#include <dwmapi.h>

#include "core/owned.h"
#include "core/process_windows.h"

namespace app {

using namespace tw;

namespace {

// How much of us has to be hidden before a window counts as covering us: this share of our area.
constexpr double kCoveringShare = 0.30;
// A window that is not maximized has rounded corners and an invisible border for resizing: this many
// pixels along each edge may show what is behind.
constexpr LONG kSeeThroughEdge = 12;

bool contains(const RECT& outer, const RECT& inner) {
    return outer.left <= inner.left && outer.top <= inner.top && outer.right >= inner.right &&
           outer.bottom >= inner.bottom;
}

bool monitorRect(HWND w, RECT& out) {
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    out = mi.rcMonitor;
    return true;
}

// Not on screen although "visible": on another virtual desktop, or a suspended app.
bool isCloaked(HWND w) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

// The first window, from the front of the screen back to `me`, that belongs to another program, is
// on screen, has none of the extended styles in `ignored`, and for which wanted(window) says yes.
template <class Wanted>
HWND firstInFrontOf(HWND me, LONG_PTR ignored, Wanted wanted) {
    const bool compositor = haveDll(L"dwmapi.dll");   // without it nothing is cloaked. (Asked once: it takes a lock.)
    const DWORD self = GetCurrentProcessId();
    HWND found = nullptr;
    forEachTopWindow([&](HWND w) {
        if (w == me) return false;   // everything from here on is behind us
        if (!IsWindowVisible(w) || IsIconic(w)) return true;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == self || (GetWindowLongPtrW(w, GWL_EXSTYLE) & ignored) || (compositor && isCloaked(w)) || !wanted(w))
            return true;
        found = w;
        return false;
    });
    return found;
}

// ---------------------------------------------------------------- undocumented or discouraged
template <class F>
F user32Function(const char* name) {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 ? reinterpret_cast<F>(GetProcAddress(user32, name)) : nullptr;
}

// The stand-in Windows shows in place of a hung window. Undocumented (an export of user32 since
// Windows Vista); without it only the hung window itself is minimized, and we are in front of the
// stand-in anyway.
HWND ghostOf(HWND hung) {
    using Lookup = HWND(WINAPI*)(HWND);
    static const Lookup lookup = user32Function<Lookup>("GhostWindowFromHungWindow");
    const HWND ghost = lookup ? lookup(hung) : nullptr;
    return ghost == hung ? nullptr : ghost;
}

// What Alt+Tab does to the window it ends on. Documented, but "not intended for general use" and
// announced as something that may go away: so it is looked up, and skipped when it is not there.
void switchTo(HWND me) {
    using Switch = void(WINAPI*)(HWND, BOOL);
    static const Switch switchToThisWindow = user32Function<Switch>("SwitchToThisWindow");
    if (switchToThisWindow) switchToThisWindow(me, TRUE);
}

bool send(const INPUT* events, UINT count) {
    return SendInput(count, const_cast<INPUT*>(events), sizeof(INPUT)) == count;
}

bool isDown(int vk) {
    return GetAsyncKeyState(vk) < 0;
}

}   // namespace

// ================================================================ what is where
bool isShellSurface(HWND w) {
    return isShellFurniture(w) || processOfWindow(w) == 0;
}

bool isHung(HWND w) {
    if (resolveGhostWindow(w) != w || IsHungAppWindow(w)) return true;
    // A stand-in that Windows does not trace back is one for a hung window all the same.
    return IsWindow(w) && !isShellFurniture(w) && processOfWindow(w) == 0;
}

bool reachesOverItsMonitor(HWND w) {
    RECT mine{}, monitor{};
    return GetWindowRect(w, &mine) && monitorRect(w, monitor) && contains(mine, monitor);
}

bool fillsItsScreen(HWND w) {
    if (!reachesOverItsMonitor(w)) return false;
    // A maximized window reaches over its monitor too, by its frame on every side, wherever no
    // taskbar keeps a strip for itself (a second screen, a taskbar that hides). It keeps its title
    // bar or at least its sizing border; a program that goes full screen gives up both.
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    const bool titled = (style & WS_CAPTION) == WS_CAPTION;
    if (IsZoomed(w)) return !titled && !(style & WS_THICKFRAME);
    if (!titled) return true;
    // A window with a title bar that was pulled larger than the screen: full screen only if none of
    // that frame can be seen, that is, if what it draws itself covers the monitor.
    RECT client{}, monitor{};
    POINT origin{};
    if (!GetClientRect(w, &client) || !ClientToScreen(w, &origin) || !monitorRect(w, monitor)) return false;
    OffsetRect(&client, origin.x, origin.y);
    return contains(client, monitor);
}

HWND windowCovering(HWND me) {
    RECT mine{};
    if (!GetWindowRect(me, &mine)) return nullptr;
    const double area = (double)(mine.right - mine.left) * (double)(mine.bottom - mine.top);
    if (area <= 0) return nullptr;
    // (Not those that let clicks through or can never be activated: overlays, drawn over everything on purpose.)
    return firstInFrontOf(me, WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, [&](HWND w) {
        RECT r{}, cut{};
        if (!GetWindowRect(w, &r) || !IntersectRect(&cut, &r, &mine)) return false;
        return (double)(cut.right - cut.left) * (double)(cut.bottom - cut.top) >= area * kCoveringShare;
    });
}

bool hiddenBehind(HWND me) {
    RECT mine{};
    if (!haveDll(L"dwmapi.dll") || !GetWindowRect(me, &mine)) return false;
    return firstInFrontOf(me, WS_EX_TRANSPARENT | WS_EX_LAYERED, [&](HWND w) {
               RECT r{}, box{};
               if (!GetWindowRect(w, &r)) return false;
               const LONG edge = IsZoomed(w) || reachesOverItsMonitor(w) ? 0 : kSeeThroughEdge;
               InflateRect(&r, -edge, -edge);
               return contains(r, mine) && GetWindowRgnBox(w, &box) == ERROR;   // (no region: no shape of its own)
           }) != nullptr;
}

bool onInputDesktop() {
    BOOL input = TRUE;
    DWORD needed = 0;
    return !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO, &input, sizeof(input), &needed) ||
           input;
}

// ================================================================ getting a hung window out of the way
ForeignWindow ForeignWindow::note(HWND w) {
    ForeignWindow f;
    f.window = w;
    if (w) f.thread = GetWindowThreadProcessId(w, &f.pid);
    return f;
}

bool ForeignWindow::still() const {
    DWORD owner = 0;
    return window && thread && GetWindowThreadProcessId(window, &owner) == thread && owner == pid;
}

void pushAside(const ForeignWindow& target, Executor& workers) {
    // On a thread of its own, so that whatever the window manager does with a hung window, it cannot
    // take our window thread with it.
    workers.run([target] {
        if (!target.still()) return;   // it has gone meanwhile, and the handle may be another window's
        // SW_FORCEMINIMIZE is the one show command made for windows of another thread that does not
        // respond; it has to be the direct call (the "async" form is only queued to that thread,
        // which never reads its queue again).
        ShowWindow(target.window, SW_FORCEMINIMIZE);
        SetWindowPos(target.window, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        // A hung window that Windows has already put a stand-in in front of is not what is on screen
        // any more: the stand-in is, and that one does respond. Minimize it as well.
        if (const HWND ghost = ghostOf(target.window)) ShowWindowAsync(ghost, SW_MINIMIZE);
    });
}

// ================================================================ coming to the front
// The last way of asking, and the only one that needs no made-up input (which Windows refuses while
// input is blocked, or filtered by another program): a thread whose input is joined to that of the
// thread in front is, to Windows, that program asking - and the program in front may hand the
// foreground on. Joined to a thread that stops responding at that very moment, the asker waits
// with it. So it is not this thread that joins, but one made for it, and it is waited for only
// briefly: a frozen program then costs that one thread, never the window.
constexpr DWORD kAskThroughWaitMs = 150;
void askThroughTheirInput(HWND me, Executor& workers) {
    const HWND front = GetForegroundWindow();
    const DWORD theirs = front && front != me ? GetWindowThreadProcessId(front, nullptr) : 0;
    if (!theirs || theirs == GetCurrentThreadId()) return;
    struct Asked {
        Handle done;
    };
    const auto asked = std::make_shared<Asked>();
    asked->done.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!asked->done) return;
    const bool started = workers.run([asked, me, theirs] {
        MSG none;
        // (a thread has an input queue to join only once it has asked for a message)
        PeekMessageW(&none, nullptr, 0, 0, PM_NOREMOVE);
        const DWORD mine = GetCurrentThreadId();
        if (AttachThreadInput(mine, theirs, TRUE)) {
            SetForegroundWindow(me);
            BringWindowToTop(me);
            AttachThreadInput(mine, theirs, FALSE);
        }
        SetEvent(asked->done.get());
    });
    if (started) WaitForSingleObject(asked->done.get(), kAskThroughWaitMs);
}

// Windows refuses the foreground to programs it thinks the user is not working with. Somebody who
// pressed Ctrl+Shift+Esc is asking for exactly us, so each refusal is answered with the next,
// stronger, way of asking. No key the other program could act on is sent to it while the user
// holds others, and this thread's own input queue is never joined to another program's: one that
// stops responding at that moment would take this thread with it (see askThroughTheirInput).
ForegroundResult forceForeground(HWND me, Executor& workers) {
    ForegroundResult result;
    const auto got = [&] {
        return result.inFront = GetForegroundWindow() == me;
    };
    // The documented way. It is granted when the copy that called us handed on its right to the
    // foreground (see Instance::summon), or when nothing else claims it.
    BringWindowToTop(me);
    SetForegroundWindow(me);
    if (got()) return result;

    // Whoever made the last input event may take the foreground: make one that does nothing at all
    // (a mouse event that neither moves nor presses anything). Refused when the program in front has
    // higher rights than we have.
    INPUT nothing{};
    nothing.type = INPUT_MOUSE;
    if (send(&nothing, 1)) {
        SetForegroundWindow(me);
        if (got()) return result;
    }

    // A program can lock the foreground; a press of ALT lifts that lock (LockSetForegroundWindow
    // documents it). It is a real key, and the program in front sees it: so not while the user holds
    // a key it would combine with (Alt+Shift switches the input language), and with an unassigned key
    // pressed in between, so that it is not the lone ALT that opens a menu.
    if (!isDown(VK_SHIFT) && !isDown(VK_CONTROL) && !isDown(VK_MENU) && !isDown(VK_LWIN) && !isDown(VK_RWIN)) {
        constexpr WORD kUnassignedKey = 0xE8;
        INPUT keys[4]{};
        for (INPUT& k : keys)
            k.type = INPUT_KEYBOARD;
        keys[0].ki.wVk = keys[3].ki.wVk = VK_MENU;
        keys[1].ki.wVk = keys[2].ki.wVk = kUnassignedKey;
        keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
        if (send(keys, 3)) {
            result.pressedAlt = true;
            SetForegroundWindow(me);
        }
        send(keys + 3, 1);   // (in any case: ALT must not stay down)
        if (got()) return result;
    }

    switchTo(me);
    if (got()) return result;

    // Restoring a minimized window activates it.
    ShowWindow(me, SW_MINIMIZE);
    ShowWindow(me, SW_RESTORE);
    SetForegroundWindow(me);
    if (got()) return result;

    askThroughTheirInput(me, workers);
    got();
    return result;
}

// ================================================================ is it really on the screen?
OnScreen compareWithScreen(HWND me, const ui::Canvas& frame) {
    // Three strips across the window, each a few pixels high, and points spread over them.
    constexpr int kStrips = 3, kStripHeight = 8, kColumns = 64, kRowStep = 2;
    // nearer to the border than this the window's rounded corners show something else
    constexpr int kEdge = 12;
    constexpr int kSmallest = 96;    // a window smaller than this says nothing
    constexpr int kTolerance = 12;   // difference per colour channel that still is the same colour
    constexpr int kEnoughPoints = 100, kSamePercent = 60;
    constexpr double kSamePattern = 0.90;   // correlation from which on two pictures are the same one in other colours

    const u32* ours = frame.frame();
    const int w = frame.frameWidth(), h = frame.frameHeight();
    if (!IsWindowVisible(me) || IsIconic(me) || !ours || w < kSmallest || h < kSmallest) return OnScreen::Unknown;
    POINT origin{0, 0};
    if (!ClientToScreen(me, &origin)) return OnScreen::Unknown;

    struct ScreenDc {
        HDC dc = GetDC(nullptr);
        ~ScreenDc() {
            if (dc) ReleaseDC(nullptr, dc);
        }
    } screen;
    // No handle or no memory to look with: the screen cannot be read now. That is not "nothing to
    // compare" - it is what happens when Windows is short of them, which is when programs hang.
    if (!screen.dc) return OnScreen::Unreadable;
    const Owned<HDC, DeleteDC> memory(CreateCompatibleDC(screen.dc));
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -(kStrips * kStripHeight);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const Owned<HBITMAP, DeleteObject> strips(
        memory ? CreateDIBSection(memory.get(), &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr);
    if (!strips || !bits) return OnScreen::Unreadable;
    int top[kStrips];
    const HGDIOBJ before = SelectObject(memory.get(), strips.get());
    bool read = before != nullptr;
    for (int s = 0; s < kStrips; ++s) {
        top[s] = kEdge + (h - 2 * kEdge - kStripHeight) * (s + 1) / (kStrips + 1);
        read = read && BitBlt(memory.get(), 0, s * kStripHeight, w, kStripHeight, screen.dc, origin.x,
                              origin.y + top[s], SRCCOPY);
    }
    GdiFlush();
    if (before) SelectObject(memory.get(), before);
    if (!read) return OnScreen::Unreadable;

    const u32* seen = static_cast<const u32*>(bits);
    int same = 0, total = 0;
    double sumA = 0, sumB = 0, sumAA = 0, sumBB = 0, sumAB = 0;
    for (int s = 0; s < kStrips; ++s) {
        for (int column = 0; column < kColumns; ++column) {
            const int x = kEdge + (w - 2 * kEdge) * column / (kColumns - 1);
            // Only what is on a monitor at all (a window can hang over the edge).
            if (!MonitorFromPoint(POINT{origin.x + x, origin.y + top[s]}, MONITOR_DEFAULTTONULL)) continue;
            for (int row = 0; row < kStripHeight; row += kRowStep) {
                const u32 a = ours[(size_t)(top[s] + row) * (size_t)w + (size_t)x],
                          b = seen[(size_t)(s * kStripHeight + row) * (size_t)w + (size_t)x];
                int brightA = 0, brightB = 0;
                bool close = true;
                for (int shift = 0; shift < 24; shift += 8) {
                    const int p = (int)((a >> shift) & 255), q = (int)((b >> shift) & 255);
                    close = close && std::abs(p - q) <= kTolerance;
                    brightA += p;
                    brightB += q;
                }
                ++total;
                if (close) ++same;
                sumA += brightA;
                sumB += brightB;
                sumAA += (double)brightA * brightA;
                sumBB += (double)brightB * brightB;
                sumAB += (double)brightA * brightB;
            }
        }
    }
    if (total < kEnoughPoints) return OnScreen::Unknown;
    if (same * 100 >= total * kSamePercent) return OnScreen::Yes;
    // Other colours, but the same picture? A display in HDR, or with a colour profile, gives back
    // other values than were drawn; light and dark are still in the same places.
    const double n = total, spreadA = n * sumAA - sumA * sumA, spreadB = n * sumBB - sumB * sumB;
    if (spreadA > 0 && spreadB > 0 && (n * sumAB - sumA * sumB) / std::sqrt(spreadA * spreadB) >= kSamePattern)
        return OnScreen::Yes;
    return OnScreen::No;
}

}   // namespace app
