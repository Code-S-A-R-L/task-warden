#include "ui/canvas.h"

#include <intrin.h>

#include "ui/canvas_context.h"

namespace ui {

using raster::iround;
using raster::toA256;
using raster::toRgb;

namespace {

// GDI is tried again this many seconds after it failed; twice as long after every further failure.
constexpr double kFirstRetry = 5, kLongestRetry = 120;
// Drawing calls that may fail in one frame before GDI counts as lost. A single one can be the fault
// of the text (a font linked to a damaged file); a frame full of them is the system's.
constexpr int kFailuresTolerated = 8;
constexpr int kMaxSide = 32767;   // pixels: what a window can measure at most

// Display scales run from 1 to 5. Anything else is a mistake somewhere and must not become a
// division by zero here.
float usableScale(float scale) {
    return scale > 0 ? std::clamp(scale, 0.25f, 8.f) : 1.f;
}

}   // namespace

// ================================================================ life and binding
Canvas::Canvas(Use use, RenderContext& context)
    : context_(context), use_(use), gdiRetryAfter_(kFirstRetry), presenter_(context) {}

Canvas::~Canvas() {
    releaseFonts();
    releaseSurface();
    countLoss(false);
}

bool Canvas::attachWindow(HWND hwnd, float scale) {
    hwnd_ = hwnd;
    use_ = Use::Window;
    countLoss(gdiLost_);
    setScale(scale);
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) {
        releaseSurface();
        return false;
    }
    return createSurface(rc.right, rc.bottom);
}

bool Canvas::attachBitmap(int w, int h, float scale) {
    const bool wasWindow = hwnd_ != nullptr;
    hwnd_ = nullptr;
    countLoss(false);   // (counted for a window, which it no longer draws)
    use_ = Use::Picture;
    setScale(scale);
    if (pixels_ && !wasWindow && w == w_ && h == h_) return true;
    return createSurface(w, h);
}

void Canvas::resize(int w, int h) {
    if (!pixels_ || !hwnd_) return;
    if (std::max(1, w) != w_ || std::max(1, h) != h_) createSurface(w, h);
}

// The one place the scale changes: fonts and measured widths belong to it.
void Canvas::setScale(float scale) {
    scale = usableScale(scale);
    if (scale == scale_) return;
    scale_ = scale;
    releaseFonts();
}

void Canvas::setGreyscaleText(bool on) {
    if (on == greyscaleText_) return;
    greyscaleText_ = on;
    releaseFonts();   // made again, with the other smoothing, when next used
}

void Canvas::discard() {
    releaseFonts();
    releaseSurface();
    measureDc_.reset();
}

// ================================================================ with GDI or without
bool Canvas::usesGdi() const {
    return !gdiLost_ && !context_.safeRequested();
}

bool Canvas::gdiRetryDue() const {
    return gdiLost_ && !context_.safeRequested() && tw::monotonicSeconds() >= gdiRetryAt_;
}

// GDI could not give this canvas what it needs. The rest of the frame is drawn without it, on the
// surface there is; the surface itself follows when the next frame begins, and so does another try.
void Canvas::loseGdi() {
    if (gdiLost_) return;
    gdiLost_ = true;
    gdiRetryAt_ = tw::monotonicSeconds() + gdiRetryAfter_;
    gdiRetryAfter_ = std::min(gdiRetryAfter_ * 2, kLongestRetry);
    releaseFonts();
    measureDc_.reset();
    countLoss(true);
}

void Canvas::gdiCallFailed() {
    if (++gdiFailures_ > kFailuresTolerated) loseGdi();
}

// Tells the context, which decides what else has to follow (see canvas_context.h).
void Canvas::countLoss(bool lost) {
    if (use_ != Use::Window) lost = false;
    if (lost == lossCounted_) return;
    lossCounted_ = lost;
    if (lost)
        context_.windowLostGdi();
    else
        context_.windowRegainedGdi();
}

// Does GDI provide everything a frame is drawn with? Every font is asked for, and the surface last,
// while the one in plain memory is still there: when the answer is no, nothing has been given up,
// and no frame is begun with GDI that would have to be finished without it.
bool Canvas::gdiIsBack() {
    for (int i = 0; i < (int)Font::Count; ++i) {
        const Font f = (Font)i;
        // (no icon font is installed: symbols are drawn by hand)
        if (!selectFont(f) && (gdiLost_ || specOf(f).family != FontFamily::Icons)) return false;
    }
    return createGdiSurface(w_, h_);
}

// The mode can have been switched from outside, GDI can have failed in the last frame, and once it
// has it is time, some while later, to see whether it is back.
void Canvas::settle() {
    if (!pixels_) return;
    gdiFailures_ = 0;
    if (gdiRetryDue()) {
        gdiLost_ = false;
        releaseFonts();   // the widths kept so far are those of the built-in font
        if (gdiIsBack())
            countLoss(false);
        else
            loseGdi();
    } else if (usesGdi() && !dib_ && !createGdiSurface(w_, h_)) {
        loseGdi();
    }
    if (!usesGdi() && dib_) {
        const int w = w_, h = h_;
        releaseSurface();
        createPlainSurface(w, h);
    }
}

// ================================================================ surface
bool Canvas::createSurface(int w, int h) {
    releaseSurface();   // first: there is never more than one frame buffer
    w = std::clamp(w, 1, kMaxSide);
    h = std::clamp(h, 1, kMaxSide);
    if (usesGdi()) {
        if (createGdiSurface(w, h)) return true;
        loseGdi();
    }
    return createPlainSurface(w, h);
}

// The surface there was is given up only when the new one is complete.
bool Canvas::createGdiSurface(int w, int h) {
    GdiSetBatchLimit(1);   // we write pixels ourselves between GDI calls: GDI must not defer its drawing
    DibSurface fresh;
    if (!context_.seam().provides(Facility::Gdi) || !fresh.create(w, h)) return false;
    SetBkMode(fresh.dc(), TRANSPARENT);
    SetTextAlign(fresh.dc(), TA_LEFT | TA_TOP | TA_NOUPDATECP);
    releaseSurface();
    dib_ = std::move(fresh);
    adopt(dib_.pixels(), w, h);
    return true;
}

// Plain memory: text is then drawn with the built-in font. False: not even that can be had.
bool Canvas::createPlainSurface(int w, int h) {
    try {
        plain_.assign((size_t)w * (size_t)h, 0u);
    } catch (const std::bad_alloc&) {
        return false;
    }
    adopt(plain_.data(), w, h);
    return true;
}

void Canvas::adopt(u32* pixels, int w, int h) {
    pixels_ = pixels;
    w_ = w;
    h_ = h;
    clip_ = raster::Clip{0, 0, w, h};
}

void Canvas::releaseSurface() {
    dib_.reset();
    plain_ = std::vector<u32>();
    currentFont_ = nullptr;
    currentInk_ = CLR_INVALID;
    pixels_ = nullptr;
    w_ = h_ = 0;
    clip_ = raster::Clip{};
    presenter_.damageAll();   // a new surface: whatever the window shows was not drawn from it
    haveFrame_ = false;       // ... and it holds no frame to start the next one from
}

// ================================================================ frames
void Canvas::startFrame(const Theme& theme) {
    theme_ = theme;
    clipStack_.clear();
    clip_ = raster::Clip{0, 0, w_, h_};
    presenter_.forgetClaim();
    textSeconds_ = presentSeconds_ = 0;
}

void Canvas::begin(const Theme& theme) {
    settle();
    startFrame(theme);
    if (pixels_) __stosd(reinterpret_cast<unsigned long*>(pixels_), toRgb(theme.plane), (size_t)w_ * (size_t)h_);
}

// A frame that starts from the last one. Only when there is one: the surface is the one that frame
// was drawn on, and the way of drawing has not changed since nor is about to.
bool Canvas::beginKeep(const Theme& theme) {
    if (!pixels_ || !haveFrame_ || usesGdi() != (bool)dib_ || gdiRetryDue()) return false;
    gdiFailures_ = 0;
    startFrame(theme);
    return true;
}

bool Canvas::end() {
    if (!pixels_) return false;
    if (!clipStack_.empty()) ++clipFaults_;   // a pushClip() without its popClip(): everything after it was cut off
    haveFrame_ = true;
    if (!hwnd_) return true;
    presenter_.present(hwnd_, Presenter::Frame{pixels_, w_, h_, dib_.dc(), scale_});
    presentSeconds_ = presenter_.seconds();
    return true;
}

void Canvas::claimScrolled(const Rect& area, int dyPx) {
    claimScrolledPx(iround(area.x * scale_), iround(area.y * scale_), iround(area.r() * scale_),
                    iround(area.b() * scale_), dyPx);
}

void Canvas::claimScrolledPx(int left, int top, int right, int bottom, int dyPx) {
    if (hwnd_) presenter_.claimScrolled(left, top, right, bottom, dyPx);
}

void Canvas::moveRows(int left, int top, int right, int bottom, int dy) {
    left = std::clamp(left, 0, w_);
    right = std::clamp(right, 0, w_);
    top = std::clamp(top, 0, h_);
    bottom = std::clamp(bottom, 0, h_);
    if (!pixels_ || dy == 0 || left >= right || top >= bottom || dy >= bottom - top || dy <= top - bottom) return;
    const size_t bytes = (size_t)(right - left) * sizeof(u32);
    auto row = [&](int y) {
        return pixels_ + (size_t)y * w_ + left;
    };
    if (dy > 0) {
        for (int y = bottom - 1; y >= top + dy; --y)
            memcpy(row(y), row(y - dy), bytes);
    } else {
        for (int y = top; y < bottom + dy; ++y)
            memcpy(row(y), row(y - dy), bytes);
    }
}

// ================================================================ shapes (DIPs)
void Canvas::fill(const Rect& r, Color c) {
    if (r.empty()) return;
    raster::rect(target(), r.x * scale_, r.y * scale_, r.r() * scale_, r.b() * scale_, toRgb(c), toA256(c.a));
}

void Canvas::fillRound(const Rect& r, float radius, Color c) {
    if (r.empty()) return;
    if (!(radius > 0.01f)) {
        fill(r, c);
        return;
    }
    raster::roundRect(target(), r.x * scale_, r.y * scale_, r.r() * scale_, r.b() * scale_, radius * scale_, -1.f,
                      toRgb(c), toA256(c.a));
}

void Canvas::stroke(const Rect& r, Color c, float width) {
    if (r.empty() || !(width > 0)) return;
    const float s = scale_, w = width * s;
    const float x0 = r.x * s, y0 = r.y * s, x1 = r.r() * s, y1 = r.b() * s;
    const u32 rgb = toRgb(c), a = toA256(c.a);
    const raster::Target to = target();
    if (x1 - x0 <= 2 * w || y1 - y0 <= 2 * w) {
        raster::rect(to, x0, y0, x1, y1, rgb, a);
        return;
    }
    raster::rect(to, x0, y0, x1, y0 + w, rgb, a);
    raster::rect(to, x0, y1 - w, x1, y1, rgb, a);
    raster::rect(to, x0, y0 + w, x0 + w, y1 - w, rgb, a);
    raster::rect(to, x1 - w, y0 + w, x1, y1 - w, rgb, a);
}

void Canvas::strokeRound(const Rect& r, float radius, Color c, float width) {
    if (r.empty() || !(width > 0)) return;
    const float s = scale_, h = width * s / 2;
    raster::roundRect(target(), r.x * s + h, r.y * s + h, r.r() * s - h, r.b() * s - h, radius * s, h, toRgb(c),
                      toA256(c.a));
}

void Canvas::hline(float x1, float x2, float y, Color c) {
    const float sy = std::floor(y * scale_ + 0.5f);
    raster::rect(target(), x1 * scale_, sy, x2 * scale_, sy + 1.f, toRgb(c), toA256(c.a));
}

void Canvas::vline(float x, float y1, float y2, Color c) {
    const float sx = std::floor(x * scale_ + 0.5f);
    raster::rect(target(), sx, y1 * scale_, sx + 1.f, y2 * scale_, toRgb(c), toA256(c.a));
}

void Canvas::circle(Point center, float radius, Color c) {
    raster::disc(target(), center.x * scale_, center.y * scale_, radius * scale_, -1.f, 0, raster::kTau, toRgb(c),
                 toA256(c.a));
}

// The path in pixels, in scaledPath_: without the points that are not numbers, and with none
// further away than the rasterizer's arithmetic can follow. Returns how many points are left.
int Canvas::scaledPath(const Point* pts, int n) {
    auto pixel = [this](float v) {
        return std::clamp(v * scale_, -raster::kFar, raster::kFar);
    };
    scaledPath_.clear();
    for (int i = 0; i < n; ++i)
        if (!std::isnan(pts[i].x) && !std::isnan(pts[i].y)) scaledPath_.push_back({pixel(pts[i].x), pixel(pts[i].y)});
    return (int)scaledPath_.size();
}

void Canvas::polyline(const Point* pts, int n, Color c, float width) {
    if (const int left = scaledPath(pts, n); left >= 2)
        rasterizer_.polyline(target(), scaledPath_.data(), left, width * scale_ / 2, toRgb(c), toA256(c.a));
}

void Canvas::polygon(const Point* pts, int n, Color c) {
    if (const int left = scaledPath(pts, n); left >= 3)
        rasterizer_.polygon(target(), scaledPath_.data(), left, toRgb(c), toA256(c.a));
}

std::vector<Point>& Canvas::pathScratch() {
    path_.clear();
    return path_;
}

// ================================================================ images
void Canvas::image(int id, const Rect& r, float opacity) {
    if (!pixels_ || !(opacity > 0)) return;
    const ImageStore::Image* img = context_.images.find(id);
    if (!img) return;
    raster::picture(target(), img->bgra.data(), img->w, img->h, iround(r.x * scale_), iround(r.y * scale_),
                    std::max(1, iround(r.w * scale_)), std::max(1, iround(r.h * scale_)), toA256(opacity));
}

// ================================================================ clipping
void Canvas::pushClip(const Rect& r) {
    clipStack_.push_back(clip_);
    clip_ = clip_.within(
        raster::Clip{iround(r.x * scale_), iround(r.y * scale_), iround(r.r() * scale_), iround(r.b() * scale_)});
}

void Canvas::popClip() {
    if (clipStack_.empty()) {
        ++clipFaults_;
        return;
    }
    clip_ = clipStack_.back();
    clipStack_.pop_back();
}

}   // namespace ui
