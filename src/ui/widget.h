// The widget tree of the Task Warden UI toolkit: input events and the base class of everything that
// is drawn in a window. The window itself (ui/widget_window.h) and menus (ui/widget_menu.h) come
// along with this header.
#pragma once

#include "ui/access_info.h"
#include "ui/canvas.h"

namespace ui {

class Window;

struct Mods {
    bool shift = false, ctrl = false, alt = false;
};

struct MouseButton {
    enum Id : int { None = 0, Left = 1, Right = 2, Middle = 3 };
};

struct MouseEvent {
    Point pos;
    // the one that was pressed or released; None for a move or a wheel step
    MouseButton::Id button = MouseButton::None;
    // a press: 1, or 2 when Windows took it for the second press of a double click; otherwise 0
    int clicks = 0;
    Mods mods;
};

struct KeyEvent {
    UINT vk = 0;
    Mods mods;
    bool repeat = false;   // the key has been held down: this press was made by the keyboard, not by the user
};

// Calls a handler that a widget's owner has set. The handler may replace itself, or destroy the
// widget it belongs to: a copy of it is called, and whoever calls this touches nothing of the
// widget afterwards (see Widget::Watch for code that has to go on).
template <class... P, class... A>
void fire(const std::function<void(P...)>& handler, A&&... args) {
    if (!handler) return;
    const std::function<void(P...)> copy = handler;
    copy(std::forward<A>(args)...);
}

// Where the outline goes that shows which widget has the keyboard. Its line lies just inside `at`; an
// empty rectangle: the widget shows it itself, or there is nothing to show.
struct FocusCue {
    Rect at;
    float radius = 4;
};

class Widget {
public:
    Widget() = default;
    virtual ~Widget();
    Widget(const Widget&) = delete;
    Widget& operator=(const Widget&) = delete;

    // Where it is in the window. Set with setBounds(), which lays out what is in it.
    Rect bounds;
    // For everybody to read. The setters below change them: they ask for a frame and keep the
    // window's idea of who has the keyboard and the mouse in step. (The widgets derived from this
    // one show their own state the same way: a read-only view of a member that is private.)
    const bool& visible = visible_;
    const bool& enabled = enabled_;

    // What other programs call this widget: a short name in plain letters that stays when the wording
    // changes ("processes.end"). UI Automation reports it as the AutomationId, and scripted runs go by
    // it ("button:#confirm"). Set by whoever makes the widget; empty: it has none.
    std::wstring scriptId;

    template <class T, class... A>
    T* add(A&&... a) {
        auto p = std::make_unique<T>(std::forward<A>(a)...);
        T* raw = p.get();
        addChild(std::move(p));
        return raw;
    }
    Widget* addChild(std::unique_ptr<Widget> w);
    // `fresh` takes the place of `old` among the children, and `old` goes the way of a closed
    // overlay: it hears onRemoved() and is destroyed when no code of its own can be running any
    // more (at once, if this is not in a window). Whoever calls this lays the new one out.
    void replaceChild(Widget* old, std::unique_ptr<Widget> fresh);
    const std::vector<std::unique_ptr<Widget>>& children() const { return children_; }
    Widget* parent() const { return parent_; }

    Window* window() const;
    void invalidate() const;
    void invalidateQuiet();   // see Window::invalidateQuiet
    void setBounds(const Rect& r) {
        bounds = r;
        layout();
    }
    // Underway: said by whoever is preparing the very frame in which it will be seen
    enum class Frame : bool { Ask, Underway };
    void setVisible(bool on, Frame frame = Frame::Ask);
    void setEnabled(bool on);
    bool isFocused() const;
    bool isHovered() const;
    bool hasCapture() const;   // a mouse button is being held on this widget
    bool isVisibleInTree() const;
    bool isEnabledInTree() const;
    bool isInside(const Widget* ancestor) const;   // this widget is `ancestor`, or lies in it

    // Tells whether a widget is still there after a call that may have destroyed it (a handler of
    // its owner, a message loop). Lives on the stack around that call.
    class Watch {
    public:
        explicit Watch(Widget* w);
        ~Watch();
        Watch(const Watch&) = delete;
        Watch& operator=(const Watch&) = delete;
        bool gone() const { return !widget_; }

    private:
        friend class Widget;
        Widget* widget_;
        Watch* next_;
    };

    virtual void layout() {}
    // Called before a frame is drawn, for every widget that will be in it: the place for whatever
    // follows from fields that somebody may have written since the last frame. paint() and
    // paintQuiet() then only draw, so that drawing twice gives the same picture twice.
    virtual void beforeFrame() {}
    virtual void paint(Canvas& c) { paintChildren(c); }
    // Brings this widget's part of the frame up to date in place, in a frame where nothing else has
    // changed (see Window::invalidateQuiet). False: it cannot; the whole frame is then drawn.
    // A widget that does this moves what is already in the picture: neither its parents nor widgets
    // beside it may draw over it (a build with debug checks tells: see Window::watchQuietArea).
    virtual bool paintQuiet(Canvas&) { return false; }
    // An animation begun with Window::startAnimation: moves it on to the time `now` (seconds).
    // False: it has arrived. finishAnimation() takes it to its end in one step.
    virtual bool animate(double /*now*/) { return false; }
    virtual void finishAnimation() {}
    virtual Widget* hitTest(Point p);
    virtual float preferredWidth(Canvas&) const { return 0; }   // 0 = no intrinsic width

    // How a row of widgets (a toolbar) that is wider than its place gets narrower. Whoever lays the
    // row out first has every widget back in full, unshrink(), and measures it. As long as the row
    // is `over` its place by some DIPs, it goes through these steps in their order and offers each to
    // the widgets one by one: shrink() returns by how much this one has become narrower, 0 when the
    // step is not for it. `width` is what it has in the row now. Neither asks for a frame: laying
    // out does.
    enum class ShrinkStep : u8 {
        Room,      // gives up space that holds nothing (a text box)
        Caption,   // an icon stands for the caption (a button)
        Choices,   // icons stand for several captions at once (a segmented switch)
    };
    virtual void unshrink() {}
    virtual float shrink(Canvas&, ShrinkStep, float /*width*/, float /*over*/) { return 0; }

    virtual bool onMouseDown(const MouseEvent&) { return false; }
    virtual void onMouseUp(const MouseEvent&) {}
    // The mouse was taken away while a button was held on this widget (another program came to the
    // front, a dialog opened, Esc was pressed): the press is abandoned, and what its release would
    // have done must not happen. A widget that acts only on a release inside itself need not
    // override this: it sees a release that is far outside.
    virtual void onCaptureLost();
    virtual void onMouseMove(const MouseEvent&) {}
    virtual void onMouseEnter() {}
    virtual void onMouseLeave() {}
    // notches; dy > 0: away from the user, dx > 0: to the right
    virtual bool onWheel(const MouseEvent&, float /*dx*/, float /*dy*/) { return false; }
    virtual bool onKey(const KeyEvent&) { return false; }
    virtual bool onChar(wchar_t) { return false; }
    virtual void onFocus(bool) {}

    // ---- the keyboard. Tab and Shift+Tab go through every widget of the window, or of the dialog that
    // is open, that is visible, enabled, focusable() and a tabStop(): from left to right and from top
    // to bottom, by where they are (see Window::moveFocus).
    virtual bool focusable() const { return false; }
    // Not one: what has the keyboard only while nothing in it has (a dialog, a menu).
    virtual bool tabStop() const { return true; }
    // Does a click move the keyboard here as well? A button is pressed and leaves it where it is, so
    // that the arrow keys go on working in the list the button is about.
    virtual bool focusOnClick() const { return focusable(); }
    // Widgets with the same answer (not null) are one stop: Tab goes to one of them and then past them
    // all. Going from one to the other is what they use the arrow keys for.
    virtual const void* tabGroup() const { return nullptr; }
    virtual void onTabbedTo() {}                       // Tab brought the keyboard here (after onFocus)
    virtual FocusCue focusCue() const { return {}; }   // asked of the widget that has the focus, in every frame

    // ---- for those who cannot see it (see ui/access_info.h)
    // What it is called, where nothing that is written on it says so: "Processes", for a table.
    std::wstring accessName;
    virtual Role role() const { return Role::None; }
    // Everything else there is to say. What is filled in here goes for every widget; those with a role
    // of their own call this first and add to it. `out.role` is filled in already.
    virtual void describe(PartInfo& out) const;
    virtual void act(PartAction what);                       // (what it does not know, it ignores)
    virtual void setValue(const std::wstring& /*text*/) {}   // of a text box: as if it had been typed
    virtual Parts* parts() { return nullptr; }               // what it draws that is no widget; null: nothing
    // The control of Windows that lies over it and has its keyboard, if there is one now.
    virtual HWND nativeControl() const { return nullptr; }
    // Something about it, or about a part of it, has changed: those who listen are told when the
    // event that brought it about has been dealt with. Costs nothing while nobody listens.
    void accessChanged(AccessChange what, const Part& part = {}) const;

    virtual HCURSOR cursor(Point) { return nullptr; }
    virtual std::wstring tooltip(Point) { return {}; }
    // The window has another scale or another theme, or text comes out at another size: whatever
    // was made or measured for the way it looked before is given up.
    virtual void onAppearanceChanged() {}
    // The overlay this widget is in was closed, or the widget was replaced by another one. It is no
    // longer part of the window but still alive: it may be its own code that did it (see
    // Window::DispatchScope).
    virtual void onRemoved() {}
    // An overlay that does not outlive the moment it was opened in (a menu): it closes when the
    // window is left for another one, and with the overlay it was opened from.
    virtual bool transient() const { return false; }

    void broadcastAppearanceChanged();
    void prepareFrame();   // beforeFrame() for this widget and everything visible in it

protected:
    void paintChildren(Canvas& c);
    std::vector<std::unique_ptr<Widget>> children_;

private:
    friend class Window;
    void broadcastRemoved();

    bool visible_ = true, enabled_ = true;
    Widget* parent_ = nullptr;
    Window* window_ = nullptr;   // set on the root widget and on overlays, for as long as they are in a window
    Watch* watches_ = nullptr;
};

// The box that menus, dialogs and messages float in: a soft shadow, a rounded card and its outline.
struct PopupLook {
    float radius = 6;
    Color fill, border;
    float shadow = 0.25f;                     // opacity
    float shadowDrop = 2, shadowSpread = 0;   // how far down it falls, and how much wider than the box it is
};
void drawPopupBox(Canvas& c, const Rect& r, const PopupLook& look);

}   // namespace ui

#include "ui/widget_menu.h"
#include "ui/widget_window.h"
