#include "ui/widget_window.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <cmath>

#include "core/product_names.h"
#include "ui/access.h"
#include "ui/canvas_context.h"
#include "ui/widget_queue.h"

namespace ui {

namespace {
constexpr wchar_t kClassName[] = L"" TW_PRODUCT_ID L"Window";
constexpr UINT kTipDelayMs = 480;   // the pointer rests this long before a tooltip comes up
constexpr UINT kToastCheckMs = 250;
constexpr float kMinScale = 0.5f, kMaxScale = 12.f;   // (Windows goes up to 500%, and its text size to 225% of that)
constexpr int kFirstW = 800, kFirstH = 600;           // the size a window is born with, before it is put in its place
constexpr float kMaxWheelLines = 100;

// The main window: the one that runs what postMain() is given. UI thread only.
Window* g_main = nullptr;

float dpiScale(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return dpi ? dpi / (float)USER_DEFAULT_SCREEN_DPI : 1.f;   // (0: Windows could not say)
}

// The icon of the program this toolkit is built into: the first one in its file, which is also the
// one Explorer shows for it.
HICON programIcon(HINSTANCE program, int size) {
    struct Wanted {
        int size;
        HICON icon = nullptr;
    } wanted{size};
    EnumResourceNamesW(
        program, RT_GROUP_ICON,
        [](HMODULE module, LPCWSTR, LPWSTR name, LONG_PTR to) -> BOOL {
            auto* w = reinterpret_cast<Wanted*>(to);
            w->icon = (HICON)LoadImageW(module, name, IMAGE_ICON, w->size, w->size, LR_DEFAULTCOLOR);
            return FALSE;   // the first is enough
        },
        reinterpret_cast<LONG_PTR>(&wanted));
    return wanted.icon;
}

// A window rectangle read from a file: finite, of a sensible size, no larger than the work area of
// the monitor it lies on (or nearest to), and with enough of its title bar on that monitor to take
// hold of. False: not a rectangle anything can be made of.
bool bringWithinReach(RECT& r, bool countsFromWorkArea) {
    constexpr LONG kFarthest = 1 << 20;   // pixels; no desktop is that large, and sums cannot overflow
    constexpr LONG kMinW = 200, kMinH = 150, kGrip = 120;
    for (const LONG v : {r.left, r.top, r.right, r.bottom})
        if (v < -kFarthest || v > kFarthest) return false;
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (w < kMinW || h < kMinH) return false;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    const RECT& work = mi.rcWork;
    const LONG dx = countsFromWorkArea ? work.left - mi.rcMonitor.left : 0,
               dy = countsFromWorkArea ? work.top - mi.rcMonitor.top : 0;
    w = std::min(w, work.right - work.left);
    h = std::min(h, work.bottom - work.top);
    const LONG grip = std::min(w, kGrip), title = GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYSIZEFRAME);
    const LONG x = std::clamp(r.left + dx, work.left - w + grip, work.right - grip) - dx;
    const LONG y = std::clamp(r.top + dy, work.top, std::max(work.top, work.bottom - title)) - dy;
    r = RECT{x, y, x + w, y + h};
    return true;
}

// Offers a key to a widget and then to everything it lies in.
bool offerKey(Widget* start, const KeyEvent& e) {
    for (Widget* w = start; w; w = w->parent()) {
        const Widget::Watch watch(w);
        if (w->enabled && w->onKey(e)) return true;
        if (watch.gone()) return true;   // it did something with the key, whatever it said
    }
    return false;
}

MouseButton::Id buttonOf(UINT msg) {
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP: return MouseButton::Left;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_RBUTTONUP: return MouseButton::Right;
        default: return MouseButton::Middle;
    }
}

Mods currentMods() {
    return Mods{GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_MENU) < 0};
}
}   // namespace

// ================================================================ life
Window::Window(RenderContext& graphics)
    : thread_(GetCurrentThreadId()), graphics_(graphics), canvas_(Canvas::Use::Window, graphics), edits_(graphics) {}

Window::~Window() {
    if (g_main == this) {
        g_main = nullptr;
        UiQueue::get().close();
    }
    access_.reset();   // first: from here on nobody is told of widgets that are being destroyed
    if (hwnd_) {
        // From here on nobody finds the handle here any more: the widgets still to be destroyed ask for it.
        const HWND gone = std::exchange(hwnd_, nullptr);
        SetWindowLongPtrW(gone, GWLP_USERDATA, 0);
        DestroyWindow(gone);
    }
    overlays_.clear();
    graveyard_.clear();
    root_.reset();
}

Window* Window::mainWindow() {
    return g_main;
}

bool Window::postMain(std::function<void()> fn) {
    return UiQueue::get().post(std::move(fn));
}

// Everything public that changes the window or its widgets is for the thread that made the window;
// other threads have postMain(). A build with debug checks says so on the spot.
void Window::checkThread() const {
#ifndef NDEBUG
    if (thread_ == GetCurrentThreadId()) return;
    OutputDebugStringW(L"A window was used from a thread that is not its own.\n");
    __debugbreak();
#endif
}

bool Window::create(const Params& p) {
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    static ATOM atom = 0;   // of the window class; registered once, for the life of the process
    if (!atom) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = staticProc;
        wc.hInstance = inst;
        // The first question of this kind makes Windows load its theming into the process, which asks the
        // theme service for its data: a wait for another program, and a long one when every processor is
        // taken by more urgent work. The stage has a name, so that a timeline tells that wait from the
        // program's own work.
        const int largeIcon = GetSystemMetrics(SM_CXICON), smallIcon = GetSystemMetrics(SM_CXSMICON);
        fire(p.onStage, L"theming reached");
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = programIcon(inst, largeIcon);
        wc.hIconSm = programIcon(inst, smallIcon);
        wc.lpszClassName = kClassName;
        atom = RegisterClassExW(&wc);
        if (!atom) return false;
    }
    fire(p.onStage, L"window class registered");
    minW_ = p.minWidth;
    minH_ = p.minHeight;
    if (graphics_.seam().provides(Facility::Window))
        hwnd_ = CreateWindowExW(0, kClassName, p.title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                                CW_USEDEFAULT, kFirstW, kFirstH, p.owner, nullptr, inst, this);
    if (!hwnd_) return false;
    fire(p.onStage, L"native window created");
    if (!g_main) {
        g_main = this;
        UiQueue::get().open(hwnd_);
    }
    textScale_ = systemTextScale();
    scale_ = scaleOn(dpiScale(hwnd_));
    placeFirst(p);
    scale_ = scaleOn(dpiScale(hwnd_));
    fire(p.onStage, L"window placed");
    readWheelSettings();
    applyTheme();
    fire(p.onStage, L"window themed");
    onCreated();
    relayout();
    if (p.show) ShowWindow(hwnd_, p.maximized ? SW_SHOWMAXIMIZED : (p.activate ? SW_SHOWNORMAL : SW_SHOWNOACTIVATE));
    return true;
}

// Where the window opens: the place it was given, or the middle of the monitor Windows chose.
void Window::placeFirst(const Params& p) {
    constexpr UINT kFlags = SWP_NOZORDER | SWP_NOACTIVATE;
    placing_ = true;
    const tw::ScopeExit placed{[this] {
        placing_ = false;
    }};
    if (p.placement) {
        RECT r = *p.placement;
        if (bringWithinReach(r, false)) {
            SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, kFlags);
            return;
        }
    }
    int w = (int)(p.width * scale_), h = (int)(p.height * scale_);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        SetWindowPos(hwnd_, nullptr, 0, 0, w, h, kFlags | SWP_NOMOVE);
        return;
    }
    const RECT& work = mi.rcWork;
    w = std::min<int>(w, work.right - work.left);
    h = std::min<int>(h, work.bottom - work.top);
    SetWindowPos(hwnd_, nullptr, work.left + (work.right - work.left - w) / 2,
                 work.top + (work.bottom - work.top - h) / 2, w, h, kFlags);
}

bool Window::restorePlacement(const RECT& normal, int showCmd) {
    if (!hwnd_) return false;
    WINDOWPLACEMENT wp{sizeof(wp)};
    wp.showCmd = (UINT)showCmd;
    wp.rcNormalPosition = normal;
    if (bringWithinReach(wp.rcNormalPosition, true)) {
        placing_ = true;
        const tw::ScopeExit placed{[this] {
            placing_ = false;
        }};
        if (SetWindowPlacement(hwnd_, &wp)) return true;
    }
    ShowWindow(hwnd_, showCmd);
    return false;
}

// ================================================================ theme and settings of Windows
void Window::setThemeMode(ThemeMode m) {
    themeMode_ = m;
    applyTheme();
}

void Window::applyTheme() {
    // A contrast theme goes before the program's own choice: whoever switches one on needs it.
    highContrast_ = systemUsesHighContrast();
    const bool dark = themeMode_ == ThemeMode::Dark || (themeMode_ == ThemeMode::System && systemUsesDarkTheme());
    theme_ = highContrast_ ? highContrastTheme() : dark ? Theme::darkTheme() : Theme::lightTheme();
    setNativeMenuTheme(theme_.dark, highContrast_);
    applyFrameColors();
    tellAppearanceChanged();
    onThemeChanged();
    invalidate();
}

void Window::tellAppearanceChanged() {
    if (root_) root_->broadcastAppearanceChanged();
    for (size_t i = 0; i < overlays_.size(); ++i)
        overlays_[i].widget->broadcastAppearanceChanged();
}

void Window::applyFrameColors() {
    if (!hwnd_ || !tw::haveDll(L"dwmapi.dll")) return;   // no compositor: the title bar keeps the system colours
    const BOOL dark = theme_.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    const COLORREF caption = highContrast_ ? DWMWA_COLOR_DEFAULT : theme_.plane.colorref();
    DwmSetWindowAttribute(hwnd_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    const COLORREF text = highContrast_ ? DWMWA_COLOR_DEFAULT : theme_.text.colorref();
    DwmSetWindowAttribute(hwnd_, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

void Window::readWheelSettings() {
    wheel_ = WheelSteps{};
    UINT n = 0;
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &n, 0)) {
        wheel_.byPage = n == WHEEL_PAGESCROLL;
        if (!wheel_.byPage) wheel_.lines = std::min((float)n, kMaxWheelLines);
    }
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLCHARS, 0, &n, 0)) wheel_.chars = std::min((float)n, kMaxWheelLines);
}

// There is one scale for everything in the window, so with larger text everything grows, as it does on a
// monitor with a larger scale.
float Window::scaleOn(float monitor) const {
    return graphics_.seam().scaleFor(monitor * textScale_) * zoom_;
}

void Window::setZoom(float zoom) {
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (zoom == zoom_) return;
    zoom_ = zoom;
    if (!hwnd_) return;   // (create() goes by it)
    changeScale(scaleOn(dpiScale(hwnd_)), nullptr);
    growToSmallestSize();
}

// The smallest size the window may have grows with its scale. Windows holds a window to it only while its
// size is being changed, so one that has become too small is made that large here.
void Window::growToSmallestSize() {
    RECT r{};
    if (IsZoomed(hwnd_) || IsIconic(hwnd_) || !GetWindowRect(hwnd_, &r)) return;
    MINMAXINFO least{};
    msgMinMaxInfo(least);
    const LONG w = std::max(r.right - r.left, least.ptMinTrackSize.x);
    const LONG h = std::max(r.bottom - r.top, least.ptMinTrackSize.y);
    if (w == r.right - r.left && h == r.bottom - r.top) return;
    // Where it would reach beyond the monitor's work area, it moves up and to the left instead.
    MONITORINFO mi{sizeof(mi)};
    if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
        r.left = std::max(mi.rcWork.left, std::min(r.left, mi.rcWork.right - w));
        r.top = std::max(mi.rcWork.top, std::min(r.top, mi.rcWork.bottom - h));
    }
    SetWindowPos(hwnd_, nullptr, r.left, r.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// The one way to another scale: the window came to another monitor, or the user wants larger text or
// another zoom.
void Window::changeScale(float scale, const RECT* moveTo) {
    scale_ = std::clamp(scale, kMinScale, kMaxScale);
    canvas_.setScale(scale_);
    const OwnedFont before = edits_.retireFont();   // text boxes use it until they have been told, below
    hideTooltip();                                  // its place was in the old scale
    if (moveTo)
        SetWindowPos(hwnd_, nullptr, moveTo->left, moveTo->top, moveTo->right - moveTo->left,
                     moveTo->bottom - moveTo->top, SWP_NOZORDER | SWP_NOACTIVATE);
    onScaleChanged();
    tellAppearanceChanged();
    if (mouseInside_) cursorInClient(mouse_);
    relayout();
}

// ================================================================ layout
Rect Window::clientRect() const {
    RECT rc{};
    if (hwnd_) GetClientRect(hwnd_, &rc);
    return Rect{0, 0, rc.right / scale_, rc.bottom / scale_};
}

void Window::relayout() {
    checkThread();
    if (!hwnd_) return;
    const Rect r = clientRect();
    if (root_) root_->setBounds(r);
    for (size_t i = 0; i < overlays_.size(); ++i)
        overlays_[i].widget->setBounds(r);
    if (!capture_) updateHover(mouse_);   // something else can lie under the pointer now, which has not moved
    invalidate();
}

// ================================================================ who is in the window
void Window::adoptRoot(std::unique_ptr<Widget> w) {
    checkThread();
    if (root_) {
        graveyard_.reserve(graveyard_.size() + 1);
        bury(std::move(root_));
    }
    root_ = std::move(w);
    root_->window_ = this;
    relayout();
}

// Takes a widget tree out of the window. It is destroyed when no call into the toolkit is under
// way any more: the call that removes it may be one of its own (see DispatchScope). The caller has
// reserved the place in the graveyard, so that nothing can fail once things have begun to change.
void Window::bury(std::unique_ptr<Widget> w) {
    widgetGone(w.get());
    w->broadcastRemoved();
    w->window_ = nullptr;
    w->parent_ = nullptr;
    graveyard_.push_back(std::move(w));
}

void Window::swapChild(std::unique_ptr<Widget>& place, std::unique_ptr<Widget> fresh) {
    checkThread();
    graveyard_.reserve(graveyard_.size() + 1);
    bury(std::exchange(place, std::move(fresh)));
    invalidate();
}

void Window::widgetGone(Widget* w) {
    if (access_) access_->widgetGone(w);
    if (focus_ && focus_->isInside(w)) focus_ = nullptr;
    if (hover_ && hover_->isInside(w)) hover_ = nullptr;
    if (capture_ && capture_->isInside(w)) {
        capture_ = nullptr;   // (it is going away: nothing to tell)
        captureButton_ = MouseButton::None;
    }
    for (Overlay& o : overlays_)
        if (o.focusBefore && o.focusBefore->isInside(w)) o.focusBefore = nullptr;
    auto inside = [w](const Widget* source) {
        return source->isInside(w);
    };
    std::erase_if(quietSources_, inside);
    std::erase_if(animating_, inside);
}

void Window::widgetOutOfReach(Widget* w) {
    if (capture_ && capture_->isInside(w)) cancelCapture();
    if (focus_ && focus_->isInside(w)) {
        const Rect at = focus_->bounds;
        setFocus(nullptr);
        focusWasAt_ = at;
    }
    if (hover_ && hover_->isInside(w)) setHover(nullptr);
}

Window::DispatchScope::DispatchScope(Window* window) : window_(window) {
    if (window_) ++window_->dispatchDepth_;
}

Window::DispatchScope::~DispatchScope() {
    if (window_ && --window_->dispatchDepth_ == 0) window_->settled();
}

// The outermost call into the toolkit is returning: whatever Windows brought has been dealt with.
void Window::settled() {
    if (!graveyard_.empty()) {
        // Nothing of a removed widget is running any more. Destroying widgets can send messages (a
        // hosted EDIT losing the focus, for one): the list is taken first and the depth held, so that
        // those cannot start this again.
        std::vector<std::unique_ptr<Widget>> dead;
        dead.swap(graveyard_);
        ++dispatchDepth_;
        dead.clear();
        --dispatchDepth_;
    }
    if (access_) access_->tellChanges();
}

// ================================================================ overlays
Widget* Window::pushOverlay(std::unique_ptr<Widget> w) {
    checkThread();
    Widget* raw = w.get();
    raw->window_ = this;
    overlays_.push_back(Overlay{std::move(w), focus_});
    setHover(nullptr);
    cancelCapture();   // (a drag under way ends here: its widget is told, not just forgotten)
    hideTooltip();
    raw->setBounds(clientRect());
    setFocus(raw->focusable() ? raw : nullptr);
    focusWasAt_ = Rect{};
    accessChanged(*raw, Part{}, AccessChange::Opened);
    invalidate();
    return raw;
}

void Window::popOverlay(Widget* w) {
    checkThread();
    size_t at = 0;
    while (at < overlays_.size() && overlays_[at].widget.get() != w)
        ++at;
    if (at == overlays_.size()) return;
    graveyard_.reserve(graveyard_.size() + 1);
    const bool wasTop = at + 1 == overlays_.size();
    Widget* back = overlays_[at].focusBefore;
    std::unique_ptr<Widget> closed = std::move(overlays_[at].widget);
    overlays_.erase(overlays_.begin() + (ptrdiff_t)at);
    if (!wasTop) {   // the one that was above it had the focus from it, and now goes back to where this one would have
        Widget*& above = overlays_[at].focusBefore;
        if (!above || above->isInside(w)) above = back;
    }
    accessChanged(*closed, Part{}, AccessChange::Closed);   // (while it still has a name)
    bury(std::move(closed));
    if (wasTop) {
        Widget* top = topOverlay();
        const Rect was = back ? back->bounds : Rect{};
        if (!back || !back->isVisibleInTree() || !back->isEnabledInTree() || (top && !back->isInside(top)))
            back = top && top->focusable() ? top : nullptr;
        setFocus(back);
        focusWasAt_ = back ? Rect{} : was;
    } else {
        closeTransient(at);   // a menu that was opened from it
    }
    if (!capture_ && hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    invalidate();
}

// Closes the menus among the overlays from this index on.
void Window::closeTransient(size_t from) {
    for (size_t i = overlays_.size(); i-- > from;)
        if (i < overlays_.size() && overlays_[i].widget->transient()) popOverlay(overlays_[i].widget.get());
}

Widget* Window::topTarget() const {
    return overlays_.empty() ? root_.get() : overlays_.back().widget.get();
}

// ================================================================ focus
// Can the user see this widget and get at it, with no dialog or menu over it?
bool Window::inReach(const Widget* w) const {
    return w->isVisibleInTree() && w->isInside(topTarget());
}

void Window::setFocus(Widget* w) {
    checkThread();
    if (w && w->window() != this) return;   // not (or no longer) in this window
    if (w && !overlays_.empty() && !w->isInside(topTarget())) {
        // It lies under a dialog or a menu: it gets the keyboard when what is over it closes.
        size_t above = 0;
        for (size_t i = 0; i < overlays_.size(); ++i)
            if (w->isInside(overlays_[i].widget.get())) above = i + 1;
        overlays_[above].focusBefore = w;
        return;
    }
    if (w == focus_) return;
    Widget* old = focus_;
    focus_ = w;
    focusWasAt_ = Rect{};
    // Widgets hosting a native control move the Win32 focus themselves in onFocus().
    if (old) old->onFocus(false);
    if (w && focus_ == w) w->onFocus(true);
    invalidate();
}

// Where a key press or a character goes: to the widget with the focus - unless the user cannot see
// it (its page was left, its pane was closed) or it is switched off, for keys must not act on what
// is not on show, nor be lost in what does not take them.
Widget* Window::keyTarget() {
    if (focus_ && (!inReach(focus_) || !focus_->isEnabledInTree())) setFocus(nullptr);
    return focus_ ? focus_ : topTarget();
}

bool Window::dispatchKey(const KeyEvent& e) {
    if (e.vk == VK_ESCAPE && capture_) {   // Esc in the middle of a drag, or with a button held down: never mind
        cancelCapture();
        return true;
    }
    return dispatchKeyFrom(keyTarget(), e);
}

bool Window::dispatchKeyFrom(Widget* start, const KeyEvent& e) {
    // A modal overlay has the keyboard to itself, whoever says it was meant.
    const bool modal = !overlays_.empty();
    if (modal && (!start || !start->isInside(topTarget()))) start = topTarget();
    if (offerKey(start, e)) return true;
    const bool plain = !e.mods.ctrl && !e.mods.alt;
    if (e.vk == VK_TAB && plain) return moveFocus(e.mods.shift);
    if (modal || !overlays_.empty()) return false;
    if (onAccelerator(e)) return true;
    // (F10 and Shift+F10, and the menu key: whoever has a menu of their own has opened it above.)
    return plain && (e.vk == VK_F10 || e.vk == VK_APPS) && !e.repeat && onMenuKey();
}

void Window::handleChar(wchar_t ch) {
    for (Widget* w = keyTarget(); w; w = w->parent()) {
        const Widget::Watch watch(w);
        if ((w->enabled && w->onChar(ch)) || watch.gone()) break;
    }
}

// ================================================================ mouse
Widget* Window::hitTest(Point p) const {
    Widget* t = topTarget();
    return t ? t->hitTest(p) : nullptr;
}

void Window::setHover(Widget* h) {
    if (h == hover_) return;
    Widget* old = hover_;
    hover_ = h;
    if (old) old->onMouseLeave();
    if (h && hover_ == h) h->onMouseEnter();
    invalidate();
}

void Window::updateHover(Point p) {
    setHover(mouseInside_ ? hitTest(p) : nullptr);
}

void Window::handleMouseMove(Point p, Mods mods) {
    mouseInside_ = true;
    const bool moved = std::abs(p.x - mouse_.x) > 0.01f || std::abs(p.y - mouse_.y) > 0.01f;
    mouse_ = p;
    MouseEvent e;
    e.pos = p;
    e.mods = mods;
    if (capture_) {
        capture_->onMouseMove(e);
    } else {
        updateHover(p);
        if (hover_ && hover_->isEnabledInTree()) hover_->onMouseMove(e);
    }
    if (!moved) return;
    if (tooltip_.showing() && tooltip_.leftBehind(p)) hideTooltip();
    if (!tooltip_.showing() && !capture_ && hwnd_) tipArmed_ = SetTimer(hwnd_, TIMER_TIP, kTipDelayMs, nullptr) != 0;
}

void Window::handleMouseDown(const MouseEvent& event) {
    MouseEvent e = event;
    e.clicks = std::max(1, e.clicks);
    if (std::exchange(keysInUse_, false)) invalidate();
    hideTooltip();
    mouse_ = e.pos;
    mouseInside_ = true;
    if (capture_ && captureButton_) {
        // While one button is held on a widget (a scroll bar being dragged, a pressed button), a
        // press of another button does not take the mouse away from it.
        if (e.button != captureButton_) return;
        cancelCapture();   // the same button again: its release never reached us
    }
    dispatchMouseDown(e);
}

void Window::dispatchMouseDown(const MouseEvent& e) {
    updateHover(e.pos);
    if (!hover_ || !hover_->isEnabledInTree()) return;   // a disabled widget takes the click and does nothing
    Widget* f = hover_;
    while (f && !f->focusOnClick())
        f = f->parent();
    if (f)
        setFocus(f);
    else if (focus_ && GetFocus() != hwnd_)
        setFocus(nullptr);   // clicking empty space leaves a text box

    Widget* w = hover_;   // re-read: setFocus callbacks may have changed the tree
    while (w) {
        capture_ = w;
        captureButton_ = e.button;
        const bool handled = w->onMouseDown(e);
        // Destroyed or removed by its own handler, or the mouse was taken from it (it opened a
        // dialog, or a menu whose messages reached us): either way this press is dealt with, and
        // w must not be touched.
        if (capture_ != w) return;
        if (handled) break;
        w = w->parent();
    }
    capture_ = w;
    captureButton_ = w ? e.button : MouseButton::None;
    if (capture_ && hwnd_) SetCapture(hwnd_);
}

void Window::cancelCapture() {
    Widget* w = std::exchange(capture_, nullptr);
    captureButton_ = MouseButton::None;
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    if (!w) return;
    w->onCaptureLost();
    invalidate();
}

// Gives a release to the widget that has the mouse. False: it was not the button that is held there.
bool Window::releaseMouse(const MouseEvent& e) {
    mouse_ = e.pos;
    if (capture_ && captureButton_ && e.button && e.button != captureButton_) return false;
    Widget* w = std::exchange(capture_, nullptr);
    captureButton_ = MouseButton::None;
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    if (w) w->onMouseUp(e);
    return true;
}

// The mouse belongs to nobody now: lights up what is under the pointer.
void Window::settleHover(Point p, bool inside) {
    mouseInside_ = inside;
    updateHover(p);
    invalidate();
}

void Window::handleMouseUp(const MouseEvent& e, Point cursorAfter, bool insideAfter) {
    if (releaseMouse(e)) settleHover(cursorAfter, insideAfter);
}

void Window::handleWheel(const MouseEvent& e, float dx, float dy) {
    hideTooltip();
    if (e.mods.shift && dy != 0 && dx == 0) {
        dx = -dy;
        dy = 0;
    }
    for (Widget* w = hitTest(e.pos); w; w = w->parent()) {
        if (!w->isEnabledInTree()) continue;   // over a disabled widget the wheel turns what it lies in
        const Widget::Watch watch(w);
        if (w->onWheel(e, dx, dy) || watch.gone()) break;
    }
}

// ================================================================ tooltip and toast
void Window::hideTooltip() {
    tipArmed_ = false;
    if (hwnd_) KillTimer(hwnd_, TIMER_TIP);
    if (tooltip_.hide()) invalidate();
}

void Window::toast(std::wstring text, bool error) {
    checkThread();
    onToast(text, error);
    announce(text, error);
    toast_.show(std::move(text), error, now());
    if (hwnd_) SetTimer(hwnd_, TIMER_TOAST, kToastCheckMs, nullptr);
    invalidate();
}

// ================================================================ for those who cannot see it (ui/access.h)
void Window::announce(const std::wstring& text, bool error) {
    checkThread();
    if (access_) access_->announce(text, error);
}

void Window::accessChanged(const Widget& w, const Part& part, AccessChange what) {
    if (access_) access_->changed(w, part, what);
}

// A program asks what is in the window. Only here is anything made for that, so a window nobody asks
// pays nothing. False: it asks for something else, or UI Automation cannot be had on this Windows.
bool Window::msgGetObject(WPARAM wp, LPARAM lp, LRESULT& answer) {
    if (!Accessibility::isAskedFor(lp) || !Accessibility::available()) return false;
    if (!access_) access_ = std::make_unique<Accessibility>(*this);
    answer = access_->answer(wp, lp);
    return true;
}

// ALT was pressed and let go by itself, or F10 went to a text box of Windows: both arrive here. (F10
// pressed anywhere else has been dealt with as a key.)
bool Window::msgMenuKey() {
    if (const Widget* top = topOverlay()) {
        if (!top->transient()) return false;
        closeTransient(0);   // an open menu closes, as those of Windows do
        return true;
    }
    return onMenuKey();
}

// ================================================================ messages
Point Window::toDip(LPARAM lp) const {
    return Point{GET_X_LPARAM(lp) / scale_, GET_Y_LPARAM(lp) / scale_};
}

// Where the pointer is now (DIPs). False: Windows will not say (another desktop has the input: an
// administrator question, the lock screen), and `p` is left as it was.
bool Window::cursorInClient(Point& p) const {
    POINT pt{};
    if (!hwnd_ || !GetCursorPos(&pt) || !ScreenToClient(hwnd_, &pt)) return false;
    p = Point{pt.x / scale_, pt.y / scale_};
    return true;
}

LRESULT CALLBACK Window::staticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self;
    if (msg == WM_NCCREATE) {
        self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    DispatchScope scope(self);
    const LRESULT r =
        guardedCall([&] { return self->proc(msg, wp, lp); }, [&] { return self->messageLost(hwnd, msg, wp, lp); });
    if (msg == WM_NCDESTROY) self->nativeWindowGone();
    return r;
}

// There was no memory to deal with this message. The frame is not drawn, the click not handled, but
// the window stays up. What the toolkit answers itself has been dealt with in part and is not given
// to Windows on top of that: for WM_CLOSE, say, that would close the window unasked.
LRESULT Window::messageLost(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT:
            ValidateRect(hwnd, nullptr);   // or the same failing paint would be asked for again and again
            return 0;
        case WM_DESTROY:
            // without a main window the program ends, whatever else there was to do
            if (g_main == this) PostQuitMessage(0);
            return 0;
        case WM_NCCREATE:
        case WM_CLOSE:
        case WM_SIZE:
        case WM_DPICHANGED:
        case WM_GETMINMAXINFO:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_CAPTURECHANGED:
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_CHAR:
        case WM_COMMAND:
        case WM_TIMER:
        case WM_MOUSELEAVE: return 0;
        default:
            if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg >= WM_APP) return 0;
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// The native window has received its last message.
void Window::nativeWindowGone() {
    if (g_main == this) UiQueue::get().close();   // nothing may be posted to a dead window
    if (access_) access_->windowGone();
    canvas_.discard();
    hwnd_ = nullptr;
    animTimer_ = 0;
    recopying_ = false;
}

LRESULT Window::proc(UINT msg, WPARAM wp, LPARAM lp) {
    const HWND self = hwnd_;
    // Frames are copied to the window only where they changed, which is right only while the window
    // still holds what we copied before. It may not after any of these. WM_ERASEBKGND is the general
    // sign: only Windows asks for the background (our own redraw requests do not), and it does when
    // part of the window was uncovered, shown or recreated. WM_SIZE also means back from minimized.
    if (msg == WM_ERASEBKGND || msg == WM_SIZE || msg == WM_SHOWWINDOW || msg == WM_DISPLAYCHANGE ||
        msg == WM_DWMCOMPOSITIONCHANGED)
        canvas_.damageAll();
    if (UiQueue::get().wakeLost()) UiQueue::get().wakeAgain();

    LRESULT answer = 0;
    if (onMessage(msg, wp, lp, answer)) return answer;
    answer = 0;
    if (inputMessage(msg, wp, lp, answer) || editMessage(msg, wp, lp, answer)) return answer;

    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: msgPaint(); return 0;
        // somebody wants the picture in a device context of their own (PrintWindow, remote
        // assistance)
        case WM_PRINTCLIENT:
            if (drawLastFrame((HDC)wp)) return 0;
            break;
        case WM_SIZE: msgSize(wp, LOWORD(lp), HIWORD(lp)); return 0;
        case WM_SHOWWINDOW:
            if (!wp) finishAnimations();
            syncRecopyTimer(wp != 0 && !IsIconic(hwnd_));
            break;
        case WM_DPICHANGED: msgDpiChanged(HIWORD(wp), *reinterpret_cast<const RECT*>(lp)); return 0;
        case WM_GETMINMAXINFO: msgMinMaxInfo(*reinterpret_cast<MINMAXINFO*>(lp)); return 0;
        case WM_SETTINGCHANGE: msgSettingChange(wp, reinterpret_cast<const wchar_t*>(lp)); break;
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            if (highContrast_ || systemUsesHighContrast()) applyTheme();
            break;
        case WM_ACTIVATE: msgActivate(LOWORD(wp) != WA_INACTIVE); break;
        case WM_SETFOCUS:
            if (focus_ && inReach(focus_)) focus_->onFocus(true);   // lets a text box reclaim native focus
            invalidate();
            return 0;
        case WM_KILLFOCUS: invalidate(); return 0;
        case WM_TIMER: msgTimer(wp); return 0;
        case WM_GETOBJECT:
            if (msgGetObject(wp, lp, answer)) return answer;
            break;
        case WM_SYSCOMMAND:
            // (lp: a letter that was pressed with ALT)
            if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0 && msgMenuKey()) return 0;
            break;
        case WM_APP_ACCESS:
            if (access_) access_->runCalls();
            ReplyMessage(0);   // whoever asked can go on: what is still to be done here is not for them to wait for
            return 0;
        case WM_APP_POST: UiQueue::get().run(); return 0;
        case WM_CLOSE:
            if (onCloseRequest() && hwnd_) DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            if (access_) access_->windowGone();   // while UI Automation can still be told so
            onDestroyed();
            return 0;
    }
    return DefWindowProcW(self, msg, wp, lp);
}

// What the user does with the mouse and the keyboard. True: dealt with, and `answer` (0 on entry) is
// what Windows is told.
bool Window::inputMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& answer) {
    switch (msg) {
        case WM_MOUSEMOVE: msgMouseMove(toDip(lp)); return true;
        case WM_MOUSELEAVE: msgMouseLeave(); return true;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK: msgButtonDown(msg, toDip(lp)); return true;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: msgButtonUp(msg, toDip(lp)); return true;
        case WM_CAPTURECHANGED:
            if (capture_ && (HWND)lp != hwnd_) cancelCapture();
            return true;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: msgWheel(msg, wp, lp); return true;
        case WM_SETCURSOR: {
            if (LOWORD(lp) != HTCLIENT || (HWND)wp != hwnd_) return false;
            Widget* w = capture_ ? capture_ : hover_;
            const HCURSOR cur = w ? w->cursor(mouse_) : nullptr;
            SetCursor(cur ? cur : LoadCursorW(nullptr, IDC_ARROW));
            answer = TRUE;
            return true;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            hideTooltip();
            keyTaken_ = dispatchKey(KeyEvent{(UINT)wp, currentMods(), (HIWORD(lp) & KF_REPEAT) != 0});
            return keyTaken_;
        case WM_KEYUP:
        case WM_SYSKEYUP: keyTaken_ = false; return false;
        case WM_CHAR:
            // A key that was a command (Space on a list row) does not type its character as well.
            if (!std::exchange(keyTaken_, false)) handleChar((wchar_t)wp);
            return true;
        default: return false;
    }
}

// What the native EDIT controls in this window ask and tell it. Any program may send these messages
// with any handle: only the controls we made ourselves have a widget behind them.
bool Window::editMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& answer) {
    const bool colours = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORSTATIC;
    if (!colours && (msg != WM_COMMAND || HIWORD(wp) != EN_CHANGE)) return false;
    EditHost* host = edits_.hostOf((HWND)lp);
    if (!host) return false;
    if (!colours) {
        host->editChanged();
        return true;
    }
    const Color back = host->editBackColor();
    const HBRUSH brush = edits_.brush(back);
    if (!brush) return false;
    SetTextColor((HDC)wp, host->editTextColor().colorref());
    SetBkColor((HDC)wp, back.colorref());
    answer = (LRESULT)brush;
    return true;
}

void Window::msgPaint() {
    struct Paint {
        explicit Paint(HWND h) : hwnd(h) { BeginPaint(hwnd, &ps); }
        ~Paint() { EndPaint(hwnd, &ps); }   // also when drawing ran out of memory
        HWND hwnd;
        PAINTSTRUCT ps{};
    } const paint(hwnd_);
    render();
}

void Window::msgSize(WPARAM kind, int w, int h) {
    if (kind == SIZE_MINIMIZED) {
        finishAnimations();
        syncRecopyTimer(false);
        return;
    }
    if (IsWindowVisible(hwnd_)) syncRecopyTimer(true);
    canvas_.resize(w, h);
    relayout();
}

void Window::msgDpiChanged(UINT dpi, const RECT& suggested) {
    // Windows suggests the old size in the new scale: right when the user drags the window to
    // another monitor. When the program itself puts it there, the size it gave is already the one
    // for that monitor; scaled once more, the window would grow or shrink with every start.
    const float monitor = dpi ? dpi / (float)USER_DEFAULT_SCREEN_DPI : dpiScale(hwnd_);
    changeScale(scaleOn(monitor), placing_ ? nullptr : &suggested);
}

void Window::msgMinMaxInfo(MINMAXINFO& info) const {
    LONG w = (LONG)(minW_ * scale_), h = (LONG)(minH_ * scale_);
    // On a small screen, or a strongly scaled one, the window must still fit.
    MONITORINFO mi{sizeof(mi)};
    if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
        w = std::min(w, mi.rcWork.right - mi.rcWork.left);
        h = std::min(h, mi.rcWork.bottom - mi.rcWork.top);
    }
    info.ptMinTrackSize = POINT{w, h};
}

void Window::msgSettingChange(WPARAM what, const wchar_t* area) {
    graphics_.systemSettingsChanged();
    // (The size of text is not among the settings that this message names: it is looked at every time.)
    if (const float text = systemTextScale(); text != textScale_) {
        textScale_ = text;
        changeScale(scaleOn(dpiScale(hwnd_)), nullptr);
    }
    // the text boxes' font is made again
    if (what == SPI_SETFONTSMOOTHING || what == SPI_SETFONTSMOOTHINGTYPE) changeScale(scale_, nullptr);
    if (what == SPI_SETWHEELSCROLLLINES || what == SPI_SETWHEELSCROLLCHARS) readWheelSettings();
    const bool colours = area && wcscmp(area, L"ImmersiveColorSet") == 0;
    if (what == SPI_SETHIGHCONTRAST || (colours && themeMode_ == ThemeMode::System)) applyTheme();
}

void Window::msgActivate(bool active) {
    active_ = active;
    if (!active) {
        hideTooltip();
        closeTransient(0);   // like a menu of Windows, ours closes when the user turns to another window
    }
    onActivated(active);
    invalidate();
}

void Window::msgMouseMove(Point p) {
    if (!leaveTracked_) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        leaveTracked_ = TrackMouseEvent(&tme) != 0;   // (refused: asked again with the next move)
    }
    handleMouseMove(p, currentMods());
}

void Window::msgMouseLeave() {
    leaveTracked_ = false;
    mouseInside_ = false;
    mouse_ = Point{-1, -1};
    if (!capture_) setHover(nullptr);
    hideTooltip();
}

void Window::msgButtonDown(UINT msg, Point p) {
    MouseEvent e;
    e.pos = p;
    e.button = buttonOf(msg);
    e.clicks = (msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK) ? 2 : 1;
    e.mods = currentMods();
    const int key = e.button == MouseButton::Left    ? VK_LBUTTON
                    : e.button == MouseButton::Right ? VK_RBUTTON
                                                     : VK_MBUTTON;
    const bool down = GetKeyState(key) < 0;
    handleMouseDown(e);
    // The handler may have run a message loop of its own (a menu, a file dialog) that saw the
    // button come up again: then no release will reach us, and the widget would keep the mouse.
    if (capture_ && down && GetKeyState(key) >= 0) cancelCapture();
}

void Window::msgButtonUp(UINT msg, Point p) {
    MouseEvent e;
    e.pos = p;
    e.button = buttonOf(msg);
    e.mods = currentMods();
    if (!releaseMouse(e) || !hwnd_) return;
    // Where the pointer is after the release was handled: the handler may have shown a menu.
    Point at = p;
    cursorInClient(at);
    settleHover(at, clientRect().contains(at));
}

void Window::msgWheel(UINT msg, WPARAM wp, LPARAM lp) {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(hwnd_, &pt);
    MouseEvent e;
    e.pos = Point{pt.x / scale_, pt.y / scale_};
    e.mods = currentMods();
    const float notches = GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
    handleWheel(e, msg == WM_MOUSEHWHEEL ? notches : 0.f, msg == WM_MOUSEWHEEL ? notches : 0.f);
}

void Window::msgTimer(UINT_PTR id) {
    if (id == TIMER_ANIM) {
        ++frameStats_.animTicks;
        keepAnimating();
    } else if (id == TIMER_TIP) {
        KillTimer(hwnd_, TIMER_TIP);
        if (std::exchange(tipArmed_, false) && hover_ && hover_->isVisibleInTree() && !capture_ && mouseInside_ &&
            active_) {
            std::wstring tip = hover_->tooltip(mouse_);
            if (!tip.empty()) {
                tooltip_.show(std::move(tip), mouse_);
                invalidate();
            }
        }
    } else if (id == TIMER_TOAST) {
        if (toast_.expire(now())) invalidate();
        if (!toast_.showing()) KillTimer(hwnd_, TIMER_TOAST);
    } else if (id == TIMER_RECOPY) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

}   // namespace ui
