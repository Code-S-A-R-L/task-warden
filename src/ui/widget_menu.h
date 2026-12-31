// Popup menus: described once as a tree of items, shown by Windows (themed), or drawn by ourselves
// inside the window when Windows cannot provide one.
#pragma once

#include <list>

#include "ui/widget.h"

namespace ui {

struct MenuItem {
    // Plain text: an ampersand is shown as one. What follows the first tab is the key that does the
    // same ("Copy\tCtrl+C") and is shown at the right.
    std::wstring text;
    std::function<void()> action;
    bool enabled = true;
    bool checked = false;
    bool radio = false;
    bool separator = false;
    bool isDefault = false;
    std::wstring id;           // what a program can call it by: it stays when the text changes (see Widget::scriptId)
    std::list<MenuItem> sub;   // a list: what add() returned stays valid while further items are added

    MenuItem& add(std::wstring t, std::function<void()> a = {});
    MenuItem& check(bool c) {
        checked = c;
        return *this;
    }
    MenuItem& radioCheck(bool c) {
        checked = c;
        radio = true;
        return *this;
    }
    MenuItem& enable(bool e) {
        enabled = e;
        return *this;
    }
    MenuItem& makeDefault() {
        isDefault = true;
        return *this;
    }
    MenuItem& named(std::wstring i) {
        id = std::move(i);
        return *this;
    }
    void sep();
};

class Menu {
public:
    MenuItem root;
    MenuItem& add(std::wstring text, std::function<void()> action = {}) {
        return root.add(std::move(text), std::move(action));
    }
    void sep() { root.sep(); }
    bool empty() const { return root.sub.empty(); }
    // Shows the menu at a client-space point (DIPs) and runs the chosen action.
    //
    // While a menu is open the program goes on: samples arrive, lists are rebuilt. An action must
    // not hold on to a row's index or to a pointer into a list; it keeps the row's key.
    void popup(Window& w, Point clientPos, bool alignRight = false);
    // The same at a point on the screen, for a window of this thread that is not a ui::Window (the
    // taskbar readout): the menu opens upwards from the point. `owner` is made the foreground
    // window while the menu is open, as Windows requires of a menu's owner; if it still is when the
    // menu has closed, the window that was in front before is put back. `graphics`: what that window is
    // drawn with. False: Windows could not show a menu.
    bool popupAtScreen(const RenderContext& graphics, HWND owner, POINT screen);
};

}   // namespace ui
