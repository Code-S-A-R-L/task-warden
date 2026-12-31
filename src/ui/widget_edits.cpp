#include "ui/widget_edits.h"

#include <cmath>

#include "ui/canvas_context.h"

namespace ui {

namespace {
constexpr float kFontSize = 12;            // Font::Body, whose text the controls stand in for (DIPs)
constexpr float kLineHeightUnknown = 16;   // when Windows will not measure the font
}   // namespace

HFONT EditSupport::font(float scale) {
    if (!font_) {
        // (DEFAULT_QUALITY: smoothed the way the user has chosen in Windows, as in other programs.)
        font_.reset(CreateFontW(-(int)std::lround(kFontSize * scale), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                                DEFAULT_PITCH | FF_DONTCARE, graphics_.families().textFamily.c_str()));
        lineHeight_ = 0;
    }
    return font_.get();
}

int EditSupport::lineHeight(float scale) {
    if (font(scale) && !lineHeight_) {
        if (const MemoryDc dc(CreateCompatibleDC(nullptr)); dc) {
            const HGDIOBJ before = SelectObject(dc.get(), font_.get());
            TEXTMETRICW tm{};
            if (GetTextMetricsW(dc.get(), &tm)) lineHeight_ = tm.tmHeight;
            SelectObject(dc.get(), before);
        }
    }
    return lineHeight_ > 0 ? lineHeight_ : (int)std::lround(kLineHeightUnknown * scale);
}

HBRUSH EditSupport::brush(Color c) {
    const COLORREF wanted = c.colorref();
    // One brush is enough: every box has the same background, which changes only with the theme.
    if (!brush_ || brushColor_ != wanted) brush_.reset(CreateSolidBrush(wanted));
    brushColor_ = wanted;
    return brush_.get();
}

OwnedFont EditSupport::retireFont() {
    lineHeight_ = 0;
    return std::move(font_);
}

void EditSupport::add(HWND edit, EditHost* host) {
    hosted_.push_back(Hosted{edit, host});
}

void EditSupport::remove(EditHost* host) {
    std::erase_if(hosted_, [&](const Hosted& h) { return h.host == host; });
    std::erase_if(shown_, [&](const Shown& s) { return s.host == host; });
}

EditHost* EditSupport::hostOf(HWND edit) const {
    if (!edit) return nullptr;
    for (const Hosted& h : hosted_)
        if (h.edit == edit) return h.host;
    return nullptr;
}

void EditSupport::endFrame() {
    // (By index, and with copies: a control that is made, or that turns out not to be needed any
    // more, changes these lists.)
    for (size_t i = 0; i < shown_.size(); ++i) {
        const Shown s = shown_[i];
        s.host->placeEdit(&s.textPx);
    }
    for (size_t i = hosted_.size(); i-- > 0;) {
        if (i >= hosted_.size()) continue;
        EditHost* host = hosted_[i].host;
        const bool shown = std::any_of(shown_.begin(), shown_.end(), [&](const Shown& s) { return s.host == host; });
        if (!shown) host->placeEdit(nullptr);
    }
}

}   // namespace ui
