#include "ui/canvas_planner.h"

#if !defined(_M_X64)
#error "The checksums use the x64 multiply: this program is built for x64 only."
#endif
#include <bit>
#include <cstring>
#include <intrin.h>

namespace ui::planner {

// ---------------------------------------------------------------- checksums
namespace {

inline u64 fold(u64 a, u64 b) {
    u64 hi;
    const u64 lo = _umul128(a, b, &hi);
    return lo ^ hi;
}

inline u64 twoPixels(const u32* p) {   // (a row need not start on an 8-byte boundary)
    u64 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

// 64-bit checksum of n pixels: two independent multiply-fold chains, 32 bytes per step.
inline u64 checksum(const u32* p, int n) {
    constexpr u64 k0 = 0x9E3779B97F4A7C15ull, k1 = 0xC2B2AE3D27D4EB4Full, k2 = 0x165667B19E3779F9ull;
    u64 a = k0 ^ (u64)n, b = k1;
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        a = fold(a ^ twoPixels(p + i), twoPixels(p + i + 2) ^ k1);
        b = fold(b ^ twoPixels(p + i + 4), twoPixels(p + i + 6) ^ k2);
    }
    for (; i + 2 <= n; i += 2)
        a = fold(a ^ twoPixels(p + i), k2);
    if (i < n) b = fold(b ^ p[i], k0);
    return fold(a ^ k2, b ^ k0);
}

}   // namespace

void checksums(const u32* pixels, const Grid& grid, u64* table) {
    for (int y = 0; y < grid.h; ++y, pixels += grid.w)
        for (int s = 0; s < grid.runs; ++s) {
            const int x0 = s * grid.run;
            *table++ = checksum(pixels + x0, std::min(grid.run, grid.w - x0));
        }
}

// ---------------------------------------------------------------- moving what is there
// Measured with a program made for it: having Windows move pixels inside a window costs the graphics card
// about three quarters of what receiving them from memory costs, and costs us next to nothing;
// pixels that did not change cost nothing either way. So moving pays in the columns of a list that
// are dense with text, and not across its empty stretches, which are better left alone. The
// decision is made per checksum column, in the same tiles the copy is made in: what would have to
// be copied without a move, against the move plus what would still be wrong after it.
namespace {
constexpr int kCopyCost = 100, kMoveCost = 75;   // per tile, in hundredths of a copied tile: the measured ratio
// per tile: a move has to win clearly, being one more operation (chosen, not measured)
constexpr int kMoveMargin = 8;
constexpr int kLeastMovedRows = 2 * kTile;   // an area lower than this has next to nothing to gain
constexpr int kLargestJump = 3;              // a jump of more than a third of the list: mostly new pixels anyway

// Would moving this checksum column pay, over the rows t..b?
bool movePays(const Grid& grid, const u64* fresh, const u64* shown, int column, int t, int b, int dy) {
    const int firstTile = t / kTile, tiles = (b - 1) / kTile - firstTile + 1;
    int copy = 0, left = 0;   // tiles to copy without a move / still wrong after one
    for (int tile = firstTile; tile < firstTile + tiles; ++tile) {
        const int y0 = std::max(t, tile * kTile), y1 = std::min(b, (tile + 1) * kTile);
        bool differs = false, wrong = false;
        for (int y = y0; y < y1 && !(differs && wrong); ++y) {
            const int from = y - dy;
            const u64 f = fresh[(size_t)y * grid.runs + column];
            const u64 same = shown[(size_t)y * grid.runs + column];
            differs |= f != same;
            // the uncovered rows keep their old pixels
            wrong |= f != (from >= t && from < b ? shown[(size_t)from * grid.runs + column] : same);
        }
        copy += differs;
        left += wrong;
    }
    return copy * kCopyCost > tiles * (kMoveCost + kMoveMargin) + left * kCopyCost;
}
}   // namespace

int planMoves(const Grid& grid, const u64* fresh, const u64* shown, const Claim& claim, Move* out) {
    if (!claim.set || claim.dy == 0 || grid.runs <= 0) return 0;
    const int t = std::clamp(claim.t, 0, grid.h), b = std::clamp(claim.b, 0, grid.h);
    const int l = std::clamp(claim.l, 0, grid.w), r = std::clamp(claim.r, 0, grid.w);
    const int rows = b - t, jump = rows / kLargestJump;
    if (rows < kLeastMovedRows || claim.dy > jump || claim.dy < -jump) return 0;
    // Only whole checksum columns can be checked, so only those are moved; a column that straddles
    // the edge of the area is copied the ordinary way.
    const int s0 = (l + grid.run - 1) / grid.run;
    int s1 = grid.runs - 1;
    while (s1 >= s0 && grid.left(s1 + 1) > r)
        --s1;

    int n = 0, open = -1;
    for (int s = s0; s <= s1 + 1; ++s) {
        const bool pays = s <= s1 && movePays(grid, fresh, shown, s, t, b, claim.dy);
        if (pays && open < 0) open = s;
        if (!pays && open >= 0) {
            if (n < kMaxMoves) out[n++] = Move{open, s - 1, t, b, claim.dy};
            open = -1;
        }
    }
    return n;
}

void applyMove(const Grid& grid, const Move& m, u64* shown) {
    const size_t bytes = (size_t)(m.s1 - m.s0 + 1) * sizeof(u64);
    auto cells = [&](int y) {
        return shown + (size_t)y * grid.runs + m.s0;
    };
    if (m.dy > 0) {
        for (int y = m.b - 1; y >= m.t + m.dy; --y)
            memcpy(cells(y), cells(y - m.dy), bytes);
    } else {
        for (int y = m.t; y < m.b + m.dy; ++y)
            memcpy(cells(y), cells(y - m.dy), bytes);
    }
}

// ---------------------------------------------------------------- finding what changed
// First choice: rectangles on a grid of tiles, so that changes in separate columns (the strip at
// a scrolled list's edge, a scroll bar, one row across) are not lumped into one rectangle spanning
// everything between them. Which tiles changed is one mask per row of tiles, a bit per column.
namespace {

constexpr int kMaxTileRows = 512;   // 16384 pixels of height
constexpr int kMaskBits = 64;

struct TileMasks {
    u64 rows[kMaxTileRows];
    int count = 0;
    int group = 1;   // checksum columns per bit: 1 up to 4096 pixels of width
};

// False: the frame is higher than the masks can describe.
bool buildTileMasks(const Grid& grid, const u64* fresh, const u64* shown, TileMasks& out) {
    out.count = (grid.h + kTile - 1) / kTile;
    if (out.count > kMaxTileRows) return false;
    out.group = (grid.runs + kMaskBits - 1) / kMaskBits;
    for (int tile = 0; tile < out.count; ++tile) {
        u64 mask = 0;
        const int y0 = tile * kTile, y1 = std::min(grid.h, y0 + kTile);
        for (int y = y0; y < y1; ++y) {
            const u64* f = fresh + (size_t)y * grid.runs;
            const u64* s = shown + (size_t)y * grid.runs;
            for (int i = 0; i < grid.runs; ++i)
                if (f[i] != s[i]) mask |= 1ull << (i / out.group);
        }
        out.rows[tile] = mask;
    }
    return true;
}

// The same mask with `coarse` columns taken together as one bit.
u64 coarsened(u64 mask, int coarse) {
    if (coarse == 1) return mask;
    const u64 together = (1ull << coarse) - 1;
    u64 out = 0;
    for (int j = 0; j * coarse < kMaskBits; ++j)
        if ((mask >> (j * coarse)) & together) out |= 1ull << j;
    return out;
}

struct BitRun {
    int first = 0, end = 0;
    bool operator==(const BitRun& o) const { return first == o.first && end == o.end; }
};

// Takes the lowest unbroken run of set bits out of `mask` (which must have one).
BitRun takeRun(u64& mask) {
    BitRun run;
    run.first = std::countr_zero(mask);
    run.end = run.first + std::countr_one(mask >> run.first);
    mask = run.end >= kMaskBits ? 0 : mask & ~((1ull << run.end) - 1);
    return run;
}

// Walks down the rows of tiles. A run of changed tiles that is the same as in the row above makes
// that rectangle taller; any other starts one, and a rectangle not continued is finished. Returns
// how many there are, or -1 when kMaxBands does not hold them all.
int bandsFromMasks(const Grid& grid, const TileMasks& masks, int coarse, Band* out) {
    struct Open {
        BitRun run;
        int top = 0;
        bool live = false;
    };
    Open open[kMaxBands];
    int nOpen = 0, n = 0;
    auto x = [&](int bit) {
        return grid.left(std::min(bit * coarse * masks.group, grid.runs));
    };
    for (int tile = 0; tile <= masks.count; ++tile) {
        u64 mask = tile < masks.count ? coarsened(masks.rows[tile], coarse) : 0;
        mask |= (mask << 1) & (mask >> 1);   // a single unchanged column between two changed ones is not worth a seam
        for (int i = 0; i < nOpen; ++i)
            open[i].live = false;
        while (mask) {
            const BitRun run = takeRun(mask);
            Open* const last = open + nOpen;
            Open* const same = std::find_if(open, last, [&](const Open& o) { return o.run == run; });
            if (same != last) {
                same->live = true;
                continue;
            }
            if (nOpen == kMaxBands) return -1;
            open[nOpen++] = Open{run, tile * kTile, true};
        }
        for (int i = 0; i < nOpen;) {
            if (open[i].live) {
                ++i;
                continue;
            }
            if (n == kMaxBands) return -1;
            out[n++] = Band{x(open[i].run.first), open[i].top, x(open[i].run.end), std::min(grid.h, tile * kTile)};
            open[i] = open[--nOpen];
        }
    }
    return n;
}

// Second choice, when the changes are too ragged (text changing all over a list): runs of changed
// rows, each as wide as its changes. The last rectangle takes in whatever no longer gets its own.
int bandsFromRows(const Grid& grid, const u64* fresh, const u64* shown, int joinRows, Band* out) {
    int quiet = 0, n = 0;
    for (int y = 0; y < grid.h; ++y) {
        const u64* f = fresh + (size_t)y * grid.runs;
        const u64* s = shown + (size_t)y * grid.runs;
        int first = grid.runs, last = -1;
        for (int i = 0; i < grid.runs; ++i) {
            if (f[i] == s[i]) continue;
            first = std::min(first, i);
            last = i;
        }
        if (last < 0) {
            ++quiet;
            continue;
        }
        const Band row{grid.left(first), y, grid.left(last + 1), y + 1};
        if (n && (quiet <= joinRows || n == kMaxBands)) {
            Band& b = out[n - 1];
            b.b = row.b;
            b.l = std::min(b.l, row.l);
            b.r = std::max(b.r, row.r);
        } else {
            out[n++] = row;
        }
        quiet = 0;
    }
    return n;
}

}   // namespace

int findChanges(const Grid& grid, const u64* fresh, const u64* shown, int joinRows, Band* out) {
    TileMasks masks;
    if (buildTileMasks(grid, fresh, shown, masks)) {
        // When that makes too many rectangles, the columns are taken two, four, eight together
        // until it does not.
        for (int coarse = 1; coarse <= 8; coarse *= 2) {
            const int n = bandsFromMasks(grid, masks, coarse, out);
            if (n >= 0) return n;
        }
    }
    return bandsFromRows(grid, fresh, shown, joinRows, out);
}

}   // namespace ui::planner
