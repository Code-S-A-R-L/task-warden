#include "ui/widget.h"

namespace ui {

namespace {
// Where the pointer is said to be when a press is abandoned: outside of every widget.
constexpr Point kFarAway{-100000.f, -100000.f};
}   // namespace

Widget::~Widget() {
    for (Watch* w = watches_; w; w = w->next_)
        w->widget_ = nullptr;
    if (Window* w = window()) w->widgetGone(this);
    children_.clear();   // children are destroyed while our parent chain is still intact
}

Widget::Watch::Watch(Widget* w) : widget_(w), next_(w->watches_) {
    w->watches_ = this;
}

Widget::Watch::~Watch() {
    if (!widget_) return;
    Watch** link = &widget_->watches_;
    while (*link != this)
        link = &(*link)->next_;
    *link = next_;
}

Widget* Widget::addChild(std::unique_ptr<Widget> w) {
    Widget* raw = w.get();
    raw->parent_ = this;
    children_.push_back(std::move(w));
    return raw;
}

void Widget::replaceChild(Widget* old, std::unique_ptr<Widget> fresh) {
    const auto place = std::find_if(children_.begin(), children_.end(),
                                    [old](const std::unique_ptr<Widget>& ch) { return ch.get() == old; });
    if (place == children_.end()) return;
    fresh->parent_ = this;
    if (Window* w = window())
        w->swapChild(*place, std::move(fresh));
    else
        *place = std::move(fresh);
}

Window* Widget::window() const {
    const Widget* w = this;
    while (w->parent_)
        w = w->parent_;
    return w->window_;
}

void Widget::invalidate() const {
    if (Window* w = window()) w->invalidate();
}

void Widget::invalidateQuiet() {
    if (Window* w = window()) w->invalidateQuiet(this);
}

void Widget::setVisible(bool on, Frame frame) {
    if (visible_ == on) return;
    visible_ = on;
    Window* w = window();
    if (!w) return;
    if (!on) w->widgetOutOfReach(this);
    if (frame == Frame::Ask) w->invalidate();
}

void Widget::setEnabled(bool on) {
    if (enabled_ == on) return;
    enabled_ = on;
    Window* w = window();
    if (!w) return;
    if (!on) w->widgetOutOfReach(this);
    w->invalidate();
}

bool Widget::isFocused() const {
    Window* w = window();
    return w && w->focus() == this;
}

bool Widget::isHovered() const {
    Window* w = window();
    return w && w->hover() == this;
}

bool Widget::hasCapture() const {
    Window* w = window();
    return w && w->captured() == this;
}

bool Widget::isVisibleInTree() const {
    for (const Widget* w = this; w; w = w->parent_)
        if (!w->visible) return false;
    return true;
}

bool Widget::isEnabledInTree() const {
    for (const Widget* w = this; w; w = w->parent_)
        if (!w->enabled) return false;
    return true;
}

bool Widget::isInside(const Widget* ancestor) const {
    for (const Widget* w = this; w; w = w->parent_)
        if (w == ancestor) return true;
    return false;
}

Widget* Widget::hitTest(Point p) {
    if (!visible || !bounds.contains(p)) return nullptr;
    for (auto it = children_.rbegin(); it != children_.rend(); ++it)
        if (Widget* h = (*it)->hitTest(p)) return h;
    return this;
}

void Widget::onCaptureLost() {
    MouseEvent e;
    e.pos = kFarAway;
    onMouseUp(e);
}

// ---------------------------------------------------------------- for those who cannot see it
std::wstring withoutAside(std::wstring_view hint) {
    hint = hint.substr(0, hint.find(L'\n'));
    size_t end = std::min(hint.find(L"  ("), hint.size());
    while (end > 0 && hint[end - 1] == L' ')
        --end;
    return std::wstring(hint.substr(0, end));
}

void Widget::describe(PartInfo& out) const {
    out.name = accessName;
    out.id = scriptId;
    out.bounds = bounds;
    out.enabled = isEnabledInTree();
    out.focusable = focusable();
}

void Widget::act(PartAction what) {
    if (what != PartAction::Focus || !focusable()) return;
    if (Window* w = window()) w->setFocus(this);
}

void Widget::accessChanged(AccessChange what, const Part& part) const {
    if (Window* w = window()) w->accessChanged(*this, part, what);
}

void Widget::paintChildren(Canvas& c) {
    for (auto& ch : children_)
        if (ch->visible && !ch->bounds.empty()) ch->paint(c);
}

void Widget::broadcastAppearanceChanged() {
    onAppearanceChanged();
    for (auto& ch : children_)
        ch->broadcastAppearanceChanged();
}

void Widget::broadcastRemoved() {
    onRemoved();
    for (auto& ch : children_)
        ch->broadcastRemoved();
}

void Widget::prepareFrame() {
    beforeFrame();
    for (auto& ch : children_)
        if (ch->visible && !ch->bounds.empty()) ch->prepareFrame();
}

void drawPopupBox(Canvas& c, const Rect& r, const PopupLook& look) {
    if (look.shadow > 0)
        c.fillRound(r.offset(0, look.shadowDrop).inset(-look.shadowSpread), look.radius + look.shadowSpread,
                    Color::hex(0x000000, look.shadow));
    c.fillRound(r, look.radius, look.fill);
    c.strokeRound(r, look.radius, look.border, 1);
}

}   // namespace ui
