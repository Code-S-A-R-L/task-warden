#include "ui/strip.h"

#include "core/product_names.h"
#include "ui/canvas_context.h"
#include "ui/strip_native_window.h"

namespace ui {

namespace {
constexpr wchar_t kClassName[] = L"" TW_PRODUCT_ID L"Strip";
constexpr int kMaxWidth = 8192, kMaxHeight = 2048;   // pixels: more than any strip across any screen
}   // namespace

Theme StripWindow::inkTheme() {
    Theme t = Theme::darkTheme();
    t.plane = Color{0, 0, 0, 1};
    t.surface = t.plane;
    t.text = Color{1, 1, 1, 1};
    t.text2 = Color{0.72f, 0.72f, 0.72f, 1};
    t.text3 = Color{0.55f, 0.55f, 0.55f, 1};
    return t;
}

StripWindow::~StripWindow() {
    destroy();
}

bool StripWindow::create(const Params& p) {
    if (hwnd_) return true;
    static bool registered = false;
    if (!graphics_.seam().provides(Facility::Window) ||
        !registerOwnedWindow(kClassName, ownedWindowProc<StripWindow>, registered))
        return false;
    look_ = p.look;
    clickThrough_ = p.clickThrough;
    opacity_ = p.look == Look::Panel ? p.opacity : 255;
    theme_ = p.look == Look::Ink ? inkTheme() : p.panelTheme;
    canvas_.setGreyscaleText(p.look == Look::Ink);
    DWORD ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    if (p.clickThrough) ex |= WS_EX_TRANSPARENT;
    hwnd_ = CreateWindowExW(ex, kClassName, p.title.c_str(), WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                            GetModuleHandleW(nullptr), this);
    return hwnd_ != nullptr;
}

void StripWindow::destroy() {
    layer_.reset();
    canvas_.discard();
    if (hwnd_) {
        releaseOwnedWindow(hwnd_);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    shown_ = false;
    pressed_ = 0;
}

// From the canvas to pixels with an opacity each, already multiplied by it, as Windows wants them.
void StripWindow::compose(const u32* frame, size_t count, bool darkInk) {
    u32* out = layer_.pixels();
    if (look_ == Look::Panel) {
        for (size_t i = 0; i < count; ++i)
            out[i] = 0xFF000000u | (frame[i] & 0x00FFFFFFu);
        return;
    }
    // Drawn light on black: a pixel's brightest channel is how much of it is ink. That is its
    // opacity, and - the ink being at full brightness - its colour is already multiplied by it. A
    // window that takes clicks keeps a trace of opacity everywhere, or the mouse would fall through
    // between the letters.
    const u32 trace = clickThrough_ ? 0u : 1u;
    for (size_t i = 0; i < count; ++i)
        out[i] = inkPixel(frame[i], darkInk, trace);
}

u32 StripWindow::inkPixel(u32 drawn, bool darkInk, u32 least) {
    const u32 r = (drawn >> 16) & 0xFF, g = (drawn >> 8) & 0xFF, b = drawn & 0xFF;
    const u32 a = std::max({r, g, b, least});
    if (!darkInk) return (a << 24) | (drawn & 0x00FFFFFFu);
    // For a light background the white is taken out of the ink: white ink turns black, and a coloured one
    // the dark shade of its own colour, so that a warning stays one.
    const u32 white = std::min({r, g, b});
    return (a << 24) | ((r - white) << 16) | ((g - white) << 8) | (b - white);
}

bool StripWindow::draw(int x, int y, int w, int h, float scale, bool darkInk,
                       const std::function<void(Canvas&)>& paint) {
    if (w <= 0 || h <= 0 || w > kMaxWidth || h > kMaxHeight) return false;
    if (!canvas_.attachBitmap(w, h, scale)) return false;
    if (!layer_ || w != layerW_ || h != layerH_) {
        if (!layer_.create(w, h)) return false;
        layerW_ = w;
        layerH_ = h;
    }
    canvas_.begin(theme_);
    paint(canvas_);
    if (!canvas_.end()) return false;
    compose(canvas_.frame(), (size_t)w * (size_t)h, darkInk);
    POINT at{x, y}, zero{0, 0};
    SIZE size{w, h};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity_, AC_SRC_ALPHA};
    return UpdateLayeredWindow(hwnd_, nullptr, &at, &size, layer_.dc(), &zero, 0, &blend, ULW_ALPHA) != FALSE;
}

bool StripWindow::show(int x, int y, int w, int h, float scale, bool darkInk,
                       const std::function<void(Canvas&)>& paint) {
    if (!hwnd_) return false;
    bool drawn = false;
    const tw::ScopeExit hideUnlessDrawn{[&] {   // (drawing can also end in an exception, for want of memory)
        if (!drawn) hide();
    }};
    drawn = draw(x, y, w, h, scale, darkInk, paint);
    if (!drawn) return false;
    rect_ = RECT{x, y, x + w, y + h};
    if (!shown_) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        shown_ = true;
    }
    return true;
}

Canvas& StripWindow::measure(float scale) {
    canvas_.setScale(scale);
    canvas_.settle();   // what is measured now is drawn the same way in a moment
    return canvas_;
}

void StripWindow::hide() {
    if (pressed_) ReleaseCapture();   // (the button will come up over some other window)
    pressed_ = 0;
    if (hwnd_ && shown_) ShowWindow(hwnd_, SW_HIDE);
    shown_ = false;
}

void StripWindow::keepInFrontOf(HWND other) {
    if (!hwnd_ || !shown_ || !other) return;
    // The windows front to back, as they were at one moment: other programs rearrange theirs while
    // we look, and walking from window to window could lose the way.
    struct FrontToBack {
        HWND ours, other;
        HWND before = nullptr;    // the window met last
        HWND inFront = nullptr;   // the one just in front of `other`
        bool behind = false;      // `other` was met before our own
    } order{hwnd_, other};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            FrontToBack& o = *reinterpret_cast<FrontToBack*>(lp);
            if (hwnd == o.ours) return FALSE;
            if (hwnd == o.other) {
                o.behind = true;
                o.inFront = o.before;
                return FALSE;
            }
            o.before = hwnd;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&order));
    if (!order.behind) return;
    // Whatever lies just in front of it stays in front of us too.
    SetWindowPos(hwnd_, order.inFront ? order.inFront : HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
}

// A button came up here (`button`: the message with which it went down).
void StripWindow::released(UINT button, POINT at) {
    if (pressed_ != button) return;   // pressed somewhere else: the end of somebody's drag, not a click
    pressed_ = 0;
    ReleaseCapture();
    RECT client{};
    // let go beside the window: changed their mind
    if (!onClick || !GetClientRect(hwnd_, &client) || !PtInRect(&client, at)) return;
    ClientToScreen(hwnd_, &at);
    const auto handler = onClick;   // a copy: the handler may destroy this window
    handler(button == WM_RBUTTONDOWN, at);
}

LRESULT StripWindow::windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const POINT at{(short)LOWORD(lp), (short)HIWORD(lp)};   // of the mouse messages
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;   // a click never makes this the active window
        case WM_NCHITTEST: return clickThrough_ ? HTTRANSPARENT : HTCLIENT;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            if (!pressed_) {
                pressed_ = msg;
                SetCapture(hwnd);
            }
            return 0;
        case WM_LBUTTONUP: released(WM_LBUTTONDOWN, at); return 0;
        case WM_RBUTTONUP: released(WM_RBUTTONDOWN, at); return 0;
        case WM_CAPTURECHANGED: pressed_ = 0; return 0;
        case WM_CLOSE: return 0;   // (Alt+F4 or a tool closing windows: this one goes when its owner says so)
        case WM_NCDESTROY:         // (its thread or its desktop is going: Windows takes the window away)
            releaseOwnedWindow(hwnd);
            hwnd_ = nullptr;
            shown_ = false;
            break;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}   // namespace ui
