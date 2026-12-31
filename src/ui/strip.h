// A small borderless window that floats above other windows and never takes the keyboard focus.
// The taskbar readout and the overlay on full-screen programs are each one of these.
//
// It is an ordinary top-level window of this program, shown by the window manager like any other:
// nothing is injected into, attached to or drawn inside another program. What it draws comes from
// the same Canvas the main window uses, laid over the screen with per-pixel opacity.
#pragma once

#include "ui/canvas.h"

namespace ui {

class StripWindow {
public:
    enum class Look : u8 {
        Ink,     // only what is drawn shows; everywhere else the background shows through. Draw light
                 // on black: how bright a pixel is drawn is how opaque it is.
        Panel,   // the whole rectangle shows, at one opacity
    };
    struct Params {
        Look look = Look::Ink;
        bool clickThrough = false;   // the mouse goes to whatever is underneath
        u8 opacity = 235;            // Panel: 0..255
        // not shown anywhere; names the window for tools that list windows (screen readers, Spy++)
        std::wstring title;
        Theme panelTheme = Theme::darkTheme();   // Panel: what it is drawn in (Ink: always inkTheme())
    };

    // `graphics`: what it draws with and has in common with others (ui/canvas_context.h). It has to last
    // longer than this.
    explicit StripWindow(RenderContext& graphics) : graphics_(graphics), canvas_(Canvas::Use::Picture, graphics) {}
    ~StripWindow();
    StripWindow(const StripWindow&) = delete;
    StripWindow& operator=(const StripWindow&) = delete;
    RenderContext& graphics() const { return graphics_; }

    bool create(const Params& p);   // false: Windows could not provide the window (it is then simply not shown)
    void destroy();
    HWND hwnd() const { return hwnd_; }
    bool visible() const { return shown_; }
    RECT rect() const { return rect_; }   // where it was last shown, screen pixels

    // Draws a picture of w x h pixels through `paint` and shows it at x, y (screen pixels) without
    // activating the window. `darkInk` (Ink look): what is drawn shows dark instead of light, for a
    // light background: white as black, a colour as its own dark shade. False: it could not be shown,
    // and the window is hidden - it never goes on showing old figures.
    bool show(int x, int y, int w, int h, float scale, bool darkInk, const std::function<void(Canvas&)>& paint);
    void hide();
    // A canvas at that scale for measuring text with, before the size of a picture is known. It
    // measures whether or not there is a surface to draw on yet.
    Canvas& measure(float scale);
    // Keeps the window just in front of `other` when that has come to lie in front of it (the
    // taskbar does whenever it is clicked) - and no further forward than that, so that menus and
    // flyouts which belong in front of both stay there.
    void keepInFrontOf(HWND other);

    // A click: button pressed and released on this window.
    std::function<void(bool rightButton, POINT screen)> onClick;

    static Theme inkTheme();   // black plane, light inks: what an Ink picture is drawn with
    // One pixel of an Ink picture as Windows lays it over the screen: its opacity, with the colour already
    // multiplied by it. `least`: the opacity of a pixel nothing was drawn on.
    static u32 inkPixel(u32 drawn, bool darkInk, u32 least);
    const Canvas& canvas() const { return canvas_; }   // holds the last picture

    LRESULT windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);   // called by Windows, see strip_native_window.h

private:
    bool draw(int x, int y, int w, int h, float scale, bool darkInk, const std::function<void(Canvas&)>& paint);
    void compose(const u32* frame, size_t count, bool darkInk);
    void released(UINT button, POINT at);

    RenderContext& graphics_;
    HWND hwnd_ = nullptr;
    Look look_ = Look::Ink;
    bool clickThrough_ = false;
    u8 opacity_ = 255;
    Canvas canvas_;
    Theme theme_ = inkTheme();
    DibSurface layer_;   // the picture in the form Windows lays over the screen
    int layerW_ = 0, layerH_ = 0;
    bool shown_ = false;
    // the button that went down here and is not up yet: WM_LBUTTONDOWN or WM_RBUTTONDOWN
    UINT pressed_ = 0;
    RECT rect_{};
};

}   // namespace ui
