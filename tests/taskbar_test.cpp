// Tests for core/taskbar: where the taskbar of Windows is, and that nothing else is taken for it. Any
// program can make a window with the taskbar's name; one that does would otherwise decide where Task
// Warden puts its readout, and be asked questions.
//
// The impostor stands on a desktop of the test's own, which nobody sees and no other program looks at:
// on the real one, programs that look for the taskbar meanwhile would find it.
#include "harness.h"

#include "core/hardening.h"
#include "core/taskbar.h"

using namespace tests;

namespace {

void testImpostor() {
    const std::wstring name = kPrefix + randomName();
    const HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop)
        return skip(L"a window that is named like the taskbar",
                    L"no desktop can be made for it here: " + errorMessage(GetLastError()));
    const ScopeExit close{[&] {
        CloseDesktop(desktop);
    }};
    bool there = false, made = false, found = true, asked = true, covered = true;
    std::thread([&] {
        there = SetThreadDesktop(desktop) != 0;
        if (!there) return;
        WNDCLASSW bar{}, tray{};
        bar.lpfnWndProc = tray.lpfnWndProc = DefWindowProcW;
        bar.hInstance = tray.hInstance = GetModuleHandleW(nullptr);
        bar.lpszClassName = L"Shell_TrayWnd";
        tray.lpszClassName = L"TrayNotifyWnd";
        RegisterClassW(&bar);
        RegisterClassW(&tray);
        const HWND window = CreateWindowExW(0, bar.lpszClassName, L"", WS_POPUP | WS_VISIBLE, 0, 1000, 1920, 48,
                                            nullptr, nullptr, bar.hInstance, nullptr);
        const HWND area = window ? CreateWindowExW(0, tray.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 1700, 0, 220, 48,
                                                   window, nullptr, bar.hInstance, nullptr)
                                 : nullptr;
        made = window && area && FindWindowW(L"Shell_TrayWnd", nullptr) == window;
        found = locateTaskbar().found;
        LONG end = 0;
        asked = taskbarButtonsEnd(window, 1700, end);
        const RECT over{100, 1000, 200, 1048};
        covered = taskbarCoveredAt(nullptr, over, nullptr);
        if (window) DestroyWindow(window);
        UnregisterClassW(bar.lpszClassName, bar.hInstance);
        UnregisterClassW(tray.lpszClassName, tray.hInstance);
    }).join();
    if (!there || !made) return skip(L"a window that is named like the taskbar", L"it cannot be made here");
    expect(!found, L"a window that is only named like the taskbar is not taken for it");
    expect(!asked, L"nor asked for its buttons");
    CHECK(!covered);   // of no taskbar at all nothing is said
}

void testRealOne() {
    const TaskbarPlace p = locateTaskbar();
    if (!p.found) return skip(L"the taskbar of Windows", L"there is none on this desktop");
    note(L"(%ld,%ld)-(%ld,%ld) at %u dpi", p.barRect.left, p.barRect.top, p.barRect.right, p.barRect.bottom, p.dpi);
    DWORD shell = 0, owner = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shell);
    GetWindowThreadProcessId(p.bar, &owner);
    CHECK(shell && owner == shell);
    CHECK(!IsRectEmpty(&p.barRect) && !IsRectEmpty(&p.trayRect) && p.dpi >= 96 && p.dpi <= 960);
    RECT both{};
    // the notification area lies on it
    CHECK(IntersectRect(&both, &p.barRect, &p.trayRect) && EqualRect(&both, &p.trayRect));
    CHECK(p.horizontal == (p.barRect.right - p.barRect.left > p.barRect.bottom - p.barRect.top));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"taskbar_test",
                    {{L"impostor", L"a window that is only named like the taskbar", testImpostor},
                     {L"real", L"the taskbar of this desktop", testRealOne}});
}
