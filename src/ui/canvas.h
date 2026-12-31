// Drawing surface for the Task Warden UI toolkit. Draws in DIPs.
//
// Everything is drawn into a plain 32-bit pixel buffer and copied to the window from there, so the
// UI needs no graphics component beyond GDI:
//   - shapes (rectangles, rounded rectangles, graphs, circles) are drawn by our own anti-aliasing
//     rasterizer (canvas_raster.h);
//   - text is drawn by GDI, with the system's fonts, straight into the same buffer.
// "Safe graphics" does without most of that: when GDI cannot provide a font or a bitmap (its handles
// are used up), or when asked to, text comes from a built-in bitmap font, symbols are drawn by hand
// and the buffer is plain memory. What is left of GDI then is the window's own device context, which
// takes the finished pixels.
//
// This class is the front. Behind it: canvas_presenter.h (from the buffer to the window),
// canvas_builtin_text.h, canvas_fallback_icons.h, canvas_images.h, canvas_fonts.h, and
// canvas_context.h for what all canvases share.
#pragma once

#include <cmath>
#include <string_view>
#include <vector>

#include "core/common.h"
#include "ui/base.h"
#include "ui/canvas_capabilities.h"
#include "ui/canvas_fonts.h"
#include "ui/canvas_gdi.h"
#include "ui/canvas_images.h"
#include "ui/canvas_presenter.h"
#include "ui/canvas_raster.h"
#include "ui/canvas_width_cache.h"

namespace ui {

class RenderContext;
struct TextCell;

class Canvas {
public:
    // What it draws for. When GDI fails a window's canvas, the whole user interface follows (see
    // canvas_context.h); the picture of a strip or a screenshot falls back by itself. A canvas is a
    // window's until attachBitmap() makes it a picture's.
    enum class Use : u8 { Window, Picture };

    // `context` has to last longer than the canvas.
    Canvas(Use use, RenderContext& context);
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // Bind to a window or to an offscreen buffer (screenshots, strips). False: there is no buffer.
    // Binding again at the same size keeps the offscreen buffer and only follows the scale.
    bool attachWindow(HWND hwnd, float scale);
    bool attachBitmap(int pxWidth, int pxHeight, float scale);
    void resize(int pxWidth, int pxHeight);
    void setScale(float scale);
    // Text smoothed in shades of grey instead of ClearType's coloured sub-pixels: what a picture
    // needs that will be laid over an unknown background (see ui/strip.h). Set before drawing.
    void setGreyscaleText(bool on);
    void discard();
    bool valid() const { return pixels_ != nullptr; }
    bool offscreen() const { return hwnd_ == nullptr; }
    // An offscreen buffer that is drawn as the window's own frame is, to be compared with it: where a
    // control of Windows covers part of the window, that part is left to it here as well. (A picture
    // shows the text instead: a control is not part of a picture.)
    void standInForWindow() { twin_ = true; }
    bool leavesControlsOut() const { return hwnd_ != nullptr || twin_; }
    // The last frame drawn (0x00RRGGBB, frameWidth() pixels per row), for comparing with what the
    // screen really shows.
    const u32* frame() const { return pixels_; }
    int frameWidth() const { return w_; }
    int frameHeight() const { return h_; }

    // Decides how the next frame is drawn: with GDI or without, and, once GDI has failed this
    // canvas, whether it is time to see if it is back. Call it between two frames, before anything
    // is measured for the next one, so that what is measured and what is drawn agree. begin() does
    // it as well, for those who measure nothing. Nothing else ever goes back to GDI.
    void settle();
    void begin(const Theme& theme);   // keeps a copy of the theme
    bool end();                       // copies what changed since the last frame to the window

    // The window may no longer hold what we last copied to it (Windows asked for a repaint, it was
    // resized, shown, moved to another display): the next frame is copied whole.
    void damageAll() { presenter_.damageAll(); }
    // How much of the last frame had to be copied to the window (pixels), how much Windows could
    // move inside the window instead, and how many pixels there are.
    u64 presentedPixels() const { return presenter_.copiedPixels(); }
    u64 movedPixels() const { return presenter_.movedPixels(); }
    u64 framePixels() const { return (u64)w_ * (u64)h_; }

    // A widget tells, while painting, that everything inside `area` is what it drew last frame moved
    // down by dyPx pixels (negative: up) - a scrolled list. The window then has those pixels already:
    // Windows is asked to move them, and only what is new is copied. The claim is checked against
    // the frame, so a wrong one costs nothing but the saving. claimScrolledPx: area in pixels.
    void claimScrolled(const Rect& area, int dyPx);
    void claimScrolledPx(int left, int top, int right, int bottom, int dyPx);

    const Theme& theme() const { return theme_; }   // of the last begin()
    float scale() const { return scale_; }
    float snap(float v) const { return std::floor(v * scale_ + 0.5f) / scale_; }
    // Where a box of height `h` begins that stands in the middle between `top` and `top + span`, a whole
    // number of pixels below `top`. That distance is rounded by itself: rounding the sum would let half a
    // pixel (a row of 39 pixels around a picture of 24) fall up at one place on the screen and down at the
    // next, and a row that is moved inside the frame would not be the row that is drawn there afresh.
    float centred(float top, float span, float h) const {
        return top + std::floor((span - h) / 2 * scale_ + 0.5f) / scale_;
    }
    float onePx() const { return 1.f / scale_; }

    // Shapes
    void fill(const Rect& r, Color c);
    void fillRound(const Rect& r, float radius, Color c);
    void stroke(const Rect& r, Color c, float width = 1.f);
    void strokeRound(const Rect& r, float radius, Color c, float width = 1.f);
    void hline(float x1, float x2, float y, Color c);   // crisp 1 physical pixel
    void vline(float x, float y1, float y2, Color c);
    void circle(Point center, float radius, Color c);
    // Points that are not numbers are left out.
    void polyline(const Point* pts, int n, Color c, float width = 2.f);
    void polygon(const Point* pts, int n, Color c);   // filled, closed
    // An empty list to put the points of a path together in. The canvas keeps its memory from one
    // frame to the next. Good until the next call.
    std::vector<Point>& pathScratch();

    // Text. What cannot be shown as it is (control characters, characters that turn the reading
    // order around or are invisible) is replaced, in measuring as in drawing: see
    // canvas_text_units.h, which also sets how much of a very long text is looked at.
    void text(std::wstring_view s, const Rect& r, Color c, Font f = Font::Body, Align a = Align::Left,
              VAlign v = VAlign::Center, bool ellipsis = true);
    void textWrapped(std::wstring_view s, const Rect& r, Color c, Font f = Font::Body, Align a = Align::Left);
    float textWidth(std::wstring_view s, Font f = Font::Body);
    float textHeightWrapped(std::wstring_view s, float width, Font f = Font::Body);
    // The height set aside for one line of text, the same whichever font is really in use: a constant
    // of the layout, not a measurement. text() centres taller letters in it.
    static float nominalLineHeight(Font f);
    void glyph(wchar_t icon, const Rect& r, Color c, Font f = Font::Icon);   // centered icon glyph

    // Images
    void image(int imageId, const Rect& r, float opacity = 1.f);

    // Clipping. Every pushClip() needs its popClip() before the frame ends; frames in which that went
    // wrong are counted.
    void pushClip(const Rect& r);
    void popClip();
    u32 clipFaults() const { return clipFaults_; }

    // A frame that starts from the one drawn last time instead of from nothing, for a frame in
    // which only a list moved: begin with beginKeep() (false: there is no such frame to start from),
    // move the list's rows with moveRows() and draw only what that uncovered. Pixel coordinates;
    // toPx() is the rounding every drawing call uses.
    bool beginKeep(const Theme& theme);
    // moves those rows down by dy (negative: up); the uncovered rows keep their old pixels
    void moveRows(int left, int top, int right, int bottom, int dy);
    int toPx(float dip) const { return raster::iround(dip * scale_); }

    // Where the last frame's time went (seconds): drawing text, and copying the frame to the window.
    double textSeconds() const { return textSeconds_; }
    double presentSeconds() const { return presentSeconds_; }

private:
    struct FontSlot {
        GdiObject<HFONT> font;
        int height = 0;     // line height in pixels
        int ellipsis = 0;   // width of the ellipsis
        bool tried = false;
    };
    // Where text goes: the rectangle in pixels, and the part of it that can be seen.
    struct TextArea {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        raster::Clip clip;
        int width() const { return std::max(1, raster::iround(x1 - x0)); }
        int left(Align a, int textWidth) const;
        int top(VAlign v, int textHeight) const;
    };

    // The surface, and the choice between the two ways of drawing.
    bool usesGdi() const;
    bool gdiRetryDue() const;
    bool gdiIsBack();
    void loseGdi();
    void gdiCallFailed();
    void countLoss(bool lost);
    bool createSurface(int w, int h);
    bool createGdiSurface(int w, int h);
    bool createPlainSurface(int w, int h);
    void adopt(u32* pixels, int w, int h);
    void releaseSurface();
    void releaseFonts();
    void startFrame(const Theme& theme);
    raster::Target target() const { return {pixels_, w_, clip_}; }
    int scaledPath(const Point* pts, int n);

    // Text (canvas_text.cpp)
    HDC textDc();
    bool selectFont(Font f);   // false -> use the built-in font, or the drawn symbols
    void makeFont(FontSlot& slot, Font f);
    TextArea textArea(const Rect& r) const;
    TextCell cellOf(Font f) const;
    bool fitLine(std::wstring_view& s, int room, bool ellipsis, int ellipsisWidth, int& width);
    bool gdiLine(std::wstring_view s, const TextArea& area, Color c, Font f, Align a, VAlign v, bool ellipsis);
    bool gdiWrapped(std::wstring_view s, const TextArea& area, Color c, Align a);
    void builtinLine(std::wstring_view s, const TextArea& area, Color c, Font f, Align a, VAlign v, bool ellipsis);
    void builtinWrapped(std::wstring_view s, const TextArea& area, Color c, Font f, Align a);
    void drawnSymbol(wchar_t icon, const Rect& r, Color c, Font f);
    void setInk(Color c);
    void keepUnder(const raster::Clip& area);
    void fadeToUnder(const raster::Clip& area, u32 a256);

    RenderContext& context_;
    Use use_ = Use::Window;

    // surface
    HWND hwnd_ = nullptr;
    bool twin_ = false;        // see standInForWindow
    DibSurface dib_;           // the pixels, when GDI provides them
    std::vector<u32> plain_;   // the pixels, when it does not
    u32* pixels_ = nullptr;    // whichever of the two
    int w_ = 0, h_ = 0;
    raster::Clip clip_;
    std::vector<raster::Clip> clipStack_;
    u32 clipFaults_ = 0;
    float scale_ = 1.f;
    Theme theme_;
    bool haveFrame_ = false;   // the surface holds a finished frame (see beginKeep)

    // how GDI is doing
    bool gdiLost_ = false;       // it failed this canvas; drawn without it until it is tried again
    bool lossCounted_ = false;   // ... and the context has been told
    double gdiRetryAt_ = 0, gdiRetryAfter_ = 0;
    int gdiFailures_ = 0;   // single calls that failed in this frame

    // text
    MemoryDc measureDc_;   // for measuring before there is a surface
    FontSlot fonts_[(int)Font::Count];
    HFONT currentFont_ = nullptr;   // selected into textDc()
    COLORREF currentInk_ = CLR_INVALID;
    bool greyscaleText_ = false;
    u32 seenGeneration_ = 0;
    WidthCache widths_;
    double textSeconds_ = 0, presentSeconds_ = 0;

    // memory reused from frame to frame
    raster::Rasterizer rasterizer_;
    std::vector<Point> path_, scaledPath_;
    std::vector<int> charEnds_;
    std::vector<std::wstring_view> lines_;
    std::vector<u32> under_;
    std::wstring scratch_;

    Presenter presenter_;
};

}   // namespace ui
