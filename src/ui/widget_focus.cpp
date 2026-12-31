// How the keyboard gets around in a window: where Tab goes next, and the outline that shows where it is.
#include <cmath>

#include "ui/widget_window.h"

namespace ui {

namespace {
constexpr float kCueWidth = 2;       // of the outline
constexpr float kSamePlace = 0.5f;   // DIPs: two things are not told apart by less

// Can the keyboard go to this widget, and does Tab stop at it?
void collectStops(Widget& w, std::vector<Widget*>& out) {
    if (!w.visible || !w.enabled || w.bounds.empty()) return;
    if (w.focusable() && w.tabStop()) out.push_back(&w);
    for (const auto& child : w.children())
        collectStops(*child, out);
}

// Is `a` read before `b`? Of things that stand side by side the one further left, otherwise the one
// further up. (A list that reaches down beside several rows of controls stands beside each of them.)
bool isBefore(const Rect& a, const Rect& b) {
    const float shared = std::min(a.b(), b.b()) - std::max(a.y, b.y);
    if (shared > std::min(a.h, b.h) / 2) return a.x + kSamePlace < b.x;
    return a.cy() + kSamePlace < b.cy();
}

// The stops in the order in which one reads them. Pages need not say it: it follows from where things
// are. "Before" is no order to sort by (a tall list can stand between two rows that are above each
// other), so the next one is always one that none of those left is before. Where they go round in a
// circle, or stand in one place, it is the order in which they were made.
void sortForReading(std::vector<Widget*>& stops) {
    for (size_t done = 0; done < stops.size(); ++done) {
        const auto rest = stops.begin() + (ptrdiff_t)done;
        auto next = std::find_if(rest, stops.end(), [&](const Widget* w) {
            return std::none_of(rest, stops.end(),
                                [w](const Widget* other) { return isBefore(other->bounds, w->bounds); });
        });
        if (next == stops.end()) next = rest;
        std::rotate(rest, next, next + 1);   // (the others keep their order)
    }
}

// Of several widgets that are one stop together, the one that has the keyboard or else the first.
void keepOneOfEach(std::vector<Widget*>& stops, const Widget* focus) {
    std::vector<Widget*> kept;
    for (Widget* w : stops) {
        const void* const group = w->tabGroup();
        const auto same =
            std::find_if(kept.begin(), kept.end(), [&](const Widget* k) { return group && k->tabGroup() == group; });
        if (same == kept.end())
            kept.push_back(w);
        else if (w == focus)
            *same = w;
    }
    stops = std::move(kept);
}
}   // namespace

bool Window::moveFocus(bool backwards) {
    checkThread();
    Widget* const top = topTarget();
    std::vector<Widget*> stops;
    if (top) collectStops(*top, stops);
    if (stops.empty()) return false;
    sortForReading(stops);
    keepOneOfEach(stops, focus_);

    const size_t n = stops.size();
    size_t next = backwards ? n - 1 : 0;   // from nowhere, and from the dialog around them
    if (const auto at = std::find(stops.begin(), stops.end(), focus_); at != stops.end()) {
        next = ((size_t)(at - stops.begin()) + (backwards ? n - 1 : 1)) % n;
    } else if (focus_ && focus_ != top) {
        // On something that holds others: to the first of those in it, or the last.
        for (size_t i = 0; i < n; ++i) {
            const size_t k = backwards ? n - 1 - i : i;
            if (!stops[k]->isInside(focus_)) continue;
            next = k;
            break;
        }
    } else if (!focus_ && !focusWasAt_.empty()) {
        // What had the keyboard is hidden or switched off by now: on from where that was.
        for (size_t i = 0; i < n; ++i) {
            const size_t k = backwards ? n - 1 - i : i;
            const Rect& there = stops[k]->bounds;
            if (backwards ? !isBefore(there, focusWasAt_) : !isBefore(focusWasAt_, there)) continue;
            next = k;
            break;
        }
    }
    keysInUse_ = true;
    Widget* const to = stops[next];
    const Widget::Watch watch(to);
    setFocus(to);
    if (!watch.gone() && focus_ == to) to->onTabbedTo();
    invalidate();
    return true;
}

// What the outline goes around in this frame. (Not while another program has the keyboard, and not
// around what a dialog lies over.)
FocusCue Window::focusCue() const {
    if (!active_ || !focus_ || !inReach(focus_) || !focus_->isEnabledInTree()) return {};
    return focus_->focusCue();
}

void Window::paintFocusCue(Canvas& c) const {
    const FocusCue cue = focusCue();
    // In the colour of the text, which stands out from every background in every theme: the
    // highlight colour of a contrast theme may be what is filled beside it.
    if (!cue.at.empty()) c.strokeRound(cue.at, cue.radius, theme_.text, kCueWidth);
}

}   // namespace ui
