// Tests for the parts of the canvas (src/ui/canvas_*) that need neither a window nor GDI: shapes drawn
// into a buffer, the plan of what to copy to the screen, text from other programs made fit to show,
// the built-in font, and the caches. And for the ring that graphs are drawn from.
//
// Coordinates come from layouts and samples and can be anything, text comes from other programs: so most
// of what is tried here is out of range. The buffers have rows and columns around them that must stay as
// they are.
#include "harness.h"

#include "core/ring.h"
#include "ui/canvas_builtin_text.h"
#include "ui/canvas_images.h"
#include "ui/canvas_planner.h"
#include "ui/canvas_raster.h"
#include "ui/canvas_text_units.h"
#include "ui/canvas_width_cache.h"
#include "ui/graph.h"

#include <cmath>
#include <limits>

using namespace tests;
using namespace ui;

namespace {

constexpr float kInfinity = std::numeric_limits<float>::infinity(), kNoNumber = std::numeric_limits<float>::quiet_NaN();
constexpr float kOdd[] = {kNoNumber, kInfinity, -kInfinity, 1e30f,   -1e30f, 1e-40f, -1e-40f,    0.f,         -0.5f,
                          0.5f,      10.3f,     31.f,       47.999f, 63.5f,  64.f,   16777216.f, -16777217.f, 100000.f};

// ---------------------------------------------------------------- shapes
// A picture with a margin all around that nothing may be drawn into.
class Page {
public:
    static constexpr int kW = 64, kH = 48, kMargin = 8;
    static constexpr u32 kPaper = 0x00102030, kGuard = 0x00A5C3E1;
    explicit Page(raster::Clip clip = {0, 0, kW, kH})
        : clip_(clip), px_(static_cast<size_t>(kStride) * (kH + 2 * kMargin), kGuard) {
        for (int y = clip.t; y < clip.b; ++y)
            for (int x = clip.l; x < clip.r; ++x)
                at(x, y) = kPaper;
    }
    raster::Target target() { return {&at(0, 0), kStride, clip_}; }
    u32& at(int x, int y) { return px_[static_cast<size_t>(y + kMargin) * kStride + static_cast<size_t>(x + kMargin)]; }
    bool guarded() {   // everything outside the clip is as it was
        for (int y = -kMargin; y < kH + kMargin; ++y)
            for (int x = -kMargin; x < kW + kMargin; ++x)
                if ((x < clip_.l || x >= clip_.r || y < clip_.t || y >= clip_.b) && at(x, y) != kGuard) return false;
        return true;
    }
    size_t drawn() {   // pixels that are not paper any more
        size_t n = 0;
        for (int y = clip_.t; y < clip_.b; ++y)
            for (int x = clip_.l; x < clip_.r; ++x)
                n += at(x, y) != kPaper;
        return n;
    }
    bool operator==(const Page& o) const { return px_ == o.px_; }

private:
    static constexpr int kStride = kW + 2 * kMargin;
    raster::Clip clip_;
    std::vector<u32> px_;
};
int channel(u32 rgb, int shift) {
    return static_cast<int>(rgb >> shift & 0xFF);
}

void testWholePixels() {
    using namespace raster;
    constexpr int kEnd = 1 << 24;
    CHECK(ifloor(kNoNumber) == -kEnd && iceil(kNoNumber) == -kEnd && iround(kNoNumber) == -kEnd);
    CHECK(ifloor(kInfinity) == kEnd && iceil(kInfinity) == kEnd && ifloor(-kInfinity) == -kEnd &&
          iceil(-kInfinity) == -kEnd);
    CHECK(ifloor(1e30f) == kEnd && iceil(-1e30f) == -kEnd && ifloor(16777216.f) == kEnd &&
          iceil(16777215.f) == kEnd - 1);
    CHECK(ifloor(-0.5f) == -1 && iceil(-0.5f) == 0 && iround(-0.5f) == 0 && ifloor(2.f) == 2 && iceil(2.f) == 2 &&
          ifloor(2.1f) == 2 && iceil(2.1f) == 3 && ifloor(-2.f) == -2 && iround(2.5f) == 3);
    CHECK(toA256(kNoNumber) == 0 && toA256(-1) == 0 && toA256(0.5f) == 128 && toA256(1) == 256 &&
          toA256(kInfinity) == 256);
    CHECK(Color::channel(kNoNumber) == 0 && Color::channel(-kInfinity) == 0 && Color::channel(kInfinity) == 255 &&
          Color::channel(0.5f) == 128);
    const Clip c = Clip{0, 0, 10, 10}.within({20, 5, 30, 8});
    CHECK(c.empty() && c.r >= c.l && c.b >= c.t);
}

void testBlending() {
    // Four pixels at a time or one: the same result.
    Random random(21);
    int wrong = 0;
    for (int round = 0; round < 3000; ++round) {
        const int n = static_cast<int>(random.below(40)), from = static_cast<int>(random.below(4));
        const u32 rgb = random.next() & 0xFFFFFF, a = random.below(257);
        std::vector<u32> run(static_cast<size_t>(n + from) + 4);
        for (u32& p : run)
            p = random.next() & 0xFFFFFF;
        std::vector<u32> single = run;
        raster::blendSpan(run.data() + from, n, rgb, a);
        if (a)
            for (int i = 0; i < n; ++i)
                raster::blendPx(single[static_cast<size_t>(from + i)], rgb, a);
        for (size_t i = 0; i < run.size(); ++i)
            wrong += (run[i] & 0xFFFFFF) != (single[i] & 0xFFFFFF);
    }
    CHECK(wrong == 0);
}

void testShapes() {
    {
        Page p;
        raster::rect(p.target(), 2, 3, 5, 6, 0xFFFFFF, 256);
        bool exact = p.drawn() == 9;
        for (int y = 3; y < 6; ++y)
            for (int x = 2; x < 5; ++x)
                exact = exact && p.at(x, y) == 0xFFFFFF;
        CHECK(exact);
        raster::rect(p.target(), 10.5f, 10, 11.5f, 11, 0xFFFFFF, 256);   // half of two pixels
        for (const int x : {10, 11})
            CHECK(std::abs(channel(p.at(x, 10), 8) - (0x20 + 0xFF) / 2) <= 2 && p.at(9, 10) == Page::kPaper &&
                  p.at(12, 10) == Page::kPaper);
        raster::rect(p.target(), 20, 20, 20, 30, 0xFFFFFF, 256);   // nothing
        raster::rect(p.target(), 30, 20, 20, 30, 0xFFFFFF, 256);   // inside out
        CHECK(p.drawn() == 11);
    }
    {
        Page p;
        raster::disc(p.target(), 32, 24, 10, -1, 0, 0, 0xFFFFFF, 256);
        expect(std::abs(static_cast<double>(p.drawn()) - 314) < 50 && p.at(32, 24) == 0xFFFFFF &&
                   p.at(32, 12) == Page::kPaper,
               L"a disc of 10 pixels has the area it should", format(L"%zu pixels", p.drawn()));
        Page ring;
        raster::disc(ring.target(), 32, 24, 10, 1, 0, raster::kTau, 0xFFFFFF, 256);
        CHECK(ring.at(32, 24) == Page::kPaper && ring.at(41, 24) != Page::kPaper);
        Page rounded;
        raster::roundRect(rounded.target(), 10, 10, 40, 30, 6, -1, 0xFFFFFF, 256);
        CHECK(rounded.at(10, 10) == Page::kPaper && rounded.at(25, 10) == 0xFFFFFF && rounded.at(25, 20) == 0xFFFFFF &&
              rounded.at(9, 20) == Page::kPaper);
    }
    {
        Page p;
        raster::Rasterizer r;
        const Point triangle[] = {{10, 10}, {30, 10}, {10, 30}};
        r.polygon(p.target(), triangle, 3, 0xFFFFFF, 256);
        CHECK(p.at(12, 12) == 0xFFFFFF && p.at(28, 28) == Page::kPaper &&
              std::abs(static_cast<double>(p.drawn()) - 210) < 15);
        Page line;
        const Point points[] = {{5, 5}, {50, 5}, {50, 40}};
        r.polyline(line.target(), points, 3, 1, 0xFFFFFF, 128);
        // Translucent, and where the two segments meet no darker than elsewhere.
        CHECK(line.at(20, 5) == line.at(49, 5) && line.at(20, 5) != Page::kPaper && line.at(20, 20) == Page::kPaper);
        const Point flat[] = {{1, 0}, {20, 1e-40f}, {10, 20}};   // an edge of next to no height
        Page thin;
        r.polygon(thin.target(), flat, 3, 0xFFFFFF, 256);
        CHECK(thin.at(10, 5) == 0xFFFFFF && thin.guarded());
    }
}

void testOddShapes() {
    // Every shape with every kind of number, inside a part of the buffer. What comes out does not matter;
    // that it comes out, and only there, does.
    Random random(22);
    const auto odd = [&] {
        return random.below(3) ? static_cast<float>(random.below(1200)) / 10.f - 30.f
                               : kOdd[random.below(_countof(kOdd))];
    };
    const std::vector<u8> picture(16 * 16 * 4, 0x80);
    raster::Rasterizer r;
    size_t outside = 0;
    for (int round = 0; round < 20000; ++round) {
        Page p(round % 2 ? raster::Clip{0, 0, Page::kW, Page::kH} : raster::Clip{7, 5, 50, 41});
        const raster::Target to = p.target();
        const u32 rgb = random.next() & 0xFFFFFF, a = 1 + random.below(256);
        Point points[6];
        for (Point& q : points)
            q = {odd(), odd()};
        const int n = static_cast<int>(random.below(_countof(points) + 1));
        switch (round % 7) {
            case 0: raster::rect(to, odd(), odd(), odd(), odd(), rgb, a); break;
            case 1: raster::roundRect(to, odd(), odd(), odd(), odd(), odd(), odd(), rgb, a); break;
            case 2: raster::disc(to, odd(), odd(), odd(), odd(), odd(), odd(), rgb, a); break;
            case 3: r.polyline(to, points, n, odd(), rgb, a); break;
            case 4: r.polygon(to, points, n, rgb, a); break;
            case 5: {
                const auto whole = [&] {
                    return static_cast<int>(random.below(200)) - 60;
                };
                raster::picture(to, picture.data(), 16, 16, whole(), whole(), whole(), whole(), a);
                break;
            }
            default: raster::rect(to, points[0].x, points[0].y, points[0].x + 5, points[0].y + 5, rgb, a); break;
        }
        outside += !p.guarded();
    }
    expect(outside == 0, L"20000 shapes with odd coordinates: none draws outside its place",
           format(L"%zu did", outside));
}

// The memory a path is worked out in is used again for the next one, and has to be empty by then.
void testScratch() {
    Random random(23);
    raster::Rasterizer used;
    int different = 0;
    for (int round = 0; round < 3000; ++round) {
        Point points[8];
        for (Point& q : points)
            q = {static_cast<float>(random.below(900)) / 10.f - 10.f,
                 static_cast<float>(random.below(700)) / 10.f - 10.f};
        if (round % 50 == 0) points[random.below(8)].x = kOdd[random.below(_countof(kOdd))];
        const int n = 3 + static_cast<int>(random.below(6));
        const float half = 0.5f + static_cast<float>(random.below(40)) / 10.f;
        Page again, alone;
        raster::Rasterizer fresh;
        if (round % 2) {
            used.polygon(again.target(), points, n, 0xFFFFFF, 200);
            fresh.polygon(alone.target(), points, n, 0xFFFFFF, 200);
        } else {
            used.polyline(again.target(), points, n, half, 0xFFFFFF, 200);
            fresh.polyline(alone.target(), points, n, half, 0xFFFFFF, 200);
        }
        different += !(again == alone);
    }
    expect(different == 0, L"a path looks the same whatever was drawn before it",
           format(L"%d of 3000 did not", different));
}

// ---------------------------------------------------------------- what to copy
struct Tables {
    explicit Tables(const planner::Grid& g) : grid(g), fresh(g.size()), shown(g.size()) {
        for (size_t i = 0; i < shown.size(); ++i)
            fresh[i] = shown[i] = i * 0x9E3779B97F4A7C15ull + 1;
    }
    u64& now(int column, int y) {
        return fresh[static_cast<size_t>(y) * static_cast<size_t>(grid.runs) + static_cast<size_t>(column)];
    }
    // What the plan does wrong, or nothing.
    std::wstring check(int joinRows = 4) {
        planner::Band bands[planner::kMaxBands];
        count = planner::findChanges(grid, fresh.data(), shown.data(), joinRows, bands);
        if (count < 0 || count > planner::kMaxBands) return format(L"%d rectangles", count);
        std::vector<u8> covered(fresh.size(), 0);
        for (int i = 0; i < count; ++i) {
            const planner::Band& b = bands[i];
            if (b.l < 0 || b.t < 0 || b.r > grid.w || b.b > grid.h || b.l >= b.r || b.t >= b.b)
                return format(L"rectangle %d is (%d,%d)-(%d,%d)", i, b.l, b.t, b.r, b.b);
            for (int k = 0; k < i; ++k)
                if (b.l < bands[k].r && bands[k].l < b.r && b.t < bands[k].b && bands[k].t < b.b)
                    return format(L"rectangles %d and %d overlap", k, i);
            for (int y = b.t; y < b.b; ++y)
                for (int s = 0; s < grid.runs; ++s)
                    if (grid.left(s) >= b.l && grid.left(s + 1) <= b.r)
                        covered[static_cast<size_t>(y) * static_cast<size_t>(grid.runs) + static_cast<size_t>(s)] = 1;
        }
        for (size_t i = 0; i < fresh.size(); ++i)
            if (fresh[i] != shown[i] && !covered[i])
                return format(L"the change in row %zu, column %zu is not copied", i / static_cast<size_t>(grid.runs),
                              i % static_cast<size_t>(grid.runs));
        if (count) first = bands[0];
        return {};
    }
    planner::Grid grid;
    std::vector<u64> fresh, shown;
    int count = 0;
    planner::Band first;
};

void testPlan() {
    const planner::Grid grid(1000, 700, 64);   // the last column is a narrow one, the last tile a low one
    {
        Tables t(grid);
        CHECK(t.check().empty() && t.count == 0);
        t.now(3, 100) ^= 1;
        const std::wstring wrong = t.check();
        expect(wrong.empty() && t.count == 1 && t.first.l == 192 && t.first.r == 256 && t.first.t <= 100 &&
                   t.first.b > 100 && t.first.b - t.first.t <= planner::kTile,
               L"one change, one small rectangle", wrong);
        t.now(grid.runs - 1, 699) ^= 1;
        CHECK(t.check().empty() && t.count == 2);   // the corner
    }
    {   // a chessboard of changed tiles, and one of single rows
        Tables t(grid), rows(grid);
        for (int y = 0; y < grid.h; ++y)
            for (int s = 0; s < grid.runs; ++s) {
                if ((y / planner::kTile + s / 3) % 2) t.now(s, y) ^= 1;
                if ((y + s) % 2) rows.now(s, y) ^= 1;
            }
        const std::wstring a = t.check(), b = rows.check();
        expect(a.empty() && b.empty(), L"changes all over in patterns", a + b);
    }
    Random random(24);
    std::wstring wrong;
    for (int round = 0; round < 600 && wrong.empty(); ++round) {
        Tables t(planner::Grid(1 + static_cast<int>(random.below(5000)), 1 + static_cast<int>(random.below(900)), 64));
        const u32 changes = 1u << random.below(12);
        for (u32 i = 0; i < changes; ++i)
            t.now(static_cast<int>(random.below(static_cast<u32>(t.grid.runs))),
                  static_cast<int>(random.below(static_cast<u32>(t.grid.h)))) ^= 1;
        wrong = t.check(static_cast<int>(random.below(20)));
        if (wrong.empty() && t.count == 0) wrong = L"changes, but nothing to copy";
        if (!wrong.empty()) wrong += format(L" (%d x %d, %u changes)", t.grid.w, t.grid.h, changes);
    }
    expect(wrong.empty(), L"whatever changes is copied, in at most 40 rectangles that do not overlap", wrong);
    {   // higher than the finer plan can describe
        Tables t(planner::Grid(640, 16384 + 500, 64));
        for (int i = 0; i < 200; ++i)
            t.now(static_cast<int>(random.below(10)), static_cast<int>(random.below(static_cast<u32>(t.grid.h)))) ^= 1;
        const std::wstring high = t.check();
        expect(high.empty() && t.count > 0, L"a frame higher than 16384 pixels", high);
    }
    // The checksums themselves: one pixel, anywhere, in any bit that shows.
    const planner::Grid small(150, 3, 64);
    std::vector<u32> pixels(150 * 3, 0x336699);
    std::vector<u64> before(small.size()), after(small.size());
    planner::checksums(pixels.data(), small, before.data());
    int missed = 0;
    for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] ^= 1u << (i % 24);
        planner::checksums(pixels.data(), small, after.data());
        const size_t cell = i / 150 * static_cast<size_t>(small.runs) + i % 150 / 64;
        for (size_t k = 0; k < after.size(); ++k)
            missed += (after[k] != before[k]) != (k == cell);
        pixels[i] ^= 1u << (i % 24);
    }
    CHECK(missed == 0);
}

void testMoves() {
    const planner::Grid grid(640, 800, 64);
    // A list from (70,64) to (630,704) that has scrolled by `dy`: dense with text, new rows where it uncovers some.
    const auto scrolled = [&](Tables& t, int dy) {
        for (int y = 64; y < 704; ++y)
            for (int s = 2; s < 9; ++s) {
                const int from = y - dy;
                t.now(s, y) =
                    from >= 64 && from < 704
                        ? t.shown[static_cast<size_t>(from) * static_cast<size_t>(grid.runs) + static_cast<size_t>(s)]
                        : 0xABCDEF000000ull + static_cast<u64>(y * 100 + s);
            }
    };
    planner::Claim claim{70, 64, 630, 704, 0, true};
    planner::Move moves[planner::kMaxMoves];
    // (Jumps that leave one tile of ten to be drawn anew. With more left over, a move does not pay: see movePays.)
    for (const int dy : {24, -24, 3, -60}) {
        Tables t(grid);
        scrolled(t, dy);
        claim.dy = dy;
        const int n = planner::planMoves(grid, t.fresh.data(), t.shown.data(), claim, moves);
        if (!expect(n == 1 && moves[0].s0 == 2 && moves[0].s1 == 8 && moves[0].t == 64 && moves[0].b == 704 &&
                        moves[0].dy == dy,
                    format(L"a list scrolled by %d is moved, in whole columns", dy), format(L"%d moves", n)))
            continue;
        planner::applyMove(grid, moves[0], t.shown.data());
        int stale = 0, elsewhere = 0;
        for (int y = 0; y < grid.h; ++y)
            for (int s = 0; s < grid.runs; ++s) {
                const bool differs =
                    t.now(s, y) !=
                    t.shown[static_cast<size_t>(y) * static_cast<size_t>(grid.runs) + static_cast<size_t>(s)];
                const bool uncovered = s >= 2 && s < 9 && (dy > 0 ? y >= 64 && y < 64 + dy : y >= 704 + dy && y < 704);
                stale += differs && uncovered;
                elsewhere += differs && !uncovered;
            }
        expect(stale == std::abs(dy) * 7 && elsewhere == 0, L"after it only the uncovered rows are left to copy",
               format(L"%d there, %d elsewhere", stale, elsewhere));
        const std::wstring wrong = t.check();
        expect(wrong.empty() && t.count == 1, L"which is one rectangle", wrong);
    }
    // Claims that are not true, or not worth it.
    const auto planned = [&](Tables& t, planner::Claim c) {
        return planner::planMoves(grid, t.fresh.data(), t.shown.data(), c, moves);
    };
    Tables t(grid);
    scrolled(t, 24);
    CHECK(planned(t, {70, 64, 630, 704, 25, true}) == 0);   // by another amount
    CHECK(planned(t, {70, 64, 630, 704, 24, false}) == 0 && planned(t, {70, 64, 630, 704, 0, true}) == 0);
    // too far
    CHECK(planned(t, {70, 64, 630, 704, 300, true}) == 0 && planned(t, {70, 64, 630, 704, INT_MIN, true}) == 0 &&
          planned(t, {70, 64, 630, 704, INT_MAX, true}) == 0);
    CHECK(planned(t, {70, 64, 100, 704, 24, true}) == 0);   // narrower than what can be checked
    CHECK(planned(t, {70, 64, 630, 100, 24, true}) == 0 && planned(t, {630, 704, 70, 64, 24, true}) == 0 &&
          planned(t, {5000, 5000, 9000, 9000, 24, true}) == 0);
    Tables same(grid);
    CHECK(planned(same, {70, 64, 630, 704, 24, true}) == 0);   // nothing has changed at all
}

// ---------------------------------------------------------------- text
void testDrawable() {
    std::wstring scratch;
    const auto shown = [&](const std::wstring& s, LineBreaks breaks = LineBreaks::AsSpaces) {
        return std::wstring(drawableText(s, scratch, breaks));
    };
    const std::wstring plain = L"plain \u00E9 \u4E2D \xD83D\xDE00 text";
    CHECK(drawableText(plain, scratch).data() == plain.data() && shown(plain) == plain);   // not even copied
    CHECK(shown(L"invoice\x202E"
                L"fdp.exe") == L"invoice\xFFFD"
                               L"fdp.exe" &&
          shown(L"a\x200F"
                L"b\xFEFF"
                L"c\x2066") == L"a\xFFFD"
                               L"b\xFFFD"
                               L"c\xFFFD");
    // a joiner after a plain letter only hides
    CHECK(shown(L"a\x200D"
                L"b") == L"a\xFFFD"
                         L"b");
    // between two emoji it makes one of them
    CHECK(shown(L"\xD83D\xDC69\x200D\xD83D\xDCBB") == L"\xD83D\xDC69\x200D\xD83D\xDCBB");
    // a keycap, and none
    CHECK(shown(L"1\xFE0F\x20E3") == L"1\xFE0F\x20E3" && shown(L"1\xFE0F"
                                                               L"2") == L"1\xFFFD"
                                                                        L"2");
    CHECK(shown(L"a\r\nb\tc\x7F\x85") == L"a  b c  " && shown(L"a\x2028"
                                                              L"b") == L"a b");
    CHECK(shown(L"a\r\nb\rc\nd\x2029", LineBreaks::Kept) == L"a\r\nb\nc\nd\n");
    CHECK(shown(std::wstring(L"a\0b", 3)) == L"a b");
    const std::wstring half(3, wchar_t(0xD800));
    CHECK(shown(half).size() == 3 && shown(L"").empty());
}

void testCutting() {
    const std::wstring emoji = L"a\xD83D\xDE00"
                               L"b",
                       accents = L"xe\u0301\u0302\u0303y", many = L"e" + std::wstring(100, L'\u0301');
    CHECK(textCut(emoji, 0) == 0 && textCut(emoji, 1) == 1 && textCut(emoji, 2) == 1 && textCut(emoji, 3) == 3 &&
          textCut(emoji, 4) == 4 && textCut(emoji, 99) == 4);
    CHECK(textCut(accents, 1) == 1 && textCut(accents, 2) == 1 && textCut(accents, 4) == 1 && textCut(accents, 5) == 5);
    // more marks than any letter has: it is cut all the same
    CHECK(textCut(many, 20) == 0 && textCut(many, 60) == 60);
    CHECK(textCut(L"", 0) == 0 && textCut(L"", 5) == 0);
    const std::wstring family = L"\xD83D\xDC69\x200D\xD83D\xDCBB!";
    for (size_t i = 1; i < 5; ++i)
        expect(!textBoundary(family, i), format(L"no boundary inside one emoji made of two (%zu)", i));
    CHECK(textBoundary(family, 0) && textBoundary(family, 5) && textBoundary(family, 6) && textBoundary(family, 99));
    // a skin tone belongs to the hand before it
    CHECK(textBoundary(L"ab", 1) && !textBoundary(L"\xD83D\xDC4D\xD83C\xDFFD", 2));
    std::wstring halves(200, wchar_t(0xDC00));
    halves[100] = wchar_t(0xD800);
    for (size_t i = 0; i <= halves.size(); ++i)
        if (textCut(halves, i) > i) return void(expect(false, L"a cut is never behind the place asked for"));
}

void testBuiltinText() {
    const auto wrapped = [](std::wstring_view s, int columns) {
        std::vector<std::wstring_view> lines{L"stale"};
        wrapBuiltinText(s, columns, lines);
        std::wstring all;
        for (const std::wstring_view l : lines)
            all += L"[" + std::wstring(l) + L"]";
        return all;
    };
    CHECK(wrapped(L"one two three", 7) == L"[one two][three]" && wrapped(L"one", 7) == L"[one]" &&
          wrapped(L"", 7) == L"[]");
    CHECK(wrapped(L"abcdefgh ij", 3) == L"[abc][def][gh][ij]");   // a word longer than the line
    CHECK(wrapped(L"abc", 0) == L"[a][b][c]" && wrapped(L"abc", -5) == L"[a][b][c]" &&
          wrapped(L"\xD83D\xDE00", 1) == L"[\xD83D][\xDE00]");
    CHECK(wrapped(L"one\r\n\r\ntwo\n", 20) == L"[one][][two][]");
    CHECK(wrapped(std::wstring(5000, L' '), 10).size() < 5000 * 3);

    // More sizes than are kept: one that comes back looks as it did.
    BuiltinGlyphs glyphs;
    constexpr int kLetter = 33;   // (an "A")
    const TextCell first = builtinCell(17);
    const size_t bytes = static_cast<size_t>(first.w) * static_cast<size_t>(first.h);
    const u8* drawn = glyphs.glyph(kLetter, first, false);
    const std::vector<u8> before(drawn, drawn + bytes);
    CHECK(std::any_of(before.begin(), before.end(), [](u8 v) { return v > 128; }));
    for (int px = 1; px <= 60; ++px)
        for (const bool bold : {false, true}) {
            const TextCell cell = builtinCell(px);
            const u8* g = glyphs.glyph(kLetter, cell, bold);
            const size_t n = static_cast<size_t>(cell.w) * static_cast<size_t>(cell.h);
            if (cell.w <= 0 || cell.h <= 0 || !g || std::none_of(g, g + n, [](u8 v) { return v > 40; }))
                expect(false, format(L"a letter %d pixels high can be seen", px));
        }
    drawn = glyphs.glyph(kLetter, first, false);
    CHECK(std::equal(before.begin(), before.end(), drawn));
    CHECK(builtinCell(12).w == builtinCell(10).w && builtinCell(0).w > 0 && builtinCell(-5).h > 0 &&
          builtinCell(30).h > builtinCell(12).h);

    // A line that begins and ends outside its place, with characters the font does not have.
    Page p({7, 5, 50, 41});
    for (const int y : {-10, 0, 20, 38, 100})
        drawBuiltinLine(p.target(), glyphs,
                        L"Text \u4E2D\u6587 \u2026 \xD83D\xDE00 \x1 and more of it, far beyond the right border", -30,
                        y, builtinCell(12), false, 0xFFFFFF, 256);
    CHECK(p.guarded() && p.drawn() > 50);
}

// ---------------------------------------------------------------- what is remembered
void testWidths() {
    WidthCache cache;
    float w = 0;
    const auto key = [](const std::wstring& s) {
        return WidthCache::keyOf(s, Font::Body);
    };
    const std::wstring kept = L"asked for again and again";
    cache.add(kept, Font::Body, key(kept), 77);
    int lost = 0, wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        const std::wstring s = format(L"text number %d", i);
        cache.add(s, Font::Body, key(s), static_cast<float>(i));
        wrong += !cache.find(s, Font::Body, key(s), w) || w != static_cast<float>(i);   // the latest is always there
        lost += !cache.find(kept, Font::Body, key(kept), w) || w != 77;
    }
    CHECK(wrong == 0 && lost == 0);
    int found = 0;
    for (int i = 0; i < 20000; ++i) {
        const std::wstring s = format(L"text number %d", i);
        if (!cache.find(s, Font::Body, key(s), w)) continue;
        ++found;
        wrong += w != static_cast<float>(i);
    }
    expect(wrong == 0 && found < 20000 && found >= 4096, L"the ones used last are kept, each with its own width",
           format(L"%d of 20000 kept", found));
    CHECK(!cache.find(kept, Font::Title, key(kept), w) &&
          !cache.find(L"never seen", Font::Body, key(L"never seen"), w));

    // Texts made so that their checksums are equal: none gets the width of another.
    WidthCache equal;
    for (int i = 0; i < 100; ++i)
        equal.add(format(L"title %d", i), Font::Body, 5, static_cast<float>(i));
    int borrowed = 0, known = 0;
    for (int i = 0; i < 100; ++i)
        if (equal.find(format(L"title %d", i), Font::Body, 5, w)) {
            ++known;
            borrowed += w != static_cast<float>(i);
        }
    CHECK(borrowed == 0 && known > 0);
    cache.clear();
    CHECK(!cache.find(kept, Font::Body, key(kept), w));
    const std::wstring longest(0xFFFF, L'x'), tooLong(0x10000, L'x');
    cache.add(longest, Font::Body, 1, 3);
    cache.add(tooLong, Font::Body, 1, 4);
    cache.add(L"", Font::Body, 1, 5);
    CHECK(cache.find(longest, Font::Body, 1, w) && w == 3 && !cache.find(tooLong, Font::Body, 1, w) &&
          !cache.find(L"", Font::Body, 1, w));
}

void testImages() {
    const auto picture = [](int w, int h, u8 fill) {
        tw::PixelImage img;
        img.w = w;
        img.h = h;
        img.bgra.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, fill);
        return img;
    };
    ImageStore store;
    CHECK(store.add({}) == 0 && store.add(picture(4097, 1, 1)) == 0 && !store.contains(0) && !store.find(0) &&
          !store.find(-1) && !store.find(12345));
    tw::PixelImage shortOne = picture(10, 10, 1);
    shortOne.bgra.resize(399);
    CHECK(store.add(std::move(shortOne)) == 0);
    const int a = store.add(picture(2, 2, 11));
    CHECK(a >= 1 && store.contains(a) && store.find(a) && store.find(a)->bgra[0] == 11);
    // The number of a picture that has gone finds nothing, also when its place is taken again.
    store.remove(a);
    CHECK(!store.contains(a) && !store.find(a));
    std::vector<int> ids;
    for (int i = 0; i < 1000; ++i) {
        const int id = store.add(picture(2, 2, static_cast<u8>(i)));
        if (id == a || !store.find(id) || store.find(a))
            return void(expect(false, L"no picture answers to the number of another"));
        store.remove(id);
    }
    store.remove(a);
    store.remove(0);
    store.remove(-7);
    // More than are kept: the ones drawn longest ago go, one that is in use stays.
    const int kept = store.add(picture(256, 256, 1));
    for (int i = 0; i < 200; ++i) {
        ids.push_back(store.add(picture(256, 256, 2)));
        if (!store.find(kept))
            return void(expect(false, L"a picture in use stays", format(L"it went with number %d", i)));
    }
    const auto there =
        static_cast<size_t>(std::count_if(ids.begin(), ids.end(), [&](int id) { return store.contains(id); }));
    expect((there + 1) * 256 * 256 * 4 <= ImageStore::kMaxBytes && there >= 32,
           L"all together take no more than they may", format(L"%zu of 200 are left", there));
    CHECK(store.contains(ids.back()) && !store.contains(ids.front()));
}

// ---------------------------------------------------------------- graphs
void testRing() {
    Ring none(0);
    CHECK(none.size() == 0 && none.back() == 0 && none.maxOver(5) == 0);
    none.push(3);
    none.push(4);
    CHECK(none.size() == 1 && none.back() == 4);   // (there is always room for one)
    Ring r(5);
    for (const float v : {1.f, kNoNumber, kInfinity, -kInfinity, 2.f})
        r.push(v);
    CHECK(r.size() == 5 && r.at(0) == 1 && r.at(1) == 0 && r.at(2) == 0 && r.at(3) == 0 && r.back() == 2 &&
          r.maxOver(5) == 2);
    for (int i = 10; i < 20; ++i)
        r.push(static_cast<float>(i));
    CHECK(r.size() == 5 && r.at(0) == 15 && r.back() == 19 && r.maxOver(1) == 19 && r.maxOver(99) == 19 &&
          r.maxOver(0) == 0);
    r.clear();
    CHECK(r.size() == 0 && r.back() == 0);
}

void testAxis() {
    CHECK(Graph::niceCeil(1, 1000) == 1 && Graph::niceCeil(1.01f, 1000) == 2 && Graph::niceCeil(3, 1000) == 5 &&
          Graph::niceCeil(999, 1000) == 1000 && Graph::niceCeil(1500, 1000) == 2000);
    CHECK(Graph::niceCeil(1023, 1024) == 1024 && Graph::niceCeil(1025, 1024) == 2048);
    for (const float v : {0.f, -1.f, kNoNumber, -kInfinity})
        CHECK(Graph::niceCeil(v, 1000) == 1);
    for (const float base : {1000.f, 1024.f, 1.f, 0.f, -1.f, kNoNumber, kInfinity})
        for (const float v : {1e-30f, 1e-9f, 0.3f, 7.f, 1e10f, 1e30f, 3e38f, kInfinity}) {
            const float top = Graph::niceCeil(v, base);
            expect(std::isfinite(top) && top > 0 && (v > 1e30f || top >= v * 0.999f),
                   format(L"the top of an axis for %g in steps of %g", v, base), format(L"%g", top));
        }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"canvas_test",
                    {{L"whole-pixels", L"from coordinates to pixels", testWholePixels},
                     {L"blending", L"runs of pixels", testBlending},
                     {L"shapes", L"rectangles, discs, paths", testShapes},
                     {L"odd-shapes", L"shapes at coordinates that cannot be", testOddShapes},
                     {L"scratch", L"many paths one after the other", testScratch},
                     {L"plan", L"what of a frame has to be copied", testPlan},
                     {L"moves", L"a scrolled list is moved instead", testMoves},
                     {L"drawable", L"text from other programs, as it is shown", testDrawable},
                     {L"cutting", L"where a text may be cut", testCutting},
                     {L"builtin-text", L"the built-in font", testBuiltinText},
                     {L"widths", L"remembered widths of texts", testWidths},
                     {L"images", L"the store of pictures", testImages},
                     {L"ring", L"the samples behind a graph", testRing},
                     {L"axis", L"the top of a graph's axis", testAxis}});
}
