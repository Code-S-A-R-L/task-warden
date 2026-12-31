#include "ui/controls.h"

#include <cmath>

#include "ui/controls_words.h"

namespace ui {

// ================================================================ Button
namespace {
// Measures shared by measuring a button and drawing it (DIPs).
constexpr float kBtnGlyph = 14, kBtnGap = 7;   // the icon, and the space between it and the caption
constexpr float kBtnChevron = 14, kBtnChevronPad = 3;
constexpr float kBtnPad = 22, kBtnIconPad = 14;   // left and right together: with a caption, with an icon alone
constexpr float kBtnRadius = 5;
// how far outside it the outline goes: there it is seen beside any colour a button can have
constexpr float kCueOutside = 3;
}   // namespace

// (Pages set these with every sample, whether or not anything is different: only a change is worth a
// frame.)
void Button::setText(std::wstring t) {
    if (text_ == t) return;
    text_ = std::move(t);
    invalidate();
}

void Button::setGlyph(wchar_t g) {
    if (glyph_ == g) return;
    glyph_ = g;
    invalidate();
}

void Button::setStyle(Style s) {
    if (style_ == s) return;
    style_ = s;
    invalidate();
}

void Button::setChecked(bool on) {
    toggles_ = true;
    if (checked_ == on) return;
    checked_ = on;
    accessChanged(AccessChange::Checked);
    invalidate();
}

float Button::shrink(Canvas& c, ShrinkStep step, float width, float) {
    if (step != ShrinkStep::Caption || !glyph || !captioned()) return 0;
    compact_ = true;
    return std::max(0.f, width - preferredWidth(c));
}

float Button::preferredWidth(Canvas& c) const {
    float w = 0;
    if (glyph) w += kBtnGlyph;
    if (captioned()) w += c.textWidth(text, Font::Body) + (glyph ? kBtnGap : 0);
    if (dropdown) w += kBtnChevron;
    return std::ceil(w + (captioned() ? kBtnPad : kBtnIconPad));
}

void Button::paint(Canvas& c) {
    const Theme& t = c.theme();
    const bool hot = enabled && (isHovered() || pressed_);
    const Rect r = bounds;
    Color fg = enabled ? t.text : t.text3;
    switch (style) {
        case Style::Standard:
            c.fillRound(r, kBtnRadius, t.raised);
            if (checked) c.fillRound(r, kBtnRadius, t.selection);
            if (hot) c.fillRound(r, kBtnRadius, pressed_ ? t.pressed : t.hover);
            c.strokeRound(r, kBtnRadius, t.border, 1);
            break;
        case Style::Accent:
            c.fillRound(r, kBtnRadius, enabled ? (hot ? t.accentHover : t.accent) : t.raised);
            if (!enabled) c.strokeRound(r, kBtnRadius, t.border, 1);
            fg = enabled ? t.onAccent : t.text3;
            break;
        case Style::Subtle:
            if (checked) c.fillRound(r, kBtnRadius, t.selection);
            if (hot) c.fillRound(r, kBtnRadius, pressed_ ? t.pressed : t.hover);
            if (!checked && enabled) fg = hot ? t.text : t.text2;
            break;
        case Style::Danger:
            c.fillRound(r, kBtnRadius, hot ? t.critical : t.raised);
            if (!hot) c.strokeRound(r, kBtnRadius, t.border, 1);
            fg = !enabled ? t.text3 : hot ? Color::hex(0xffffff) : t.text;
            break;
    }
    const float textW = captioned() ? c.textWidth(text, Font::Body) : 0.f;
    const float iconW = glyph ? kBtnGlyph : 0.f;
    const float gap = (glyph && captioned()) ? kBtnGap : 0.f;
    const float chevronW = dropdown ? kBtnChevron : 0.f;
    float x = c.snap(r.x + (r.w - (iconW + gap + textW + chevronW)) / 2);
    if (glyph) {
        c.glyph(glyph, Rect{x, r.y, iconW, r.h}, fg, Font::IconSmall);
        x += iconW + gap;
    }
    if (captioned()) {
        c.text(text, Rect{x, r.y, textW + 2, r.h - 1}, fg, Font::Body, Align::Left, VAlign::Center, false);
        x += textW;
    }
    if (dropdown)
        c.glyph(icon::ChevronDown, Rect{x + kBtnChevronPad, r.y + 1, kBtnChevron - kBtnChevronPad, r.h}, fg.fade(0.8f),
                Font::IconTiny);
}

bool Button::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    pressed_ = true;
    invalidate();
    return true;
}

void Button::onMouseUp(const MouseEvent& e) {
    const bool click = pressed_ && enabled && e.button == MouseButton::Left && bounds.contains(e.pos);
    pressed_ = false;
    invalidate();
    if (click) fire(onClick);
}

void Button::onCaptureLost() {
    pressed_ = false;
    invalidate();
}

void Button::press() {
    if (isEnabledInTree()) fire(onClick);
}

bool Button::onKey(const KeyEvent& e) {
    if ((e.vk != VK_SPACE && e.vk != VK_RETURN) || e.mods.ctrl || e.mods.alt) return false;
    // A key that is merely still held down presses nothing: the Enter that opened a dialog must not
    // answer it as well.
    if (!e.repeat) press();   // (last: it may be the end of this widget)
    return true;
}

FocusCue Button::focusCue() const {
    return FocusCue{bounds.inset(-kCueOutside), kBtnRadius + kCueOutside};
}

void Button::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty())
        out.name = text.empty() ? withoutAside(tip) : text;
    else if (!text.empty())
        out.name += L": " + text;   // ("Update speed: 1 s")
    out.help = tip;
    if (toggles_)
        out.checked = checked;
    else
        out.pressable = true;
}

void Button::act(PartAction what) {
    if (what == PartAction::Press)
        press();
    else
        Widget::act(what);
}

// ================================================================ Segmented
namespace {
constexpr float kSegInset = 2;   // from the outline to the options
constexpr float kSegPad = 10, kSegGlyph = 14, kSegGap = 6;
constexpr float kSegRadius = 6, kSegInnerRadius = 4;
}   // namespace

void Segmented::select(int index) {
    if (index == selected_) return;
    selected_ = index;
    accessChanged(AccessChange::Selection);
    invalidate();
}

void Segmented::describeItem(int index, Item& out) const {
    const Option& o = options[(size_t)index];
    out.name = o.text.empty() ? withoutAside(o.tip) : o.text;
    out.id = o.id;
    out.help = o.tip;
    out.selected = index == selected;
    if (Window* w = window())
        eachOption(w->canvas(), [&](int i, const Rect& seg) {
            if (i == index) out.bounds = seg;
        });
}

void Segmented::chooseItem(int index) {
    if (index == selected) return;
    select(index);
    fire(onChange, index);
}

bool Segmented::canCompact() const {
    for (auto& o : options)
        if (!o.glyph) return false;
    return !options.empty();
}

float Segmented::shrink(Canvas& c, ShrinkStep step, float width, float) {
    if (step != ShrinkStep::Choices || compact_ || !canCompact()) return 0;
    compact_ = true;
    return std::max(0.f, width - preferredWidth(c));
}

float Segmented::optionWidth(Canvas& c, const Option& o) const {
    float w = 2 * kSegPad;
    if (o.glyph) w += kSegGlyph;
    if (captioned(o)) w += c.textWidth(o.text, Font::Body) + (o.glyph ? kSegGap : 0);
    return std::ceil(w);
}

template <class F>
void Segmented::eachOption(Canvas& c, F&& f) const {
    float x = bounds.x + kSegInset;
    for (int i = 0; i < (int)options.size(); ++i) {
        const float w = optionWidth(c, options[(size_t)i]);
        f(i, Rect{x, bounds.y + kSegInset, w, bounds.h - 2 * kSegInset});
        x += w;
    }
}

float Segmented::preferredWidth(Canvas& c) const {
    float w = 2 * kSegInset;
    for (auto& o : options)
        w += optionWidth(c, o);
    return w;
}

void Segmented::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fillRound(bounds, kSegRadius, t.raised);
    c.strokeRound(bounds, kSegRadius, t.border, 1);
    eachOption(c, [&](int i, const Rect& seg) {
        const Option& o = options[(size_t)i];
        const bool sel = i == selected;
        if (sel) {
            c.fillRound(seg, kSegInnerRadius, t.dark ? Color::hex(0x3b3b3b) : Color::hex(0xffffff));
            if (!t.dark) c.strokeRound(seg, kSegInnerRadius, t.border, 1);
        } else if (i == hot_) {
            c.fillRound(seg, kSegInnerRadius, t.hover);
        }
        const Color fg = sel ? t.text : t.text2;
        float x = seg.x + kSegPad;
        if (o.glyph) {
            c.glyph(o.glyph, Rect{x, seg.y, kSegGlyph, seg.h}, fg, Font::IconSmall);
            x += kSegGlyph + kSegGap;
        }
        if (captioned(o))
            c.text(o.text, Rect{x, seg.y, seg.r() - x, seg.h - 1}, fg, Font::Body, Align::Left, VAlign::Center, false);
    });
}

int Segmented::indexAt(Point p) const {
    Window* w = window();
    if (!w || !bounds.contains(p)) return -1;
    int at = -1;
    eachOption(w->canvas(), [&](int i, const Rect& seg) {
        if (p.x >= seg.x && p.x < seg.r()) at = i;
    });
    return at;
}

bool Segmented::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    if (const int i = indexAt(e.pos); i >= 0) chooseItem(i);
    return true;
}

void Segmented::onMouseMove(const MouseEvent& e) {
    const int i = indexAt(e.pos);
    if (i != hot_) {
        hot_ = i;
        invalidate();
    }
}

std::wstring Segmented::tooltip(Point p) {
    const int i = indexAt(p);
    if (i < 0) return {};
    const Option& o = options[(size_t)i];
    // captions are hidden: name the option
    if (compact_ && !o.text.empty()) return o.tip.empty() ? o.text : o.text + L"\n" + o.tip;
    return o.tip;
}

// ================================================================ TabBar
namespace {
constexpr float kTabPad = 24, kTabGap = 2;   // around a caption (both sides together), between tabs
constexpr float kTabMark = 3, kTabMarkInset = 10;
}   // namespace

void TabBar::select(int index) {
    if (index == selected_) return;
    selected_ = index;
    accessChanged(AccessChange::Selection);
    invalidate();
}

void TabBar::describeItem(int index, Item& out) const {
    out.name = tabs[(size_t)index];
    if ((size_t)index < ids.size()) out.id = ids[(size_t)index];
    out.selected = index == selected;
    if (Window* w = window())
        eachTab(w->canvas(), [&](int i, const Rect& r) {
            if (i == index) out.bounds = r;
        });
}

void TabBar::chooseItem(int index) {
    if (index == selected) return;
    select(index);
    fire(onChange, index);
}

template <class F>
void TabBar::eachTab(Canvas& c, F&& f) const {
    float x = bounds.x;
    for (int i = 0; i < (int)tabs.size(); ++i) {
        const float w = c.textWidth(tabs[(size_t)i], i == selected ? Font::BodyBold : Font::Body) + kTabPad;
        f(i, Rect{x, bounds.y, w, bounds.h});
        x += w + kTabGap;
    }
}

void TabBar::paint(Canvas& c) {
    const Theme& t = c.theme();
    eachTab(c, [&](int i, const Rect& r) {
        const bool sel = i == selected;
        if (i == hot_ && !sel) c.fillRound(r.inset(2, 4), 4, t.hover);
        c.text(tabs[(size_t)i], r, sel || i == hot_ ? t.text : t.text2, sel ? Font::BodyBold : Font::Body,
               Align::Center, VAlign::Center, false);
        if (sel)
            c.fillRound(Rect{r.x + kTabMarkInset, r.b() - kTabMark, r.w - 2 * kTabMarkInset, kTabMark}, kTabMark / 2,
                        t.accent);
    });
}

int TabBar::indexAt(Point p) const {
    Window* w = window();
    if (!w) return -1;
    int at = -1;
    eachTab(w->canvas(), [&](int i, const Rect& r) {
        if (r.contains(p)) at = i;
    });
    return at;
}

bool TabBar::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    const int i = indexAt(e.pos);
    if (i >= 0) chooseItem(i);
    return i >= 0;
}

void TabBar::onMouseMove(const MouseEvent& e) {
    const int i = indexAt(e.pos);
    if (i != hot_) {
        hot_ = i;
        invalidate();
    }
}

// ================================================================ ScrollBar
namespace {
constexpr float kMinThumb = 28;
// how thick it is drawn, and its distance from the edges
constexpr float kThumbThin = 3, kThumbHot = 7, kThumbEdge = 2;
constexpr double kPageShare = 0.9;   // of what can be seen: how far a click beside the thumb goes
constexpr double kLineShare = 0.1;   // ... and an arrow key
}   // namespace

void ScrollBar::setRange(double content, double viewport, double pos) {
    content_ = content;
    viewport_ = viewport;
    pos_ = pos;
}

ScrollBar::Thumb ScrollBar::thumb() const {
    Thumb t;
    if (!needed()) return t;
    const float track = vertical_ ? bounds.h : bounds.w;
    t.length = std::min(track, std::max(kMinThumb, (float)(track * viewport_ / content_)));
    t.travel = track - t.length;
    t.maxPos = std::max(0.0, content_ - viewport_);
    t.at = t.maxPos > 0 ? (float)(t.travel * std::clamp(pos_ / t.maxPos, 0.0, 1.0)) : 0.f;
    return t;
}

void ScrollBar::paint(Canvas& c) {
    if (!needed()) return;
    const Theme& t = c.theme();
    const bool hot = isHovered() || dragging_;
    const Thumb th = thumb();
    const float thick = hot ? kThumbHot : kThumbThin;
    const Rect r =
        vertical_
            ? Rect{bounds.r() - thick - kThumbEdge, bounds.y + th.at + kThumbEdge, thick, th.length - 2 * kThumbEdge}
            : Rect{bounds.x + th.at + kThumbEdge, bounds.b() - thick - kThumbEdge, th.length - 2 * kThumbEdge, thick};
    if (hot) c.fill(bounds, t.dark ? Color::hex(0xffffff, 0.04f) : Color::hex(0x000000, 0.04f));
    c.fillRound(r, thick / 2, hot ? t.text2 : t.text3.fade(0.85f));
}

bool ScrollBar::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left || !needed()) return false;
    const Thumb th = thumb();
    const float p = along(e.pos);
    invalidate();
    if (p >= th.at && p < th.at + th.length) {
        dragging_ = true;
        dragOffset_ = p - th.at;
    } else {
        const double page = viewport_ * kPageShare;
        fire(onScroll, std::clamp(pos_ + (p < th.at ? -page : page), 0.0, th.maxPos));
    }
    return true;
}

void ScrollBar::onMouseMove(const MouseEvent& e) {
    if (!dragging_ || !hasCapture()) return;
    const Thumb th = thumb();
    if (th.travel <= 0) return;
    fire(onScroll, std::clamp((double)(along(e.pos) - dragOffset_) / th.travel, 0.0, 1.0) * th.maxPos);
}

void ScrollBar::onMouseUp(const MouseEvent&) {
    dragging_ = false;
    invalidate();
}

void ScrollBar::onCaptureLost() {
    dragging_ = false;
    invalidate();
}

bool ScrollBar::onKey(const KeyEvent& e) {
    if (!needed() || e.mods.ctrl || e.mods.alt) return false;
    const double page = viewport_ * kPageShare, line = std::max(1.0, viewport_ * kLineShare),
                 end = content_ - viewport_;
    double to = pos_;
    switch (e.vk) {
        case VK_UP:
        case VK_LEFT: to -= line; break;
        case VK_DOWN:
        case VK_RIGHT: to += line; break;
        case VK_PRIOR: to -= page; break;
        case VK_NEXT: to += page; break;
        case VK_HOME: to = 0; break;
        case VK_END: to = end; break;
        default: return false;
    }
    fire(onScroll, std::clamp(to, 0.0, end));
    return true;
}

void ScrollBar::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = words::kScrollBar;
}

// ================================================================ Splitter
void Splitter::paint(Canvas& c) {
    const Theme& t = c.theme();
    const bool hot = isHovered() || dragging_;
    if (horizontal) {
        if (hot)
            c.fill(Rect{bounds.x, bounds.cy() - 1, bounds.w, 2}, t.accent);
        else
            c.hline(bounds.x, bounds.r(), bounds.cy(), t.hairline);
    } else {
        if (hot)
            c.fill(Rect{bounds.cx() - 1, bounds.y, 2, bounds.h}, t.accent);
        else
            c.vline(bounds.cx(), bounds.y, bounds.b(), t.hairline);
    }
}

bool Splitter::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    dragging_ = true;
    start_ = e.pos;
    invalidate();
    return true;
}

void Splitter::onMouseMove(const MouseEvent& e) {
    if (dragging_ && hasCapture()) fire(onDrag, horizontal ? e.pos.y - start_.y : e.pos.x - start_.x);
}

void Splitter::onMouseUp(const MouseEvent&) {
    if (!dragging_) return;
    dragging_ = false;
    invalidate();
    fire(onDragEnd);
}

// The drag was given up: both sides go back to where they were when it began.
void Splitter::onCaptureLost() {
    if (!dragging_) return;
    dragging_ = false;
    invalidate();
    const std::function<void(float)> drag = onDrag;
    const std::function<void()> end = onDragEnd;
    if (drag) drag(0.f);
    if (end) end();
}

HCURSOR Splitter::cursor(Point) {
    return LoadCursorW(nullptr, horizontal ? IDC_SIZENS : IDC_SIZEWE);
}

namespace {
constexpr float kSplitStep = 16, kSplitPage = 96;   // DIPs for one press of an arrow key, and of Page Up or Page Down
constexpr float kSplitFar = 100000;                 // more than any window has: its owner stops it where it has to stop
}   // namespace

bool Splitter::onKey(const KeyEvent& e) {
    if (dragging_ || e.mods.ctrl || e.mods.alt) return false;
    float by = 0;
    switch (e.vk) {
        case VK_UP: by = horizontal ? -kSplitStep : 0; break;
        case VK_DOWN: by = horizontal ? kSplitStep : 0; break;
        case VK_LEFT: by = horizontal ? 0 : -kSplitStep; break;
        case VK_RIGHT: by = horizontal ? 0 : kSplitStep; break;
        case VK_PRIOR: by = -kSplitPage; break;
        case VK_NEXT: by = kSplitPage; break;
        case VK_HOME: by = -kSplitFar; break;
        case VK_END: by = kSplitFar; break;
        default: break;
    }
    if (by == 0) return false;
    const std::function<void()> end = onDragEnd;   // (moving it may be the end of this widget)
    fire(onDrag, by);
    if (end) end();
    return true;
}

void Splitter::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = words::kSplitter;
    out.help = horizontal ? words::kSplitterKeys : words::kSplitterKeysSideways;
}

// ================================================================ Checkbox
namespace {
constexpr float kCheckBox = 16, kCheckGap = 8, kCheckSlack = 4;
}   // namespace

void Checkbox::setChecked(bool on) {
    if (checked_ == on) return;
    checked_ = on;
    accessChanged(AccessChange::Checked);
    invalidate();
}

void Checkbox::press() {
    if (!isEnabledInTree()) return;
    setChecked(!checked);
    fire(onChange, checked);
}

bool Checkbox::onKey(const KeyEvent& e) {
    if (e.mods.ctrl || e.mods.alt) return false;
    const Window* w = window();
    // (in a dialog Enter answers the dialog)
    if (e.vk != VK_SPACE && (e.vk != VK_RETURN || (w && w->hasOverlay()))) return false;
    if (!e.repeat) press();
    return true;
}

void Checkbox::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = text;
    out.checked = checked;
}

void Checkbox::act(PartAction what) {
    if (what == PartAction::Press)
        press();
    else
        Widget::act(what);
}

float Checkbox::preferredWidth(Canvas& c) const {
    return kCheckBox + kCheckGap + c.textWidth(text, Font::Body) + kCheckSlack;
}

void Checkbox::paint(Canvas& c) {
    const Theme& t = c.theme();
    const Rect box{bounds.x, c.snap(bounds.cy() - kCheckBox / 2), kCheckBox, kCheckBox};
    if (checked) {
        c.fillRound(box, 3, enabled ? t.accent : t.text3);
        c.glyph(icon::Accept, box, t.onAccent, Font::IconTiny);
    } else {
        c.fillRound(box, 3, t.raised);
        c.strokeRound(box, 3, isHovered() ? t.text2 : t.border, 1);
    }
    c.text(text, Rect{box.r() + kCheckGap, bounds.y, bounds.w - kCheckBox - kCheckGap, bounds.h},
           enabled ? t.text : t.text3, Font::Body);
}

bool Checkbox::onMouseDown(const MouseEvent& e) {
    return e.button == MouseButton::Left;
}

void Checkbox::onMouseUp(const MouseEvent& e) {
    if (e.button == MouseButton::Left && bounds.contains(e.pos)) press();
}

}   // namespace ui
