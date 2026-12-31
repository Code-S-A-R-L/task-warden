// Brings finished frames to a window.
//
// Every rectangle drawn into a window is copied by Windows to the graphics card, and that work is
// charged to csrss.exe: at 66 frames a second, copying the whole window cost it 11% of the GPU. A
// frame is therefore copied only where it differs from what the window already shows - a hover
// highlight is two rows, an unchanged frame is nothing at all.
#pragma once

#include <vector>

#include "ui/canvas_planner.h"

namespace ui {

class RenderContext;

class Presenter {
public:
    explicit Presenter(const RenderContext& context) : context_(context) {}

    struct Frame {
        const u32* pixels = nullptr;   // w * h of them, row after row, top row first
        int w = 0, h = 0;
        HDC dc = nullptr;   // a device context that holds those pixels, if there is one
        float scale = 1.f;
    };
    // Makes the window show the frame. If it does not take all of it (hidden, resized meanwhile, out
    // of resources) nothing is assumed about what it shows, and the next frame is copied whole.
    void present(HWND hwnd, const Frame& frame);

    // The window may no longer hold what was last copied to it: the next frame is copied whole.
    void damageAll() { presentAll_ = true; }
    // "Everything inside this rectangle is what the last frame had there, moved down by dy pixels."
    // Checked against the frame, so a wrong claim costs nothing but the saving. One a frame: a second
    // list moving at the same time is copied the ordinary way.
    void claimScrolled(int left, int top, int right, int bottom, int dy);
    void forgetClaim() { claim_.set = false; }

    // The last frame: pixels copied, pixels Windows moved inside the window instead, seconds taken.
    u64 copiedPixels() const { return copiedPx_; }
    u64 movedPixels() const { return movedPx_; }
    double seconds() const { return seconds_; }

private:
    bool describe(const Frame& frame);
    bool moveInWindow(HDC window, const planner::Move& m);
    bool copy(HDC window, const Frame& frame, const planner::Band& band);
    bool bringUpToDate(HWND hwnd, HDC window, const Frame& frame, bool& whole, int moves, const planner::Move* move,
                       int bands, planner::Band* band);

    const RenderContext& context_;
    // What the window is showing: one checksum for every run of grid_.run pixels of every row, and
    // the same for the frame just drawn; the two swap when it has been copied. Both together take
    // width / run * height * 16 bytes (2 MB at 3840 x 2160 with runs of 64). No second frame is kept.
    planner::Grid grid_;
    std::vector<u64> shown_, fresh_;
    bool presentAll_ = true;
    double lastWholeCopy_ = 0;
    planner::Claim claim_;
    u64 copiedPx_ = 0, movedPx_ = 0;
    double seconds_ = 0;
};

}   // namespace ui
