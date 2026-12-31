// The part of Canvas that draws and measures text: with GDI, or with the built-in font.
#include "ui/canvas.h"

#include "ui/canvas_builtin_text.h"
#include "ui/canvas_context.h"
#include "ui/canvas_fallback_icons.h"
#include "ui/canvas_text_units.h"

namespace ui {

using raster::iceil;
using raster::ifloor;
using raster::iround;
using raster::toA256;
using raster::toRgb;

namespace {

constexpr wchar_t kEllipsis = 0x2026;
constexpr float kOpaque = 0.995f;   // ink from this opacity on is drawn as if it had no transparency at all

// Adds the time between here and the end of the scope to `total`.
class Stopwatch {
public:
    explicit Stopwatch(double& total) : total_(total), from_(tw::monotonicSeconds()) {}
    ~Stopwatch() { total_ += tw::monotonicSeconds() - from_; }
    Stopwatch(const Stopwatch&) = delete;
    Stopwatch& operator=(const Stopwatch&) = delete;

private:
    double& total_;
    double from_;
};

}   // namespace

float Canvas::nominalLineHeight(Font f) {
    return std::ceil(specOf(f).size * 1.36f);
}

// ================================================================ fonts
void Canvas::releaseFonts() {
    for (HDC dc : {dib_.dc(), measureDc_.get()})
        if (dc) SelectObject(dc, GetStockObject(SYSTEM_FONT));   // a font in use cannot be deleted
    for (FontSlot& s : fonts_)
        s = FontSlot{};
    currentFont_ = nullptr;
    widths_.clear();
}

HDC Canvas::textDc() {
    if (dib_) return dib_.dc();
    if (!measureDc_ && usesGdi()) {   // measuring before the first frame
        if (context_.seam().provides(Facility::Gdi)) measureDc_.reset(CreateCompatibleDC(nullptr));
        if (!measureDc_) loseGdi();
    }
    return measureDc_.get();
}

// Leaves the slot without a font when there is no icon font to be had, and when GDI fails.
void Canvas::makeFont(FontSlot& slot, Font f) {
    slot.tried = true;
    const FontSpec spec = specOf(f);
    const FontFamilies& families = context_.families();
    const std::wstring& name = spec.family == FontFamily::Text   ? families.textFamily
                               : spec.family == FontFamily::Mono ? families.monoFamily
                                                                 : families.iconFamily;
    if (name.empty()) return;
    const HDC dc = textDc();
    if (!dc) return;
    LOGFONTW lf{};
    lf.lfHeight = -std::max(1, iround(spec.size * scale_));
    lf.lfWeight = spec.weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = greyscaleText_ ? (BYTE)ANTIALIASED_QUALITY : context_.smoothing();
    wcsncpy_s(lf.lfFaceName, name.c_str(), _TRUNCATE);
    GdiObject<HFONT> font(context_.seam().provides(Facility::Gdi) ? CreateFontIndirectW(&lf) : nullptr);
    const HGDIOBJ before = font ? SelectObject(dc, font.get()) : nullptr;
    TEXTMETRICW tm{};
    SIZE ellipsis{};
    if (!before || !GetTextMetricsW(dc, &tm) || tm.tmHeight <= 0 ||
        !GetTextExtentPoint32W(dc, &kEllipsis, 1, &ellipsis)) {
        // A font that cannot even be measured is no use: everything is drawn without GDI from here on.
        if (before) SelectObject(dc, before);
        loseGdi();
        return;
    }
    slot.font = std::move(font);
    slot.height = tm.tmHeight;
    slot.ellipsis = ellipsis.cx;
    currentFont_ = slot.font.get();
}

bool Canvas::selectFont(Font f) {
    // the drawing mode or the smoothing changed: fonts and widths are different now
    if (seenGeneration_ != context_.generation()) {
        releaseFonts();
        seenGeneration_ = context_.generation();
    }
    if (!usesGdi()) return false;
    FontSlot& slot = fonts_[(int)f];
    if (!slot.tried) makeFont(slot, f);
    if (!slot.font) return false;
    const HDC dc = textDc();
    if (!dc) return false;
    if (currentFont_ != slot.font.get()) {
        if (!SelectObject(dc, slot.font.get())) {
            gdiCallFailed();
            return false;
        }
        currentFont_ = slot.font.get();
    }
    return true;
}

// The cell the built-in font uses for this font. A symbol gets a square one.
TextCell Canvas::cellOf(Font f) const {
    const FontSpec spec = specOf(f);
    const int px = std::max(1, iround(spec.size * scale_));
    return spec.family == FontFamily::Icons ? TextCell{px, px} : builtinCell(px);
}

// ================================================================ where text goes
Canvas::TextArea Canvas::textArea(const Rect& r) const {
    TextArea area{r.x * scale_, r.y * scale_, r.r() * scale_, r.b() * scale_, {}};
    area.clip = raster::Clip{ifloor(area.x0), ifloor(area.y0), iceil(area.x1), iceil(area.y1)}.within(clip_);
    return area;
}

int Canvas::TextArea::left(Align a, int textWidth) const {
    if (a == Align::Left) return iround(x0);
    if (a == Align::Center) return iround(x0 + (x1 - x0 - (float)textWidth) / 2);
    return iround(x1) - textWidth;
}

int Canvas::TextArea::top(VAlign v, int textHeight) const {
    if (v == VAlign::Top) return iround(y0);
    if (v == VAlign::Center) return iround(y0 + (y1 - y0 - (float)textHeight) / 2);
    return iround(y1) - textHeight;
}

// ================================================================ one line
void Canvas::text(std::wstring_view s, const Rect& r, Color c, Font f, Align a, VAlign v, bool ellipsis) {
    if (!pixels_ || s.empty() || !(r.w > 0) || !(r.h > 0) || !(c.a > 0)) return;
    const TextArea area = textArea(r);
    if (area.clip.empty()) return;
    const Stopwatch timer(textSeconds_);
    if (selectFont(f) && dib_) {
        if (gdiLine(s, area, c, f, a, v, ellipsis)) return;
        gdiCallFailed();   // and this line comes from the built-in font
    }
    builtinLine(s, area, c, f, a, v, ellipsis);
}

// Makes the line what is really drawn: cleaned of what cannot be shown, and cut to `room` pixels
// with an ellipsis if that is asked for and needed. `width` is how wide that comes out. False when
// GDI does not answer.
bool Canvas::fitLine(std::wstring_view& s, int room, bool ellipsis, int ellipsisWidth, int& width) {
    const size_t all = s.size();
    // Letters are at least a pixel wide: of a text that will be cut, only as many as there are
    // pixels have to be looked at. A command line can be thirty thousand characters long.
    size_t look = std::min(all, kMaxRun);
    if (ellipsis) look = std::min(look, (size_t)room + 1);
    if (look < all) look = std::max<size_t>(1, textCut(s, look));
    s = drawableText(s.substr(0, look), scratch_);
    const HDC dc = dib_.dc();
    int fit = 0;
    SIZE size{};
    if (!GetTextExtentExPointW(dc, s.data(), (int)s.size(), room, &fit, nullptr, &size)) return false;
    width = size.cx;
    if (!ellipsis || (fit >= (int)s.size() && look == all)) return true;

    size_t k = (size_t)std::clamp(fit, 0, (int)s.size());
    width = 0;
    if (k > 0) {
        if (charEnds_.size() < k) charEnds_.resize(k + 64);
        if (!GetTextExtentExPointW(dc, s.data(), (int)k, 0, nullptr, charEnds_.data(), &size)) return false;
        while (k > 0 && charEnds_[k - 1] + ellipsisWidth > room)
            --k;
        k = textCut(s, k);
        while (k > 0 && s[k - 1] == L' ')
            --k;
        if (k > 0) width = charEnds_[k - 1];
    }
    width += ellipsisWidth;
    if (s.data() == scratch_.data())
        scratch_.resize(k);
    else
        scratch_.assign(s.data(), k);
    scratch_.push_back(kEllipsis);
    s = scratch_;
    return true;
}

bool Canvas::gdiLine(std::wstring_view s, const TextArea& area, Color c, Font f, Align a, VAlign v, bool ellipsis) {
    const int height = fonts_[(int)f].height;
    int width = 0;
    if (!fitLine(s, area.width(), ellipsis, fonts_[(int)f].ellipsis, width)) return false;
    const int x = area.left(a, width), y = area.top(v, height);
    setInk(c);
    if (c.a >= kOpaque) {
        const RECT rc{area.clip.l, area.clip.t, area.clip.r, area.clip.b};
        return ExtTextOutW(dib_.dc(), x, y, ETO_CLIPPED, &rc, s.data(), (UINT)s.size(), nullptr) != FALSE;
    }
    // GDI draws opaque ink only. What it draws over is kept, and the result faded back towards it.
    // Letters can lean a little out of the width they were measured at.
    const raster::Clip touched = area.clip.within({x - height, area.clip.t, x + width + height, area.clip.b});
    if (touched.empty()) return true;
    keepUnder(touched);
    const RECT rc{touched.l, touched.t, touched.r, touched.b};
    if (!ExtTextOutW(dib_.dc(), x, y, ETO_CLIPPED, &rc, s.data(), (UINT)s.size(), nullptr)) return false;
    fadeToUnder(touched, toA256(c.a));
    return true;
}

void Canvas::setInk(Color c) {
    const COLORREF ink = c.colorref();
    if (ink == currentInk_) return;
    SetTextColor(dib_.dc(), ink);
    currentInk_ = ink;
}

void Canvas::keepUnder(const raster::Clip& area) {
    const size_t w = (size_t)(area.r - area.l), h = (size_t)(area.b - area.t);
    if (under_.size() < w * h) under_.resize(w * h);
    for (size_t y = 0; y < h; ++y)
        memcpy(under_.data() + y * w, pixels_ + ((size_t)area.t + y) * w_ + area.l, w * sizeof(u32));
}

void Canvas::fadeToUnder(const raster::Clip& area, u32 a256) {
    const u32* under = under_.data();
    for (int y = area.t; y < area.b; ++y) {
        u32* row = pixels_ + (size_t)y * w_;
        for (int x = area.l; x < area.r; ++x, ++under) {
            if (row[x] == *under) continue;
            u32 mixed = *under;
            raster::blendPx(mixed, row[x] & 0x00FFFFFF, a256);
            row[x] = mixed;
        }
    }
}

void Canvas::builtinLine(std::wstring_view s, const TextArea& area, Color c, Font f, Align a, VAlign v, bool ellipsis) {
    const FontSpec spec = specOf(f);
    if (spec.family == FontFamily::Icons) {   // each character is a symbol
        if (s.size() == 1)
            drawFallbackIcon(rasterizer_, target(), s[0], (area.x0 + area.x1) / 2, (area.y0 + area.y1) / 2,
                             spec.size * scale_, toRgb(c), toA256(c.a));
        return;
    }
    const TextCell cell = cellOf(f);
    const size_t cells = (size_t)(area.width() / cell.w);
    size_t n = std::min(s.size(), kMaxRun);
    const bool cut = ellipsis && (n > cells || n < s.size());
    if (cut) n = std::min(n, cells ? cells - 1 : 0);
    n = textCut(s, n);
    if (cut)
        while (n > 0 && s[n - 1] == L' ')
            --n;
    s = drawableText(s.substr(0, n), scratch_);
    const int width = (int)(n + (cut ? 1 : 0)) * cell.w;
    const int x = area.left(a, width), y = area.top(v, cell.h);
    raster::Target to = target();
    to.clip = area.clip;
    drawBuiltinLine(to, context_.glyphs, s, x, y, cell, spec.bold(), toRgb(c), toA256(c.a));
    if (cut)
        drawBuiltinLine(to, context_.glyphs, {&kEllipsis, 1}, x + (int)n * cell.w, y, cell, false, toRgb(c),
                        toA256(c.a));
}

// ================================================================ several lines
void Canvas::textWrapped(std::wstring_view s, const Rect& r, Color c, Font f, Align a) {
    if (!pixels_ || s.empty() || !(r.w > 0) || !(r.h > 0) || !(c.a > 0)) return;
    const TextArea area = textArea(r);
    if (area.clip.empty()) return;
    const Stopwatch timer(textSeconds_);
    s = drawableText(s.substr(0, textCut(s, kMaxWrapped)), scratch_, LineBreaks::Kept);
    if (selectFont(f) && dib_) {
        if (gdiWrapped(s, area, c, a)) return;
        gdiCallFailed();
    }
    builtinWrapped(s, area, c, f, a);
}

namespace {
constexpr UINT kWrapping = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
}

bool Canvas::gdiWrapped(std::wstring_view s, const TextArea& area, Color c, Align a) {
    setInk(c);
    const bool faded = c.a < kOpaque;
    if (faded) keepUnder(area.clip);
    RECT rc{iround(area.x0), iround(area.y0), iround(area.x1), iround(area.y1)};
    {
        const DcState state(dib_.dc());
        IntersectClipRect(dib_.dc(), area.clip.l, area.clip.t, area.clip.r, area.clip.b);
        if (!DrawTextW(dib_.dc(), s.data(), (int)s.size(), &rc,
                       kWrapping | (a == Align::Left     ? DT_LEFT
                                    : a == Align::Center ? DT_CENTER
                                                         : DT_RIGHT)))
            return false;
    }
    if (faded) fadeToUnder(area.clip, toA256(c.a));
    return true;
}

void Canvas::builtinWrapped(std::wstring_view s, const TextArea& area, Color c, Font f, Align a) {
    const TextCell cell = cellOf(f);
    const bool bold = specOf(f).bold();
    wrapBuiltinText(s, area.width() / cell.w, lines_);
    raster::Target to = target();
    to.clip = area.clip;
    int y = iround(area.y0);
    for (const std::wstring_view line : lines_) {
        drawBuiltinLine(to, context_.glyphs, line, area.left(a, (int)line.size() * cell.w), y, cell, bold, toRgb(c),
                        toA256(c.a));
        y += cell.h;
        if (y >= area.clip.b) break;
    }
}

// ================================================================ measuring
float Canvas::textWidth(std::wstring_view s, Font f) {
    s = s.substr(0, textCut(s, kMaxRun));
    if (s.empty()) return 0;
    const bool gdi = selectFont(f);   // (first: it forgets widths that no longer hold)
    const u64 key = WidthCache::keyOf(s, f);
    float width = 0;
    if (widths_.find(s, f, key, width)) return width;
    if (gdi) {
        const std::wstring_view shown = drawableText(s, scratch_);
        SIZE size{};
        if (!GetTextExtentPoint32W(textDc(), shown.data(), (int)shown.size(), &size)) {
            gdiCallFailed();
            return std::ceil((float)s.size() * (float)cellOf(f).w / scale_);   // a guess, and not kept
        }
        width = std::ceil((float)size.cx / scale_);
    } else {
        width = std::ceil((float)s.size() * (float)cellOf(f).w / scale_);
    }
    widths_.add(s, f, key, width);
    return width;
}

float Canvas::textHeightWrapped(std::wstring_view s, float width, Font f) {
    if (s.empty()) return 0;
    const int room = std::max(1, iround(width * scale_));
    s = drawableText(s.substr(0, textCut(s, kMaxWrapped)), scratch_, LineBreaks::Kept);
    if (selectFont(f)) {
        RECT rc{0, 0, room, 0};
        if (DrawTextW(textDc(), s.data(), (int)s.size(), &rc, DT_CALCRECT | kWrapping))
            return std::ceil((float)rc.bottom / scale_);
        gdiCallFailed();
    }
    const TextCell cell = cellOf(f);
    wrapBuiltinText(s, room / cell.w, lines_);
    return std::ceil((float)lines_.size() * (float)cell.h / scale_);
}

// ================================================================ symbols
// Drawn by hand without an icon font, and when the icon font lacks just this one.
void Canvas::glyph(wchar_t icon, const Rect& r, Color c, Font f) {
    if (!pixels_ || !(c.a > 0)) return;
    if (!selectFont(f) || !dib_ || context_.families().missingIcons.find(icon) != std::wstring::npos) {
        drawnSymbol(icon, r, c, f);
        return;
    }
    text(std::wstring_view(&icon, 1), r, c, f, Align::Center, VAlign::Center, false);
}

void Canvas::drawnSymbol(wchar_t icon, const Rect& r, Color c, Font f) {
    drawFallbackIcon(rasterizer_, target(), icon, r.cx() * scale_, r.cy() * scale_, specOf(f).size * scale_, toRgb(c),
                     toA256(c.a));
}

}   // namespace ui
