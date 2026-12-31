#include "app/tray_icon.h"

#include <windowsx.h>

#include "core/owned.h"
#include "views/severity.h"

namespace app {

using namespace tw;
using ui::Color;
using ui::Theme;

namespace {

constexpr UINT kIconId = 1;
// everything goes into one slot: only the latest state of the icon is of interest
constexpr int kLaneSlot = 1;
constexpr float kLevelPct = 4.f;   // the meter moves in steps of this much CPU load
// The tooltip changes with nearly every sample and is seen only under the pointer: it is passed on
// this often (seconds), and at once while the pointer is on the icon.
constexpr double kTipEvery = 10.0, kHoverLasts = 2.0;

u32 argb(Color c) {
    const auto part = [](float v) {
        return (u32)(std::clamp(v, 0.f, 1.f) * 255.f + 0.5f);
    };
    return part(c.a) << 24 | part(c.r) << 16 | part(c.g) << 8 | part(c.b);
}

// The meter: a framed bar whose fill height is the CPU load. Drawn in the colours of the dark theme
// on a dark ground of its own, which reads on a light and on a dark taskbar.
HICON makePicture(int size, float pct, bool paused) {
    if (size <= 0) return nullptr;
    const Theme theme = Theme::darkTheme();
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    u32* bits = nullptr;
    const Owned<HBITMAP, DeleteObject> color(CreateDIBSection(
        nullptr, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0));
    if (!color || !bits) return nullptr;
    std::fill_n(bits, (size_t)size * (size_t)size, 0u);
    const u32 border = argb(theme.text2), back = argb(theme.plane.alpha(0.69f));
    const u32 fill = argb(paused ? theme.text3 : severityColor(theme, severityOf(pct, limits::kCpuPct), theme.accent));
    // frame as wide as the margin; the bar is [first, last)
    const int margin = std::max(1, size / 16), first = 2 * margin, last = size - 2 * margin;
    int filled = (int)std::lround((float)(last - first) * std::clamp(pct, 0.f, 100.f) / 100.f);
    if (pct > 0.5f) filled = std::max(filled, 1);
    for (int y = margin; y < size - margin; ++y) {
        for (int x = margin; x < size - margin; ++x) {
            const bool edge = x < first || x >= last || y < first || y >= last;
            bits[y * size + x] = edge ? border : last - y <= filled ? fill : back;
        }
    }
    // The mask says nothing (all zero): how opaque each pixel is stands in the picture itself.
    const std::vector<u8> zeros((size_t)((size + 15) / 16 * 2) * (size_t)size);
    const Owned<HBITMAP, DeleteObject> mask(CreateBitmap(size, size, 1, 1, zeros.data()));
    if (!mask) return nullptr;
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color.get();
    ii.hbmMask = mask.get();
    return CreateIconIndirect(&ii);
}

HWND taskbar() {
    return FindWindowW(L"Shell_TrayWnd", nullptr);
}

// Small icons at the scale of the screen the taskbar is on, which need not be that of our window.
int smallIconSize() {
    const HWND bar = taskbar();
    const UINT dpi = bar ? GetDpiForWindow(bar) : 0;
    const int size = dpi ? GetSystemMetricsForDpi(SM_CXSMICON, dpi) : 0;
    return size > 0 ? size : GetSystemMetrics(SM_CXSMICON);
}

}   // namespace

NOTIFYICONDATAW TrayIcon::describe() const {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = window_;
    nid.uID = kIconId;
    return nid;
}

void TrayIcon::show(const Reading& r) {
    if (!window_) return;
    last_ = r;
    const Look look{(int)std::lround(r.cpuPct / kLevelPct), r.paused, smallIconSize()};
    std::wstring tip =
        r.known ? format(L"Task Warden\nCPU %.0f%%   Memory %.0f%%", r.cpuPct, r.memPct) : std::wstring(L"Task Warden");
    const double now = monotonicSeconds();
    const bool samePicture = look == look_ && picture_;
    if (added() && samePicture && (tip == tip_ || (now - sentAt_ < kTipEvery && now - hoveredAt_ > kHoverLasts)))
        return;
    if (!samePicture) {
        if (const HICON made = makePicture(look.size, r.cpuPct, r.paused)) {
            picture_ = std::shared_ptr<HICON__>(made, [](HICON h) { DestroyIcon(h); });
            look_ = look;
        }
    }
    NOTIFYICONDATAW nid = describe();
    nid.uFlags = NIF_TIP | NIF_SHOWTIP | NIF_MESSAGE;
    nid.uCallbackMessage = kCallbackMessage;
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    tip_ = std::move(tip);
    sentAt_ = now;
    // Every queued job shares ownership of the picture it shows, so one that is superseded before
    // it runs loses nothing.
    lane_.postLatest(kLaneSlot, [shared = shared_, nid, picture = picture_]() mutable {
        if (!haveDll(L"shell32.dll")) return;
        if (picture) {
            nid.uFlags |= NIF_ICON;
            nid.hIcon = picture.get();
        }
        // Explorer refuses a change to an icon it does not have. It may have restarted without this
        // program hearing of it, so a refusal means: show it anew. Refused as well, the icon may be
        // there after all (Explorer took too long to answer last time): then it takes the change.
        bool there = shared->added.load() && Shell_NotifyIconW(NIM_MODIFY, &nid);
        if (!there && Shell_NotifyIconW(NIM_ADD, &nid)) {
            there = true;
            nid.uVersion = NOTIFYICON_VERSION_4;
            shared->anchored = Shell_NotifyIconW(NIM_SETVERSION, &nid) != 0;   // (without it: see interpret)
        }
        if (!there) there = Shell_NotifyIconW(NIM_MODIFY, &nid) != 0;
        shared->added = there;
        if (there) shared->shown = std::move(picture);
    });
}

void TrayIcon::remove() {
    look_ = {};
    picture_.reset();
    tip_.clear();
    if (!window_) return;
    // Posted whether or not the icon is there yet: it takes the place of a job that would show it
    // and has not run, and it looks for itself when its turn comes.
    lane_.postLatest(kLaneSlot, [shared = shared_, nid = describe()]() mutable {
        if (shared->added.exchange(false)) Shell_NotifyIconW(NIM_DELETE, &nid);
        shared->shown.reset();
    });
}

void TrayIcon::removeForGood(u32 waitMs) {
    remove();
    lane_.shutdown(waitMs);
}

void TrayIcon::explorerRestarted() {
    shared_->added = false;
    show(last_);
}

bool TrayIcon::canBringBack() const {
    return added() && taskbar() != nullptr;
}

TrayIcon::Event TrayIcon::interpret(WPARAM wp, LPARAM lp, POINT& at) {
    const double now = monotonicSeconds();
    const bool anchored = shared_->anchored.load();
    if (anchored)
        at = POINT{GET_X_LPARAM(wp), GET_Y_LPARAM(wp)};
    else if (!GetCursorPos(&at))
        at = POINT{};
    // In the older form (Explorer did not accept the newer one) the plain mouse messages arrive.
    const UINT what = anchored ? LOWORD(lp) : (UINT)lp;
    if (what == WM_MOUSEMOVE) {
        hoveredAt_ = now;
        if (added()) show(last_);   // the tooltip is about to be read
        return Event::None;
    }
    if (what == (anchored ? (UINT)WM_CONTEXTMENU : (UINT)WM_RBUTTONUP)) return Event::Menu;
    const bool select = anchored ? what == NIN_SELECT || what == NIN_KEYSELECT : what == WM_LBUTTONUP;
    if (!select) return Event::None;
    // The second click of a double click is not a second wish: it would undo the first.
    const bool second = now - selectedAt_ < GetDoubleClickTime() / 1000.0;
    selectedAt_ = now;
    return second ? Event::None : Event::Select;
}

}   // namespace app
