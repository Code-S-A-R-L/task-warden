// Tells other programs what is in a window that draws itself, through UI Automation: for screen readers,
// speech input, magnifiers that follow the keyboard, and tests.
//
// How it hangs together: Windows sends the window WM_GETOBJECT when such a program wants to know. That
// is when the one object of this class is made, and not before. It hands out elements
// (ui/access_element.h), which are COM objects with a number in them. What an element is asked comes
// back here, on the window's thread (ui/access_link.h), and is answered from the widgets as they are at
// that moment (ui/access_info.h). Nothing is copied or kept up to date, so nothing can be out of date.
//
// uiautomationcore.dll is not needed for anything else. Where it cannot be loaded the window tells
// nobody anything, and works as ever. Nothing here depends on how the window is drawn: it is the same in
// safe graphics.
#pragma once

#include "ui/access_link.h"
#include "ui/widget_window.h"

namespace ui {

// Everything an element is asked about itself, at one moment.
struct AccessState {
    PartInfo info;
    double left = 0, top = 0, width = 0, height = 0;   // on the screen, pixels
    bool hasKeyboard = false;
    HWND native = nullptr;   // a control of Windows that this stands for as well (a text box)
};

class Accessibility {
public:
    // Can UI Automation be had on this Windows? (The first question loads it.)
    static bool available();
    // WM_GETOBJECT asks for several things, for older interfaces too: is it this one?
    static bool isAskedFor(LPARAM what);

    explicit Accessibility(Window& window);
    ~Accessibility();
    Accessibility(const Accessibility&) = delete;
    Accessibility& operator=(const Accessibility&) = delete;

    // ---- by the window. Every one of these is for its thread.
    LRESULT answer(WPARAM wp, LPARAM lp);        // to WM_GETOBJECT
    void runCalls() { link_->runWaiting(); }     // to WM_APP_ACCESS
    void widgetGone(const Widget* w) noexcept;   // it, and all that lies in it
    void windowGone() noexcept;
    // Something has changed, or is to be said. It is remembered, and told when everything that belongs to
    // it is through (tellChanges): whoever is told then asks, and is to find things in order. Without
    // anybody listening nothing is remembered either.
    void changed(const Widget& w, const Part& part, AccessChange what) noexcept;
    void announce(const std::wstring& text, bool error) noexcept;
    void tellChanges() noexcept;

    // ---- by the elements, through the link
    enum class Way : u8 { Parent, Next, Previous, First, Last };
    using Found = std::optional<AccessTarget>;   // nothing: there is none
    HRESULT state(const AccessTarget& t, AccessState& out);
    Found go(const AccessTarget& from, Way way);
    Found under(double screenX, double screenY);
    Found keyboardAt();              // where the keyboard is; nothing: on nothing in particular
    Found standsFor(HWND control);   // the text box behind a control of Windows
    Found cellAt(const AccessTarget& table, int row, int column);
    std::vector<AccessTarget> selected(const AccessTarget& of);
    std::vector<AccessTarget> headingsOf(const AccessTarget& t);
    HRESULT act(const AccessTarget& t, PartAction what);
    HRESULT setValue(const AccessTarget& t, const std::wstring& text);

private:
    struct Change {
        AccessTarget target;
        AccessChange what;
        Role role;   // of what it happened to, which may have gone by now
        bool operator==(const Change&) const = default;
    };
    struct Notice {
        std::wstring text;
        bool error;
    };

    u32 numberOf(const Widget* w);
    AccessTarget target(const Widget* w, const Part& part = {}) { return AccessTarget{numberOf(w), part}; }
    Widget* find(u32 number) const;   // null: it has gone
    // the widgets told of as lying in this one; null: in the window
    std::vector<Widget*> toldIn(const Widget* w) const;
    Found childOf(Widget& w, const Part& part, bool last);
    Found beside(Widget& w, const Part& part, int step);
    Found besideWidget(Widget& w, int step);
    Found hit(Widget& w, Point p);
    bool windowHasKeyboard() const;
    void perform(const AccessTarget& t, PartAction what);

    void disconnectGone();
    void tellChange(const Change& c);
    void tellKeyboard();
    void tellNotice(const Notice& n);

    Window& window_;
    const std::shared_ptr<AccessLink> link_;
    bool gone_ = false;   // the native window is
    bool telling_ = false;

    // The numbers of the widgets anybody has been told of.
    u32 lastNumber_ = 0;
    std::unordered_map<const Widget*, u32> numbers_;
    std::unordered_map<u32, Widget*> widgets_;
    // of widgets that have gone: their elements are to be let go
    std::vector<u32> goneNumbers_;

    std::vector<Change> changes_;
    std::vector<Notice> notices_;
    Found toldKeyboardAt_;   // where the keyboard was when somebody was last told
};

}   // namespace ui
