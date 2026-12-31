#include "ui/widget_notices.h"

#include <cmath>

#include "ui/widget.h"

namespace ui {

namespace {
// Tooltips and messages quote names, paths and command lines of other programs, which can be tens
// of thousands of characters long.
constexpr size_t kMaxText = 2000;
void bound(std::wstring& text) {
    if (text.size() <= kMaxText) return;
    text.resize(kMaxText);
    text += L'\u2026';
}

constexpr float kEdge = 4;   // nothing comes closer to the edge of the window
// tooltip
constexpr float kTipMaxW = 520, kTipPadX = 9, kTipPadY = 6;
constexpr float kTipBelow = 20, kTipAbove = 8, kTipRight = 12;   // from the pointer to the box
constexpr float kTipReach = 4;   // how far the pointer may move with the tooltip staying up
// toast
constexpr float kToastSide = 60, kToastH = 36, kToastBottom = 44;
constexpr float kToastIconX = 10, kToastIconW = 20, kToastTextX = 36, kToastPadR = 10, kToastSlack = 6;
constexpr double kToastSeconds = 3, kToastErrorSeconds = 6;
}   // namespace

// ================================================================ Tooltip
void Tooltip::show(std::wstring text, Point at) {
    text_ = std::move(text);
    bound(text_);
    at_ = at;
}

bool Tooltip::hide() {
    const bool was = !text_.empty();
    text_.clear();
    return was;
}

bool Tooltip::leftBehind(Point p) const {
    return std::abs(p.x - at_.x) > kTipReach || std::abs(p.y - at_.y) > kTipReach;
}

void Tooltip::paint(Canvas& c, const Rect& client) const {
    if (text_.empty()) return;
    const Theme& t = c.theme();
    const float maxW = std::max(1.f, std::min(kTipMaxW, client.w - 2 * (kEdge + kTipPadX)));
    // As wide as the longest of its lines.
    float w = 0;
    const std::wstring_view all(text_);
    for (size_t from = 0; from <= all.size();) {
        const size_t end = std::min(all.find(L'\n', from), all.size());
        w = std::max(w, c.textWidth(all.substr(from, end - from), Font::Body));
        from = end + 1;
    }
    const bool wrapped = w > maxW || all.find(L'\n') != std::wstring_view::npos;
    w = std::min(w, maxW);
    const float h = wrapped ? c.textHeightWrapped(all, w + 1, Font::Body) : Canvas::nominalLineHeight(Font::Body);
    Rect box{at_.x + kTipRight, at_.y + kTipBelow, w + 2 * kTipPadX, h + 2 * kTipPadY};
    if (box.r() > client.r() - kEdge) box.x = client.r() - kEdge - box.w;
    if (box.b() > client.b() - kEdge) box.y = at_.y - box.h - kTipAbove;
    box.x = c.snap(std::max(kEdge, box.x));
    box.y = c.snap(std::max(kEdge, box.y));
    drawPopupBox(c, box, PopupLook{.radius = 5, .fill = t.tooltipBg, .border = t.tooltipBorder, .shadow = 0.22f});
    const Rect inner{box.x + kTipPadX, box.y + kTipPadY, w + 1, h + 1};
    if (wrapped)
        c.textWrapped(all, inner, t.text, Font::Body);
    else
        c.text(all, inner, t.text, Font::Body, Align::Left, VAlign::Center, false);
}

// ================================================================ Toast
void Toast::show(std::wstring text, bool error, double now) {
    text_ = std::move(text);
    bound(text_);
    error_ = error;
    until_ = now + (error ? kToastErrorSeconds : kToastSeconds);
}

bool Toast::expire(double now) {
    if (text_.empty() || now < until_) return false;
    text_.clear();
    return true;
}

void Toast::paint(Canvas& c, const Rect& client) const {
    if (text_.empty()) return;
    const Theme& t = c.theme();
    const float textW = std::max(0.f, std::min(c.textWidth(text_, Font::Body), client.w - 2 * kToastSide));
    Rect box{0, 0, kToastTextX + textW + kToastPadR + kToastSlack, kToastH};
    box.x = c.snap(client.cx() - box.w / 2);
    box.y = c.snap(client.b() - box.h - kToastBottom);
    drawPopupBox(c, box, PopupLook{.radius = 8, .fill = t.tooltipBg, .border = t.tooltipBorder});
    c.glyph(error_ ? icon::Error : icon::Accept, Rect{box.x + kToastIconX, box.y, kToastIconW, box.h},
            error_ ? t.critical : t.good, Font::Icon);
    c.text(text_, Rect{box.x + kToastTextX, box.y, box.w - kToastTextX - kToastPadR, box.h}, t.text, Font::Body);
}

}   // namespace ui
