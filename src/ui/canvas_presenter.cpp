#include "ui/canvas_presenter.h"

#include <new>

#include "core/common.h"
#include "ui/canvas_context.h"
#include "ui/canvas_gdi.h"

namespace ui {

using planner::Band;
using planner::Grid;
using planner::Move;

namespace {
// Seconds between whole copies, should a window ever lose pixels without Windows saying so. Looked
// at when a frame is presented: a window in which nothing changes heals only when something asks
// for a frame.
constexpr double kWholeEvery = 8.0;
// Changed rows no further apart than this (whichever is more) are copied as one rectangle.
constexpr int kLeastJoinPx = 8;
constexpr float kJoinDips = 20.f;
int joinRows(float scale) {
    return std::max(kLeastJoinPx, (int)(kJoinDips * scale));
}
}   // namespace

void Presenter::claimScrolled(int left, int top, int right, int bottom, int dy) {
    if (dy == 0 || claim_.set) return;
    claim_ = planner::Claim{left, top, right, bottom, dy, true};
}

// Checksums of the frame just drawn, into fresh_. False when there is no memory for the tables.
bool Presenter::describe(const Frame& frame) {
    const Grid grid(frame.w, frame.h, context_.seam().checksumRun());
    try {
        if (fresh_.size() != grid.size()) fresh_.assign(grid.size(), 0);
        if (shown_.size() != grid.size() || !(grid == grid_)) {
            shown_.assign(grid.size(), 0);
            grid_ = grid;
            presentAll_ = true;   // nothing is known about the window at this size
        }
    } catch (const std::bad_alloc&) {
        fresh_.clear();
        shown_.clear();
        grid_ = Grid{};
        return false;
    }
    planner::checksums(frame.pixels, grid_, fresh_.data());
    return true;
}

// Has Windows move the pixels, and the table of what the window shows with them.
bool Presenter::moveInWindow(HDC window, const Move& m) {
    RECT area{grid_.left(m.s0), m.t, grid_.left(m.s1 + 1), m.b}, left{};
    if (!ScrollDC(window, 0, m.dy, &area, &area, nullptr, &left)) return false;
    planner::applyMove(grid_, m, shown_.data());
    movedPx_ += (u64)(area.right - area.left) * (u64)(area.bottom - area.top);
    // Windows reports what it could not fill by moving. That should be the uncovered rows and
    // nothing else; anything more (a part of the window that is not on its surface) and the table
    // can no longer be trusted: the frame is copied whole.
    RECT strip = area;
    if (m.dy > 0)
        strip.bottom = m.t + m.dy;
    else
        strip.top = m.b + m.dy;
    if (!IsRectEmpty(&left) &&
        (left.left < strip.left || left.top < strip.top || left.right > strip.right || left.bottom > strip.bottom))
        presentAll_ = true;
    return true;
}

bool Presenter::copy(HDC window, const Frame& frame, const Band& b) {
    const int w = b.r - b.l, h = b.b - b.t;
    if (frame.dc && BitBlt(window, b.l, b.t, w, h, frame.dc, b.l, b.t, SRCCOPY)) return true;
    // From plain memory: hand over just these rows, as a bitmap of their own.
    const BITMAPINFO bi = topDownPixels(frame.w, h);
    return SetDIBitsToDevice(window, b.l, b.t, (DWORD)w, (DWORD)h, b.l, 0, 0, (UINT)h,
                             frame.pixels + (size_t)b.t * frame.w, &bi, DIB_RGB_COLORS) > 0;
}

// True when the window shows the frame afterwards.
bool Presenter::bringUpToDate(HWND hwnd, HDC window, const Frame& frame, bool& whole, int moves, const Move* move,
                              int bands, Band* band) {
    // A minimized or hidden window has nothing to draw into: the copy would be clipped away without
    // a word, and the table would claim pixels the window never received.
    RECT box{};
    const int region = GetClipBox(window, &box);
    if (region == ERROR || region == NULLREGION) return false;
    if (moves) {
        // Windows moves what the window already has; then only what still differs is copied. If a
        // move fails the table is untouched there and all of it differs.
        for (int i = 0; i < moves; ++i)
            moveInWindow(window, move[i]);
        whole = presentAll_;
        if (whole) band[0] = Band{0, 0, frame.w, frame.h};
        bands = whole ? 1 : planner::findChanges(grid_, fresh_.data(), shown_.data(), joinRows(frame.scale), band);
    }
    bool copied = true;
    for (int i = 0; i < bands; ++i) {
        copied &= copy(window, frame, band[i]);
        copiedPx_ += (u64)(band[i].r - band[i].l) * (u64)(band[i].b - band[i].t);
    }
    // The window can already have another size than this frame (it is resized from outside our
    // thread; WM_SIZE is still on its way): then the frame did not fit it.
    RECT client{};
    return copied && GetClientRect(hwnd, &client) && client.right == frame.w && client.bottom == frame.h;
}

void Presenter::present(HWND hwnd, const Frame& frame) {
    const double t0 = tw::monotonicSeconds();
    copiedPx_ = movedPx_ = 0;
    Seam& seam = context_.seam();
    const bool watched = seam.watchesFrames();
    const bool tables = describe(frame);   // without memory for them every frame is copied whole, as a plain blit would
    bool whole = !tables || presentAll_ || t0 - lastWholeCopy_ > kWholeEvery || seam.copiesWhole();

    Band band[planner::kMaxBands];
    Move move[planner::kMaxMoves];
    int bands = 0, moves = 0;
    if (whole) {
        band[bands++] = Band{0, 0, frame.w, frame.h};
    } else {
        if (seam.movesPixels()) moves = planner::planMoves(grid_, fresh_.data(), shown_.data(), claim_, move);
        if (!moves) bands = planner::findChanges(grid_, fresh_.data(), shown_.data(), joinRows(frame.scale), band);
    }
    forgetClaim();
    if (bands || moves || watched) {
        const WindowDc window(hwnd);
        if (window && bringUpToDate(hwnd, window.get(), frame, whole, moves, move, bands, band)) {
            if (watched) seam.shown(window.get(), frame.pixels, frame.w, frame.h);
            if (tables) shown_.swap(fresh_);   // the window now shows this frame
            if (whole) {
                presentAll_ = false;
                lastWholeCopy_ = t0;
            }
        } else {
            presentAll_ = true;   // the window did not take this frame as it is: the whole of the next one is owed
            if (watched) seam.notShown();
        }
    }
    seconds_ = tw::monotonicSeconds() - t0;
}

}   // namespace ui
