#include "ui/widget_theme.h"

#include "core/common.h"
#include "core/nt_version.h"

namespace ui {

bool systemUsesDarkTheme() {
    DWORD light = 1;
    tw::regReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", light);
    return light == 0;
}

bool systemUsesHighContrast() {
    HIGHCONTRASTW hc{sizeof(hc)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

float systemTextScale() {
    constexpr DWORD kNormal = 100, kLargest = 225;   // percent; what the slider in Windows goes from and to
    DWORD percent = kNormal;
    tw::regReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", percent);
    if (percent < kNormal || percent > kLargest) percent = kNormal;   // (no such size can be chosen there)
    return (float)percent / (float)kNormal;
}

Theme highContrastTheme() {
    auto sys = [](int index) {
        const COLORREF c = GetSysColor(index);
        return Color{GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, 1.f};
    };
    const Color back = sys(COLOR_WINDOW), ink = sys(COLOR_WINDOWTEXT), high = sys(COLOR_HIGHLIGHT);
    const bool dark = back.r * 0.299f + back.g * 0.587f + back.b * 0.114f < 0.5f;
    // the status and series colours are made for a background of this kind
    Theme t = dark ? Theme::darkTheme() : Theme::lightTheme();
    t.dark = dark;
    t.plane = t.surface = t.raised = back;
    t.text = t.text2 = ink;
    t.text3 = sys(COLOR_GRAYTEXT);
    // Rows are drawn in the ordinary text colour, selected or not: a mixture keeps the text on them
    // readable and still sets them apart.
    t.selection = Color::mix(back, high, 0.40f);
    t.selectionDim = Color::mix(back, high, 0.25f);
    t.hover = Color::mix(back, high, 0.15f);
    t.pressed = Color::mix(back, high, 0.30f);
    t.hairline = Color::mix(back, ink, 0.60f);
    t.border = t.axis = ink;
    t.accent = t.accentHover = high;
    t.onAccent = sys(COLOR_HIGHLIGHTTEXT);
    t.tooltipBg = back;
    t.tooltipBorder = ink;
    return t;
}

namespace {
constexpr WORD kControlsManifest = 2;   // in the program's resources: res/controls.manifest

// Made once, and kept until the process ends. INVALID_HANDLE_VALUE: Windows cannot provide them (or
// this is a program without that resource, as the tests are).
HANDLE controlsContext() {
    static const HANDLE context = [] {
        ACTCTXW wanted{};
        wanted.cbSize = sizeof(wanted);
        wanted.dwFlags = ACTCTX_FLAG_HMODULE_VALID | ACTCTX_FLAG_RESOURCE_NAME_VALID;
        wanted.hModule = GetModuleHandleW(nullptr);
        wanted.lpResourceName = MAKEINTRESOURCEW(kControlsManifest);
        return CreateActCtxW(&wanted);
    }();
    return context;
}
}   // namespace

ModernControls::ModernControls() {
    const HANDLE context = controlsContext();
    active_ = context != INVALID_HANDLE_VALUE && ActivateActCtx(context, &cookie_);
}
ModernControls::~ModernControls() {
    if (active_) DeactivateActCtx(0, cookie_);
}

namespace {
// How native menus are told to be dark: two functions of uxtheme.dll without names or
// documentation, the ones Explorer itself uses. What their numbers stand for has changed before, so
// they are called only on the versions of Windows it is known for. Everywhere else menus keep the
// colours Windows gives them, which costs nothing but looks.
constexpr u32 kBuildAppMode = 18362;     // Windows 10 1903: 135 is SetPreferredAppMode
constexpr u32 kBuildAllowDark = 17763;   // Windows 10 1809: 135 is AllowDarkModeForApp(bool)
constexpr u32 kBuildUnknown = 30000;     // later than any version this was looked at with
constexpr WORD kOrdinalMode = 135, kOrdinalFlush = 136;
enum AppMode : int { kDefault = 0, kForceDark = 2, kForceLight = 3 };
}   // namespace

void setNativeMenuTheme(bool dark, bool followSystem) {
    const u32 build = tw::osBuildNumber();   // (0, when it cannot be told, is below them all)
    if (build < kBuildAllowDark || build >= kBuildUnknown || !tw::haveDll(L"uxtheme.dll")) return;
    const HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    const FARPROC mode = GetProcAddress(ux, MAKEINTRESOURCEA(kOrdinalMode)),
                  flush = GetProcAddress(ux, MAKEINTRESOURCEA(kOrdinalFlush));
    if (!mode || !flush) return;
    if (build >= kBuildAppMode) {
        using SetPreferredAppMode = int(WINAPI*)(int);
        reinterpret_cast<SetPreferredAppMode>(mode)(followSystem ? kDefault : dark ? kForceDark : kForceLight);
    } else {
        // This version can only be allowed to use dark menus: it does so when Windows itself is dark.
        using AllowDarkModeForApp = bool(WINAPI*)(bool);
        reinterpret_cast<AllowDarkModeForApp>(mode)(dark && !followSystem);
    }
    using FlushMenuThemes = void(WINAPI*)();
    reinterpret_cast<FlushMenuThemes>(flush)();
}

}   // namespace ui
