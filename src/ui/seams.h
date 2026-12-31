// The places in src/ui where a program made for tests puts something of its own in the place of the real
// thing, or looks at what comes of it: all of them, in one object. The windows of a program share one
// (RenderContext::seam), which is handed to the RenderContext when that is made.
//
// What is written here is the real thing. The program that is handed out has nothing else: whatever
// overrides these functions is in src/hooks, which is not linked into it.
#pragma once

#include <span>

#include "ui/base.h"
#include "ui/canvas_capabilities.h"

namespace ui {

class Window;
struct MenuItem;   // ui/widget_menu.h

class Seam {
public:
    // ---- what Windows provides
    // False: it is not even asked for this, as if it had refused.
    virtual bool provides(Facility) const { return true; }
    // The scale a window is drawn in, given that of its monitor and of the text size the user has chosen.
    virtual float scaleFor(float asked) const { return asked; }

    // ---- how a frame gets into the window (ui/canvas_presenter.h)
    virtual int checksumRun() const { return 64; }       // pixels for each checksum: an even number from 16 to 1024
    virtual bool copiesWhole() const { return false; }   // instead of only what has changed
    // Windows moves the pixels of a scrolled list, which are not copied again then.
    virtual bool movesPixels() const { return true; }
    // Every frame is brought to the window, also one like the last, and shown() or notShown() hears of it.
    virtual bool watchesFrames() const { return false; }
    // The window shows this frame now: w * h pixels, row after row. `window`: its device context.
    virtual void shown(HDC /*window*/, const u32* /*pixels*/, int /*w*/, int /*h*/) {}
    virtual void notShown() {}   // it could not take it (minimized, hidden, resized meanwhile)

    // ---- frames in which only a list moved (Window::renderQuiet)
    virtual bool drawsInPlace() const { return true; }   // they are made by moving the list's rows in the last frame
    virtual void drawnInPlace(Window&) {}                // one has been made that way, and is in the window's canvas

    // ---- menus: the part of the window manager that takes the screen, and waits for the user
    // Shows a menu of Windows for `owner`, which has to be the foreground window for it. The place in
    // `items`, counted from 1, of the one that was chosen; 0: none was. `root`: what the menu was made from.
    virtual UINT trackMenu(HMENU menu, UINT flags, POINT screen, HWND owner, const MenuItem& root,
                           std::span<const MenuItem* const> items);
    // Windows has no menu to give, and the window is about to draw this one itself. False: it is not to.
    virtual bool opensDrawnMenu(const MenuItem& /*root*/) { return true; }

    static Seam& none();   // an object with nothing in the place of anything

protected:
    ~Seam() = default;
};

}   // namespace ui
