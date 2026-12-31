#include "ui/canvas_builtin_text.h"

#include "ui/builtin_font.h"
#include "ui/canvas_text_units.h"

namespace ui {

namespace {

constexpr size_t kMaxSizes = 12;   // more than one display scale's worth
constexpr int kDrawnAsDots = -1;   // the ellipsis is not in the font: three dots

// Which glyph stands for a character.
int glyphFor(wchar_t ch) {
    if (const int own = builtin::glyphIndex(ch); own >= 0) return own;
    switch (ch) {
        case 0x2026: return kDrawnAsDots;
        case 0x2009:
        case 0x200A:
        case 0x202F: return builtin::glyphIndex(L' ');
        case 0x2013:
        case 0x2014:
        case 0x2212: return builtin::glyphIndex(L'-');
        case 0x2018:
        case 0x2019: return builtin::glyphIndex(L'\'');
        case 0x201C:
        case 0x201D: return builtin::glyphIndex(L'"');
        case 0x2022: return builtin::glyphIndex(0xB7);
        case 0x03A3:
        case 0x2211: return builtin::glyphIndex(L'E');   // the sum sign in front of a total
        case 0x2191: return builtin::glyphIndex(L'^');
        case 0x2193: return builtin::glyphIndex(L'v');
        case 0x2192:
        case 0x2265: return builtin::glyphIndex(L'>');
        case 0x2190:
        case 0x2264: return builtin::glyphIndex(L'<');
        default: return builtin::glyphIndex(L'?');
    }
}

// Fills one cell from the master that is at least as large.
void resample(int index, TextCell cell, bool bold, u8* dst) {
    using namespace builtin;
    using raster::iceil;
    using raster::ifloor;
    const bool big = cell.w > kCellW || cell.h > kCellH;
    const int mw = big ? kBigCellW : kCellW, mh = big ? kBigCellH : kCellH;
    const unsigned char* src =
        big ? (bold ? kBigCoverageBold[index] : kBigCoverage[index]) : (bold ? kCoverageBold[index] : kCoverage[index]);
    const float su = (float)mw / (float)cell.w, sv = (float)mh / (float)cell.h;
    auto at = [&](int ux, int vy) -> float {
        return ux < 0 || vy < 0 || ux >= mw || vy >= mh ? 0.f : (float)src[vy * mw + ux];
    };
    for (int py = 0; py < cell.h; ++py) {
        for (int px = 0; px < cell.w; ++px) {
            float value = 0;
            if (su >= 1.f || sv >= 1.f) {
                // Shrinking: average the master pixels this pixel covers.
                const float ua = (float)px * su, ub = ua + su, va = (float)py * sv, vb = va + sv;
                for (int vy = ifloor(va); vy < iceil(vb); ++vy) {
                    const float wy = std::min(vb, (float)vy + 1.f) - std::max(va, (float)vy);
                    for (int ux = ifloor(ua); ux < iceil(ub); ++ux)
                        value += wy * (std::min(ub, (float)ux + 1.f) - std::max(ua, (float)ux)) * at(ux, vy);
                }
                value /= su * sv;
            } else {
                // Enlarging: interpolate between the four nearest master pixels.
                const float u = ((float)px + 0.5f) * su - 0.5f, v = ((float)py + 0.5f) * sv - 0.5f;
                const int u0 = ifloor(u), v0 = ifloor(v);
                const float fu = u - (float)u0, fv = v - (float)v0;
                value = (at(u0, v0) * (1 - fu) + at(u0 + 1, v0) * fu) * (1 - fv) +
                        (at(u0, v0 + 1) * (1 - fu) + at(u0 + 1, v0 + 1) * fu) * fv;
            }
            dst[py * cell.w + px] = (u8)std::clamp(value + 0.5f, 0.f, 255.f);
        }
    }
}

}   // namespace

TextCell builtinCell(int px) {
    // Close to the size the glyphs were drawn at: use them pixel for pixel, which keeps small text
    // sharp. Larger sizes are scaled.
    constexpr int kDrawnAt = 12;
    if (px >= 10 && px <= 14) return {builtin::kCellW, builtin::kCellH};
    return {std::max(4, raster::iround((float)px * builtin::kCellW / kDrawnAt)),
            std::max(8, raster::iround((float)px * builtin::kCellH / kDrawnAt))};
}

const u8* BuiltinGlyphs::glyph(int index, TextCell cell, bool bold) {
    using namespace builtin;
    if (cell.w == kCellW && cell.h == kCellH) return bold ? kCoverageBold[index] : kCoverage[index];
    if (cell.w == kBigCellW && cell.h == kBigCellH) return bold ? kBigCoverageBold[index] : kBigCoverage[index];
    const size_t cellBytes = (size_t)cell.w * (size_t)cell.h;
    Size* size = nullptr;
    for (Size& s : sizes_)
        if (s.cell.w == cell.w && s.cell.h == cell.h && s.bold == bold) size = &s;
    if (!size) {
        // Complete before it is listed: running out of memory in between must leave no half of one behind.
        Size fresh;
        fresh.cell = cell;
        fresh.bold = bold;
        fresh.coverage.assign(kGlyphs * cellBytes, 0);
        fresh.ready.assign((size_t)kGlyphs, 0);
        if (sizes_.size() < kMaxSizes) {
            sizes_.push_back(std::move(fresh));
            size = &sizes_.back();
        } else {
            size = &*std::min_element(sizes_.begin(), sizes_.end(),
                                      [](const Size& a, const Size& b) { return a.lastUsed < b.lastUsed; });
            *size = std::move(fresh);
        }
    }
    size->lastUsed = ++clock_;
    u8* dst = size->coverage.data() + (size_t)index * cellBytes;
    if (!size->ready[(size_t)index]) {
        resample(index, cell, bold, dst);
        size->ready[(size_t)index] = 1;
    }
    return dst;
}

void drawBuiltinLine(const raster::Target& to, BuiltinGlyphs& glyphs, std::wstring_view s, int x, int y, TextCell cell,
                     bool bold, u32 rgb, u32 a256) {
    const raster::Clip& clip = to.clip;
    const int y0 = std::max(y, clip.t), y1 = std::min(y + cell.h, clip.b);
    if (!to.px || clip.empty() || y1 <= y0) return;
    for (size_t i = 0; i < s.size(); ++i) {
        const int gx = x + (int)i * cell.w;
        if (gx >= clip.r) break;
        if (gx + cell.w <= clip.l || s[i] == L' ') continue;
        // one character in two units: one '?'
        if (i && IS_LOW_SURROGATE(s[i]) && IS_HIGH_SURROGATE(s[i - 1])) continue;
        const int index = glyphFor(s[i]);
        if (index == kDrawnAsDots) {   // on the baseline
            const int dot = std::max(1, cell.w / 7), by = y + cell.h * 11 / 16;
            for (int k = 0; k < 3; ++k) {
                const float dx = (float)gx + (float)cell.w * (0.14f + 0.29f * (float)k);
                raster::rect(to, dx, (float)by, dx + (float)dot, (float)(by + dot), rgb, a256);
            }
            continue;
        }
        const u8* glyph = glyphs.glyph(index, cell, bold);
        const int x0 = std::max(gx, clip.l), x1 = std::min(gx + cell.w, clip.r);
        for (int py = y0; py < y1; ++py) {
            u32* row = to.row(py);
            const u8* coverage = glyph + (size_t)(py - y) * (size_t)cell.w;
            for (int px = x0; px < x1; ++px) {
                const u32 c = coverage[px - gx];
                if (c) raster::blendPx(row[px], rgb, c >= 255 ? a256 : (a256 * c + 127) / 255);
            }
        }
    }
}

void wrapBuiltinText(std::wstring_view s, int cols, std::vector<std::wstring_view>& lines) {
    lines.clear();
    const size_t width = (size_t)std::max(1, cols);
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t end = std::min(s.find(L'\n', pos), s.size());
        std::wstring_view para = s.substr(pos, end - pos);
        if (!para.empty() && para.back() == L'\r') para.remove_suffix(1);
        if (para.empty()) lines.push_back(para);
        while (!para.empty()) {
            if (para.size() <= width) {
                lines.push_back(para);
                break;
            }
            size_t cut = para.rfind(L' ', width);
            if (cut == std::wstring_view::npos || cut == 0) cut = textCut(para, width);
            if (cut == 0) cut = width;   // a single character wider than the line
            lines.push_back(para.substr(0, cut));
            para.remove_prefix(cut);
            while (!para.empty() && para.front() == L' ')
                para.remove_prefix(1);
        }
        if (end == s.size()) break;
        pos = end + 1;
    }
}

}   // namespace ui
