// How a window draws its frames: animations are moved on, widgets bring themselves up to date, and
// then either everything is drawn or - when only a list moved - that list brings its part of the
// last frame up to date in place.
#include <cmath>

#include "ui/canvas_context.h"
#include "ui/widget_window.h"

namespace ui {

namespace {
constexpr UINT kAnimMs = 15;
constexpr UINT kRecopyMs = 10000;
constexpr double kNoTimerFor = 5;   // seconds without animations after Windows refused the timer for them
}   // namespace

// ================================================================ asking for frames
void Window::invalidate() {
    checkThread();
    ++contentEpoch_;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Window::invalidateQuiet(Widget* source) {
    checkThread();
    if (source && std::find(quietSources_.begin(), quietSources_.end(), source) == quietSources_.end())
        quietSources_.push_back(source);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Window::contentChanged() {
    checkThread();
    ++contentEpoch_;
}

// ================================================================ animations
bool Window::canAnimate() const {
    if (!hwnd_ || !motionAllowed() || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) return false;
    return timerRefusedAt_ == 0 || now() - timerRefusedAt_ > kNoTimerFor;
}

void Window::startAnimation(Widget* w) {
    checkThread();
    if (std::find(animating_.begin(), animating_.end(), w) == animating_.end()) animating_.push_back(w);
    // With the timer running, the next frame is on its way and picks the new goal up: a frame of
    // its own for every wheel step would be a third more frames for no smoother motion.
    if (!animTimer_) invalidateQuiet(w);
}

// Before a frame is drawn: every animation is moved on, whoever asked for the frame.
void Window::stepAnimations() {
    const double t = now();
    for (size_t i = 0; i < animating_.size();) {
        Widget* w = animating_[i];
        const bool seen = w->isVisibleInTree();
        const bool goesOn = seen && w->animate(t);
        if (!seen)
            w->finishAnimation();   // its page was left: it is to be found at its goal
        else if (std::find(quietSources_.begin(), quietSources_.end(), w) == quietSources_.end())
            quietSources_.push_back(w);
        if (goesOn)
            ++i;
        else
            animating_.erase(animating_.begin() + (ptrdiff_t)i);
    }
}

// The timer has fired: the next frame of whatever is animating. Nothing else has changed.
void Window::keepAnimating() {
    // (no frame would come that could stop the timer)
    if (animating_.empty() || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) {
        finishAnimations();
        return;
    }
    for (Widget* w : animating_)
        invalidateQuiet(w);
}

// The canvas copies a frame to the window only where it differs from the one before, and the whole
// of it every few seconds in case the window has lost pixels without a word. That needs a frame to
// be drawn: this timer sees to it when nothing else does (updates are paused, say). With nothing
// changed the frame costs no drawing, only the copy.
void Window::syncRecopyTimer(bool seen) {
    if (seen == recopying_ || !hwnd_) return;
    if (seen)
        recopying_ = SetTimer(hwnd_, TIMER_RECOPY, kRecopyMs, nullptr) != 0;
    else {
        KillTimer(hwnd_, TIMER_RECOPY);
        recopying_ = false;
    }
}

// Everything goes to its goal at once: nobody would see it move (the window is hidden or
// minimized), or Windows has no timer to move it by.
void Window::finishAnimations() {
    if (animTimer_) {
        KillTimer(hwnd_, TIMER_ANIM);
        animTimer_ = 0;
        ++frameStats_.animStops;
    }
    if (animating_.empty()) return;
    const std::vector<Widget*> all = std::exchange(animating_, {});
    for (Widget* w : all)
        w->finishAnimation();
    invalidate();
}

// ================================================================ drawing
void Window::prepareTree() {
    if (root_ && root_->visible) root_->prepareFrame();
    for (Overlay& o : overlays_)
        o.widget->prepareFrame();
}

void Window::paintTree(Canvas& c) {
    quietAreas_.clear();
    underOverlay_ = !overlays_.empty();
    const tw::ScopeExit after{[this] {
        underOverlay_ = false;
    }};
    if (root_ && root_->visible) root_->paint(c);
    for (size_t i = 0; i < overlays_.size(); ++i) {
        underOverlay_ = i + 1 < overlays_.size();
        overlays_[i].widget->paint(c);
    }
    if (overlays_.empty()) checkQuietArea();
    paintFocusCue(c);   // (over everything: no neighbour is to cover a part of it)
    const Rect client = clientRect();
    toast_.paint(c, client);
    tooltip_.paint(c, client);
}

void Window::render() {
    if (!canvas_.valid() && !canvas_.attachWindow(hwnd_, scale_)) return;
    canvas_.settle();   // before anything is laid out: this is where GDI is tried again after it has failed
    // The drawing mode changed (safe graphics on or off), or how letters are smoothed: text has
    // different measures now. (Before the first frame there is nothing yet that was measured another way.)
    if (gfxGeneration_ != graphics_.generation()) {
        if (std::exchange(gfxGeneration_, graphics_.generation())) tellAppearanceChanged();
        relayout();
    }
    stepAnimations();
    const bool idle = quietSources_.empty();
    const double t0 = tw::monotonicSeconds();
    const u64 epoch = contentEpoch_;   // a request that arrives while this frame is drawn is not covered by it
    const bool nothingElse = paintedEpoch_ && epoch == paintedEpoch_;
    // Until this frame is finished there is none that the next one could start from: drawing can
    // run out of memory half-way.
    paintedEpoch_ = 0;
    const bool quiet = nothingElse && renderQuiet();
    if (!quiet) {
        edits_.beginFrame();
        prepareTree();
        canvas_.begin(theme_);
        paintTree(canvas_);
    }
    quietSources_.clear();
    if (!canvas_.end()) return;
    paintedEpoch_ = epoch;
    if (quiet) {
        ++frameStats_.quietFrames;
        if (idle) ++frameStats_.quietIdle;
        frameStats_.quietMs += (tw::monotonicSeconds() - t0) * 1e3;
        graphics_.seam().drawnInPlace(*this);
    }
    // switched mid-frame: draw again
    if (gfxGeneration_ != graphics_.generation()) InvalidateRect(hwnd_, nullptr, FALSE);
    frameStats_.lastMs = (tw::monotonicSeconds() - t0) * 1e3;
    frameStats_.totalMs += frameStats_.lastMs;
    frameStats_.maxMs = std::max(frameStats_.maxMs, frameStats_.lastMs);
    frameStats_.textMs += canvas_.textSeconds() * 1e3;
    frameStats_.presentMs += canvas_.presentSeconds() * 1e3;
    const double framePx = (double)std::max<u64>(1, canvas_.framePixels());
    if (canvas_.presentedPixels() == 0 && canvas_.movedPixels() == 0) ++frameStats_.nothingToCopy;
    frameStats_.copiedShare += (double)canvas_.presentedPixels() / framePx;
    if (canvas_.movedPixels()) {
        frameStats_.movedShare += (double)canvas_.movedPixels() / framePx;
        ++frameStats_.movedFrames;
    }
    ++frameStats_.frames;
    onRendered();
    // (a frame made in place did not visit the text boxes: where they are is unchanged)
    if (!quiet) edits_.endFrame();
    if (!animating_.empty() && !animTimer_) {
        animTimer_ = SetTimer(hwnd_, TIMER_ANIM, kAnimMs, nullptr);
        timerRefusedAt_ = animTimer_ ? 0 : now();
        if (!animTimer_) finishAnimations();
    } else if (animating_.empty() && animTimer_) {
        finishAnimations();   // (nothing is left to finish: this stops the timer)
    }
}

// A frame for which nothing has asked but widgets that can bring their own part up to date in place
// (or nothing at all: Windows wanted the window drawn again). The frame drawn last time is still in
// the canvas and is not drawn again. True when the frame was made that way.
bool Window::renderQuiet() {
    if (!quietSources_.empty() && !graphics_.seam().drawsInPlace()) return false;
    // Anything the window itself draws over the widgets would be moved along with a list's rows.
    if (!overlays_.empty() || tooltip_.showing() || toast_.showing()) return false;
    const Rect cue = focusCue().at;
    for (const Widget* w : quietSources_)
        if (!w->isVisibleInTree() || coveredBySibling(w) || (!cue.empty() && cue.intersects(w->bounds))) return false;
    // (By index: a widget may add to the list from within these calls.)
    for (size_t i = 0; i < quietSources_.size(); ++i)
        quietSources_[i]->beforeFrame();
    if (!canvas_.beginKeep(theme_)) return false;
    for (size_t i = 0; i < quietSources_.size(); ++i)
        // it could not after all: the caller draws everything
        if (!quietSources_[i]->paintQuiet(canvas_)) return false;
    return true;
}

// Does anything beside this widget, or beside something it lies in, get drawn over it?
bool Window::coveredBySibling(const Widget* w) const {
    for (const Widget* at = w; at->parent(); at = at->parent()) {
        bool after = false;
        for (const auto& ch : at->parent()->children()) {
            if (ch.get() == at)
                after = true;
            else if (after && ch->visible && ch->bounds.intersects(w->bounds))
                return true;
        }
    }
    return false;
}

// ================================================================ checks
void Window::watchQuietArea([[maybe_unused]] const Rect& area) {
#ifndef NDEBUG
    const u32* px = canvas_.frame();
    if (!px) return;
    const int w = canvas_.frameWidth(), h = canvas_.frameHeight();
    QuietArea a;
    a.left = std::clamp(canvas_.toPx(area.x), 0, w);
    a.right = std::clamp(canvas_.toPx(area.r()), a.left, w);
    a.top = std::clamp(canvas_.toPx(area.y), 0, h);
    a.bottom = std::clamp(canvas_.toPx(area.b()), a.top, h);
    for (int y = a.top; y < a.bottom; ++y)
        a.pixels.insert(a.pixels.end(), px + (size_t)y * w + a.left, px + (size_t)y * w + a.right);
    quietAreas_.push_back(std::move(a));
#endif
}

void Window::checkQuietArea() {
#ifndef NDEBUG
    const u32* px = canvas_.frame();
    for (const QuietArea& a : quietAreas_) {
        const size_t run = (size_t)(a.right - a.left);
        for (int y = a.top; px && run && y < a.bottom; ++y) {
            if (memcmp(px + (size_t)y * canvas_.frameWidth() + a.left, a.pixels.data() + (size_t)(y - a.top) * run,
                       run * sizeof(u32)) == 0)
                continue;
            OutputDebugStringW(
                L"Something was drawn over a list that moves its own pixels (see Widget::paintQuiet).\n");
            __debugbreak();
            break;
        }
    }
    quietAreas_.clear();
#endif
}

bool Window::drawLastFrame(HDC dc) const {
    const u32* px = canvas_.frame();
    if (!px || !paintedEpoch_) return false;
    const int w = canvas_.frameWidth(), h = canvas_.frameHeight();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return SetDIBitsToDevice(dc, 0, 0, (DWORD)w, (DWORD)h, 0, 0, 0, (UINT)h, px, &bi, DIB_RGB_COLORS) != 0;
}

void Window::drawInto(Canvas& c, bool fresh) {
    checkThread();
    if (fresh) prepareTree();
    c.begin(theme_);
    paintTree(c);
    c.end();
}

}   // namespace ui
