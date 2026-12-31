#include "core/taskbar.h"

#include <dwmapi.h>
#include <objbase.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include "core/machine_com.h"
#include "core/process_token.h"
#include "core/process_windows.h"

using Microsoft::WRL::ComPtr;

namespace tw {

namespace {

constexpr int kMaxLookalikes = 16;   // windows named like the taskbar that are looked at
constexpr int kMaxButtons = 4096;    // on one taskbar; far more than fit
constexpr int kOverhang = 4;         // a button may stick out of the taskbar by this much (at 96 dpi)
constexpr DWORD kConnectMs = 1000;   // how long UI Automation waits for Explorer to take the question,
constexpr DWORD kAnswerMs = 2000;    // and how long for the answer

DWORD processOf(HWND w) {
    DWORD pid = 0;
    return w && GetWindowThreadProcessId(w, &pid) ? pid : 0;
}

// The process that draws the desktop. Only one can have registered itself as that.
DWORD shellProcess() {
    return processOf(GetShellWindow());
}

HWND shellTaskbar() {
    const DWORD shell = shellProcess();
    if (!shell) return nullptr;
    HWND bar = nullptr;
    for (int looked = 0; looked < kMaxLookalikes; ++looked) {
        bar = FindWindowExW(nullptr, bar, L"Shell_TrayWnd", nullptr);
        if (!bar || processOf(bar) == shell) return bar;
    }
    return nullptr;
}

// The registry key of the user a window's process runs as, under HKEY_USERS. Empty when it cannot be told.
std::wstring userKeyOf(HWND w) {
    if (!haveDll(L"advapi32.dll")) return {};
    return userSidOf(Handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processOf(w))).get());
}

// ---------------------------------------------------------------- windows in front of the taskbar
// Whether a window can hide what is behind it, judged by its style.
bool canCover(HWND w) {
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (style & WS_EX_TRANSPARENT) return false;   // clicks go through it: an overlay, not a program's window
    // the same: a dimmer, a recorder's frame, a volume display
    if ((style & WS_EX_NOACTIVATE) && (style & WS_EX_TOOLWINDOW)) return false;
    BYTE alpha = 255;
    DWORD flags = 0;
    if ((style & WS_EX_LAYERED) && GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) &&
        alpha == 0)
        return false;
    return true;
}

// A window that hides all of `area`. `askCloak`: Windows can be asked whether it is really on screen.
bool covers(HWND w, const RECT& area, bool askCloak) {
    if (!IsWindowVisible(w) || IsIconic(w) || !canCover(w)) return false;
    RECT r{};
    if (!GetWindowRect(w, &r)) return false;
    if (r.left > area.left || r.top > area.top || r.right < area.right || r.bottom < area.bottom) return false;
    DWORD cloaked = 0;   // (on another virtual desktop, or a suspended app: not on screen)
    return !askCloak || FAILED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

// ---------------------------------------------------------------- the taskbar's buttons
// What a question to UI Automation takes besides the question: the client (with its time limits),
// the condition "something one can press", and what to fetch along with each element found.
struct Automation {
    ComPtr<IUIAutomation> client;
    ComPtr<IUIAutomationCondition> pressable;
    ComPtr<IUIAutomationCacheRequest> fetch;
};

bool makeAutomation(Automation& a) {
    ComPtr<IUIAutomation2> client;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&client))) ||
        !client)
        return false;
    // Without these an Explorer that hangs would keep the calling thread for many times as long.
    if (FAILED(client->put_ConnectionTimeout(kConnectMs)) || FAILED(client->put_TransactionTimeout(kAnswerMs)))
        return false;
    if (FAILED(client.As(&a.client))) return false;

    constexpr CONTROLTYPEID kPressable[] = {UIA_ButtonControlTypeId, UIA_MenuItemControlTypeId,
                                            UIA_ListItemControlTypeId, UIA_SplitButtonControlTypeId};
    ComPtr<IUIAutomationCondition> each[_countof(kPressable)];
    IUIAutomationCondition* any[_countof(kPressable)] = {};
    for (size_t i = 0; i < _countof(kPressable); ++i) {
        VARIANT type{};
        type.vt = VT_I4;
        type.lVal = kPressable[i];
        if (FAILED(client->CreatePropertyCondition(UIA_ControlTypePropertyId, type, &each[i])) || !each[i])
            return false;
        any[i] = each[i].Get();
    }
    if (FAILED(client->CreateOrConditionFromNativeArray(any, _countof(any), &a.pressable)) || !a.pressable)
        return false;
    if (FAILED(client->CreateCacheRequest(&a.fetch)) || !a.fetch) return false;
    return SUCCEEDED(a.fetch->AddProperty(UIA_BoundingRectanglePropertyId));
}

// Made for the first question and kept until the program ends: setting it up costs more than asking.
// It lives in COM's multithreaded apartment, which is kept alive for it. Null when it cannot be made.
const Automation* sharedAutomation() {
    static std::mutex mu;
    static const Automation* kept = nullptr;
    std::lock_guard lk(mu);
    if (kept) return kept;
    CO_MTA_USAGE_COOKIE apartment{};
    if (FAILED(CoIncrementMTAUsage(&apartment))) return nullptr;
    auto made = std::make_unique<Automation>();
    if (makeAutomation(*made)) {
        kept = made.release();
        return kept;
    }
    made.reset();
    CoDecrementMTAUsage(apartment);
    return nullptr;
}

// Everything on the taskbar that can be pressed, each with its rectangle: one round trip into
// Explorer instead of one for each element. Null when Explorer does not say.
ComPtr<IUIAutomationElementArray> taskbarButtons(HWND bar) {
    const Automation* a = sharedAutomation();
    if (!a) return nullptr;
    ComPtr<IUIAutomationElement> root;
    if (FAILED(a->client->ElementFromHandle(bar, &root)) || !root) return nullptr;
    ComPtr<IUIAutomationElementArray> found;
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, a->pressable.Get(), a->fetch.Get(), &found)))
        return nullptr;
    return found;
}

// The right-hand edge of the last button that lies on the taskbar and wholly left of the
// notification area.
bool lastButtonEdge(IUIAutomationElementArray& buttons, const RECT& barRect, LONG trayLeft, LONG overhang, LONG& edge) {
    int count = 0;
    if (FAILED(buttons.get_Length(&count))) return false;
    bool any = false;
    edge = barRect.left;
    for (int i = 0; i < std::min(count, kMaxButtons); ++i) {
        ComPtr<IUIAutomationElement> button;
        RECT r{};
        if (FAILED(buttons.GetElement(i, &button)) || !button || FAILED(button->get_CachedBoundingRectangle(&r)) ||
            IsRectEmpty(&r))
            continue;
        if (r.left < barRect.left || r.right > trayLeft || r.top < barRect.top - overhang ||
            r.bottom > barRect.bottom + overhang)
            continue;
        any = true;
        edge = std::max(edge, r.right);
    }
    // No button at all means the taskbar's content could not be read (not: it is empty - the Start
    // button is always there).
    return any;
}

}   // namespace

TaskbarPlace locateTaskbar() {
    TaskbarPlace p;
    if (!haveDll(L"user32.dll")) return p;
    p.bar = shellTaskbar();
    if (!p.bar || !GetWindowRect(p.bar, &p.barRect)) return p;
    const HWND tray = FindWindowExW(p.bar, nullptr, L"TrayNotifyWnd", nullptr);
    if (!tray || !GetWindowRect(tray, &p.trayRect)) return p;
    p.found = true;
    p.horizontal = p.barRect.right - p.barRect.left > p.barRect.bottom - p.barRect.top;
    p.dpi = GetDpiForWindow(p.bar);
    if (!p.dpi) p.dpi = USER_DEFAULT_SCREEN_DPI;
    // Auto-hide slides the taskbar off its screen, leaving a sliver: "on screen" means that at least
    // three quarters of it are.
    MONITORINFO mi{sizeof(mi)};
    if (GetMonitorInfoW(MonitorFromWindow(p.bar, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        RECT visible{};
        const bool any = IntersectRect(&visible, &p.barRect, &mi.rcMonitor) != 0;
        const LONG thickness = p.horizontal ? p.barRect.bottom - p.barRect.top : p.barRect.right - p.barRect.left;
        const LONG shown = p.horizontal ? visible.bottom - visible.top : visible.right - visible.left;
        p.onScreen = any && IsWindowVisible(p.bar) && shown * 4 >= thickness * 3;
    }
    return p;
}

bool taskbarIsLight(HWND bar) {
    constexpr wchar_t kPersonalize[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    constexpr wchar_t kSetting[] = L"SystemUsesLightTheme";
    if (!haveDll(L"advapi32.dll")) return false;
    DWORD light = 0;
    const std::wstring user = userKeyOf(bar);
    if (user.empty() || !regReadDword(HKEY_USERS, (user + L"\\" + kPersonalize).c_str(), kSetting, light))
        regReadDword(HKEY_CURRENT_USER, kPersonalize, kSetting, light);
    return light != 0;
}

bool taskbarCoveredAt(HWND bar, const RECT& area, HWND except) {
    if (!bar) return false;
    const bool askCloak = haveDll(L"dwmapi.dll");
    bool covered = false, reachedBar = false;
    forEachTopWindow([&](HWND w) {   // (a snapshot of all windows, front to back: down to the taskbar)
        reachedBar = w == bar;
        if (!reachedBar && !covered && w != except) covered = covers(w, area, askCloak);
        return !reachedBar;
    });
    // A taskbar that did not turn up has gone since it was located: nothing can be said about what
    // was in front of it.
    return covered && reachedBar;
}

bool taskbarButtonsEnd(HWND bar, LONG trayLeft, LONG& buttonsEnd) {
    if (!haveDll(L"user32.dll") || !haveDll(L"ole32.dll") || !haveDll(L"oleaut32.dll")) return false;
    // Only ever a question to the shell itself, and only while it can answer.
    const DWORD shell = shellProcess();
    if (!shell || processOf(bar) != shell || IsHungAppWindow(bar)) return false;
    RECT barRect{};
    if (!GetWindowRect(bar, &barRect)) return false;

    const ComApartment com(COINIT_MULTITHREADED);
    if (!com.entered()) return false;
    const ComPtr<IUIAutomationElementArray> buttons = taskbarButtons(bar);
    const LONG overhang = MulDiv(kOverhang, int(GetDpiForWindow(bar)), USER_DEFAULT_SCREEN_DPI);
    LONG edge = 0;
    if (!buttons || !lastButtonEdge(*buttons.Get(), barRect, trayLeft, overhang, edge)) return false;
    buttonsEnd = edge;
    return true;
}

}   // namespace tw
