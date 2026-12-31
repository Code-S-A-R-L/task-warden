// Which parts of a window have to be brought up to date. Compares two frames by checksums, one for
// every run of pixels of every row, and answers with rectangles to copy and rectangles Windows can
// move. Works on plain arrays only: no window, no device context.
#pragma once

#include "ui/base.h"

namespace ui::planner {

// rows per tile: changes are copied, and moves decided, in tiles of kTile rows by one checksum
// column
constexpr int kTile = 32;
constexpr int kMaxBands = 40;   // each is one call to Windows; beyond this, fewer and larger ones are cheaper
constexpr int kMaxMoves = 6;    // a list's columns dense with text; what does not fit is copied the ordinary way

struct Band {   // pixels
    int l = 0, t = 0, r = 0, b = 0;
};
struct Move {   // rows t..b of checksum columns s0..s1, moved down by dy pixels
    int s0 = 0, s1 = 0, t = 0, b = 0, dy = 0;
};
// "Inside this rectangle the frame is the last one moved down by dy pixels": a scrolled list.
struct Claim {
    int l = 0, t = 0, r = 0, b = 0, dy = 0;
    bool set = false;
};

// The size of a frame and of the tables that describe it: `runs` checksums per row, each of `run`
// pixels (the last one of what is left).
struct Grid {
    int w = 0, h = 0;
    int run = 0, runs = 0;
    Grid() = default;
    Grid(int width, int height, int pixelsPerRun)
        : w(width), h(height), run(pixelsPerRun), runs((width + pixelsPerRun - 1) / pixelsPerRun) {}
    size_t size() const { return (size_t)runs * (size_t)h; }
    int left(int column) const { return (int)std::min<i64>((i64)column * run, w); }   // where a checksum column starts
    bool operator==(const Grid& o) const { return w == o.w && h == o.h && run == o.run; }
};

// Checksums of a frame (rows of grid.w pixels, one after the other) into a table of grid.size().
void checksums(const u32* pixels, const Grid& grid, u64* table);

// Is the frame, inside the area claimed to have scrolled, what is shown moved by that much - and
// where is moving it the cheaper way to get there? At most kMaxMoves answers; returns how many.
int planMoves(const Grid& grid, const u64* fresh, const u64* shown, const Claim& claim, Move* out);
// The table of what is shown after such a move: the rows the move uncovers keep their old pixels.
void applyMove(const Grid& grid, const Move& m, u64* shown);

// Rectangles that together cover every difference between `fresh` and `shown`. They never overlap
// and never number more than kMaxBands; returns how many. `joinRows`: when the changes are so
// scattered that whole rows are copied, rows of change this close together become one rectangle.
int findChanges(const Grid& grid, const u64* fresh, const u64* shown, int joinRows, Band* out);

}   // namespace ui::planner
