// The window that a widget tree lives in: it turns messages from Windows into calls on widgets,
// decides who has the keyboard and the mouse, holds the dialogs and menus that lie over the root
// widget, and draws the frames (ui/widget_frame.cpp).
#pragma once

#include "ui/widget.h"
#include "ui/widget_edits.h"
#include "ui/widget_notices.h"
#include "ui/widget_theme.h"

namespace ui {

class Accessibility;

// Runs the toolkit's answer to one call from Windows (a window procedure). An exception must not
// travel on into Windows, which knows nothing of it. When memory ran out, this one message is lost:
// `lost` says what is to be returned for it, the window stays, and the next message may fit.
// Anything else that is thrown is a defect: the program ends here and now, through crash recovery
// (std::terminate, by way of noexcept), instead of going on in an unknown state.
template <class Body, class Lost>
LRESULT guardedCall(Body body, Lost lost) noexcept {
    try {
        return body();
    } catch (const std::bad_alloc&) {
        return lost();
    }
}

// How far one notch of the mouse wheel goes: the user's setting in Windows.
struct WheelSteps {
    float lines = 3;       // rows, vertically
    bool byPage = false;   // "one screen at a time" instead
    float chars = 3;       // characters, horizontally
};

class Window {
public:
    struct Params {
        std::wstring title = L"Window";
        int width = 1180, height = 760;        // DIPs
        int minWidth = 720, minHeight = 460;   // DIPs
        bool show = true;
        bool activate = true;
        HWND owner = nullptr;
        const RECT* placement = nullptr;   // saved normal position in screen pixels (optional)
        bool maximized = false;
        std::function<void(const wchar_t*)> onStage;   // told how far create() has got (for a start-up timeline)
    };

    // `graphics`: what this window draws with and has in common with others (ui/canvas_context.h). It has
    // to last longer than the window.
    explicit Window(RenderContext& graphics);
    virtual ~Window();
    RenderContext& graphics() const { return graphics_; }

    bool create(const Params& p);
    HWND hwnd() const { return hwnd_; }
    float scale() const { return scale_; }
    // The user's own enlargement of everything in the window, on top of the monitor's scale and of the text
    // size chosen in Windows: 1 is none. Kept within kMinZoom..kMaxZoom. May be set before create().
    void setZoom(float zoom);
    float zoom() const { return zoom_; }
    static constexpr float kMinZoom = 0.5f, kMaxZoom = 3.f;
    Canvas& canvas() { return canvas_; }
    const Theme& theme() const { return theme_; }
    ThemeMode themeMode() const { return themeMode_; }
    void setThemeMode(ThemeMode m);
    bool active() const { return active_; }

    // Shows the window where it was when its place was saved (WINDOWPLACEMENT::rcNormalPosition,
    // which counts from the work area). The rectangle comes from a file: it is moved and made
    // smaller as far as is needed for its title bar to be within reach on a monitor that exists.
    // False: nothing could be made of it, and the window is shown where it is.
    bool restorePlacement(const RECT& normal, int showCmd);

    template <class T>
    T* setRoot(std::unique_ptr<T> w) {
        T* raw = w.get();
        adoptRoot(std::move(w));
        return raw;
    }
    Widget* root() const { return root_.get(); }
    void relayout();
    void invalidate();
    // A request for a frame from a widget whose own picture is all that changed, and which can
    // bring it up to date inside the frame that is already there (Widget::paintQuiet): a list that
    // scrolled, or whose hover row moved. When nothing else has asked for a frame since the last
    // one, only those widgets are called and nothing else is drawn; otherwise it is an ordinary
    // frame. This is what makes a gliding list cheap: its rows are moved, not drawn again.
    void invalidateQuiet(Widget* source);
    // Something that is drawn has changed, but its frame can wait (the caller asks for one later):
    // from now on no frame may be made in place from the old picture.
    void contentChanged();
    Rect clientRect() const;   // DIPs

    // focus / capture / hover
    // While a dialog or menu is open, the keyboard is its own: a widget underneath that asks for
    // the focus gets it when the overlay above it closes.
    void setFocus(Widget* w);
    Widget* focus() const { return focus_; }
    Widget* hover() const { return hover_; }
    Widget* captured() const { return capture_; }
    Point mousePos() const { return mouse_; }
    const WheelSteps& wheel() const { return wheel_; }
    // What Tab does (backwards: Shift+Tab): the keyboard goes to the next of the widgets that take it,
    // in the order in which one reads them, and after the last to the first. Within a dialog or a menu
    // it stays there. False: there is none to go to.
    bool moveFocus(bool backwards);
    // The keys are being used to get around, and not the mouse. (A list then shows that it has the
    // keyboard even where no row of it does: it has it from the start, and need not say so to everybody.)
    bool keysInUse() const { return keysInUse_; }

    // modal overlays (drawn above the root, receive all input while present)
    Widget* pushOverlay(std::unique_ptr<Widget> w);
    void popOverlay(Widget* w);   // nothing happens when it is not (or no longer) an overlay
    bool hasOverlay() const { return !overlays_.empty(); }
    Widget* topOverlay() const { return overlays_.empty() ? nullptr : overlays_.back().widget.get(); }

    // Animations. From startAnimation() on, Widget::animate() is called before every frame until it
    // says that it has arrived; the frames this brings are quiet ones for that widget (see
    // invalidateQuiet). Ask canAnimate() first: where it says no (a hidden window, no timer to be
    // had, a program that does not want motion now) the widget goes straight to its goal.
    void startAnimation(Widget* w);
    bool canAnimate() const;
    double now() const { return tw::monotonicSeconds(); }

    // Runs a function on the UI thread, in the main window's message loop. May be called from
    // any thread at any time, also while the window is being closed. False: there is no main
    // window (not yet, or not any more) and the function was dropped without being run.
    static bool postMain(std::function<void()> fn);
    static Window* mainWindow();   // UI thread only

    void hideTooltip();
    void toast(std::wstring text, bool error = false);   // transient status message
    // For those who listen instead of looking (a screen reader): says it, and shows nothing.
    void announce(const std::wstring& text, bool error = false);
    void accessChanged(const Widget& w, const Part& part, AccessChange what);   // see Widget::accessChanged

    // Called by widgets about themselves.
    void widgetGone(Widget* w);         // it is being destroyed, or leaves the window
    void widgetOutOfReach(Widget* w);   // it was hidden or disabled: it gives up the keyboard and the mouse
    // see Widget::replaceChild; `place`: in its parent's list
    void swapChild(std::unique_ptr<Widget>& place, std::unique_ptr<Widget> fresh);

    // Routes a key press through the focus chain, then to what every window does with a key (Tab goes on
    // to the next widget), to window accelerators and to the window's menu.
    bool dispatchKey(const KeyEvent& e);
    // Same, but starting at a specific widget (used by hosted native controls).
    bool dispatchKeyFrom(Widget* start, const KeyEvent& e);

    // Where input goes: what the messages of Windows are turned into.
    void handleMouseMove(Point p, Mods mods);
    void handleMouseDown(const MouseEvent& e);
    void handleMouseUp(const MouseEvent& e, Point cursorAfter, bool insideAfter);
    void handleWheel(const MouseEvent& e, float dx, float dy);
    void handleChar(wchar_t ch);

    // Draws what is in the window into another canvas, which has its size and its scale: a picture of it.
    // `fresh`: as a new frame, for which everything is brought up to date first; otherwise as it was when
    // the last one was drawn.
    void drawInto(Canvas& c, bool fresh);

    // Held around every call from Windows into the toolkit on behalf of a window: its own window
    // procedure and those of the native controls it hosts. A widget removed while any such call
    // is under way (a dialog closed by a key typed into its own text box) is kept until the
    // outermost one returns, so that no widget is destroyed while its own code is still running.
    class DispatchScope {
    public:
        explicit DispatchScope(Window* window);
        ~DispatchScope();
        DispatchScope(const DispatchScope&) = delete;
        DispatchScope& operator=(const DispatchScope&) = delete;

    private:
        Window* window_;
    };

    // Native EDIT controls (see TextBox): what they are drawn with, and which are on screen.
    EditSupport& edits() { return edits_; }

    // Cost of drawing frames on the UI thread (milliseconds).
    struct FrameStats {
        u32 frames = 0;
        double totalMs = 0, maxMs = 0, lastMs = 0;
        double textMs = 0, presentMs = 0;   // totals: time spent drawing text / copying frames to the window
        // total over all frames of the share of the window that was copied (0..1 each)
        double copiedShare = 0;
        double movedShare = 0;   // the same for pixels Windows moved inside the window (a scrolled list)
        u32 movedFrames = 0;     // frames in which that happened
        u32 quietFrames = 0;     // frames made in place (nothing drawn but what a scrolled list uncovered)
        // ... of which nobody had asked for anything (Windows wanted the window drawn again)
        u32 quietIdle = 0;
        u32 animTicks = 0, animStops = 0;   // animation timer: ticks received, times it was stopped
        double quietMs = 0;                 // total time of those
        u32 nothingToCopy = 0;              // frames identical to what the window already showed
    };
    const FrameStats& frameStats() const { return frameStats_; }
    void resetFrameStats() { frameStats_ = {}; }

    // Said by a widget that has just drawn itself into the window and will next time move those
    // pixels instead of drawing them (Widget::paintQuiet). A build with debug checks compares the
    // area when the frame is finished and stops if something was drawn over it.
    void watchQuietArea(const Rect& area);
    // While a frame is drawn: what is being drawn now lies under a dialog or a menu.
    bool paintingUnderOverlay() const { return underOverlay_; }

protected:
    virtual bool onAccelerator(const KeyEvent&) { return false; }
    // F10, ALT pressed and let go by itself, or the menu key where nothing under the keyboard has a menu
    // of its own: opens the menu of the window. False: it has none.
    virtual bool onMenuKey() { return false; }
    // true: dealt with, and `result` is the answer
    virtual bool onMessage(UINT, WPARAM, LPARAM, LRESULT& /*result*/) { return false; }
    virtual void onCreated() {}
    virtual bool onCloseRequest() { return true; }   // return false to veto
    virtual void onDestroyed() {}
    virtual void onThemeChanged() {}
    virtual void onScaleChanged() {}   // scale() is another one than before
    virtual void onActivated(bool /*active*/) {}
    virtual void onRendered() {}                                            // a frame reached the screen
    virtual void onToast(const std::wstring& /*text*/, bool /*error*/) {}   // one is about to be shown
    // May things glide, or are they to jump? Asked before every step of an animation. The program
    // knows what the user prefers and how much the machine can spare.
    virtual bool motionAllowed() const { return true; }

private:
    friend class Accessibility;   // tells other programs what is in the window

    // The window's timers. (The program that derives from it numbers its own from 100 on.)
    enum : UINT_PTR { TIMER_ANIM = 1, TIMER_TIP, TIMER_TOAST, TIMER_RECOPY };

    // One dialog or menu, and what had the keyboard before it opened.
    struct Overlay {
        std::unique_ptr<Widget> widget;
        Widget* focusBefore = nullptr;
    };

    // messages
    static LRESULT CALLBACK staticProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT proc(UINT msg, WPARAM wp, LPARAM lp);
    bool inputMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& answer);
    bool editMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& answer);
    LRESULT messageLost(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void nativeWindowGone();
    void msgPaint();
    void msgSize(WPARAM kind, int w, int h);
    void msgDpiChanged(UINT dpi, const RECT& suggested);
    void msgMinMaxInfo(MINMAXINFO& info) const;
    void msgSettingChange(WPARAM what, const wchar_t* area);
    void msgActivate(bool active);
    void msgMouseMove(Point p);
    void msgMouseLeave();
    void msgButtonDown(UINT msg, Point p);
    void msgButtonUp(UINT msg, Point p);
    void msgWheel(UINT msg, WPARAM wp, LPARAM lp);
    void msgTimer(UINT_PTR id);
    bool msgMenuKey();
    bool msgGetObject(WPARAM wp, LPARAM lp, LRESULT& answer);
    bool drawLastFrame(HDC dc) const;

    // the native window
    void placeFirst(const Params& p);
    float scaleOn(float monitor) const;   // the scale of the window on a monitor with this one
    void changeScale(float scale, const RECT* moveTo);
    void growToSmallestSize();
    void applyTheme();
    void tellAppearanceChanged();
    void applyFrameColors();
    void readWheelSettings();
    Point toDip(LPARAM lp) const;
    bool cursorInClient(Point& p) const;
    void checkThread() const;

    // focus, hover, capture, overlays
    void adoptRoot(std::unique_ptr<Widget> w);
    void bury(std::unique_ptr<Widget> w);
    void closeTransient(size_t from);
    void settled();
    Widget* topTarget() const;
    bool inReach(const Widget* w) const;
    Widget* keyTarget();
    Widget* hitTest(Point p) const;
    void setHover(Widget* h);
    void updateHover(Point p);
    void dispatchMouseDown(const MouseEvent& e);
    bool releaseMouse(const MouseEvent& e);
    void settleHover(Point p, bool inside);
    void cancelCapture();

    // frames (ui/widget_frame.cpp)
    void render();
    void paintTree(Canvas& c);
    void prepareTree();
    void stepAnimations();
    void keepAnimating();
    void finishAnimations();
    void syncRecopyTimer(bool seen);
    bool renderQuiet();
    FocusCue focusCue() const;   // (these two: ui/widget_focus.cpp)
    void paintFocusCue(Canvas& c) const;
    bool coveredBySibling(const Widget* w) const;
    void checkQuietArea();

    HWND hwnd_ = nullptr;
    float scale_ = 1.f;       // of the monitor, times textScale_, times zoom_
    float textScale_ = 1.f;   // how much larger the user has asked Windows to make text
    float zoom_ = 1.f;        // how much larger, or smaller, the user has asked this program to make everything
    int minW_ = 720, minH_ = 460;
    // the window is being put where the program wants it: its size is not to be changed on the way
    bool placing_ = false;
    bool active_ = true;
    DWORD thread_ = 0;   // the thread this window belongs to
    RenderContext& graphics_;
    Canvas canvas_;
    Theme theme_ = Theme::darkTheme();
    ThemeMode themeMode_ = ThemeMode::System;
    bool highContrast_ = false;   // the theme follows a contrast theme of Windows
    WheelSteps wheel_;

    std::unique_ptr<Widget> root_;
    std::vector<Overlay> overlays_;
    std::vector<std::unique_ptr<Widget>> graveyard_;   // removed during a call into the toolkit (see DispatchScope)
    int dispatchDepth_ = 0;                            // such calls under way
    Widget* focus_ = nullptr;
    // where it was when its widget was hidden or disabled: Tab goes on from there
    Rect focusWasAt_;
    bool keysInUse_ = false;
    Widget* hover_ = nullptr;
    Widget* capture_ = nullptr;
    MouseButton::Id captureButton_ = MouseButton::None;   // the mouse button whose press gave it the mouse
    Point mouse_{-1, -1};
    bool mouseInside_ = false;
    bool leaveTracked_ = false;   // Windows will say when the pointer leaves
    bool keyTaken_ = false;       // the last key press was a command: the character it also makes is not typed

    // Quiet frames. contentEpoch_ counts ordinary requests for a frame; a frame may be made in
    // place only if none has come since the last frame was drawn.
    u64 contentEpoch_ = 1, paintedEpoch_ = 0;
    std::vector<Widget*> quietSources_;   // who asked for the coming frame quietly
    std::vector<Widget*> animating_;      // whose animation is under way
    UINT_PTR animTimer_ = 0;              // null: not running
    double timerRefusedAt_ = 0;           // Windows had no timer to give: no animations for a while
    bool underOverlay_ = false;           // see paintingUnderOverlay
    // the timer runs that has the window drawn again now and then (see syncRecopyTimer)
    bool recopying_ = false;
    FrameStats frameStats_;
    u32 gfxGeneration_ = 0;
    struct QuietArea {   // see watchQuietArea
        int left = 0, top = 0, right = 0, bottom = 0;
        std::vector<u32> pixels;
    };
    std::vector<QuietArea> quietAreas_;

    Tooltip tooltip_;
    bool tipArmed_ = false;   // the pointer rests: its timer runs
    Toast toast_;
    EditSupport edits_;
    std::unique_ptr<Accessibility> access_;   // made when a program first asks what is in the window; null until then
};

}   // namespace ui
