#include "views/page.h"

namespace app {

void Page::paintToolbarBackground(ui::Canvas& c) {
    const ui::Theme& t = c.theme();
    c.fill(ui::Rect{bounds.x, bounds.y, bounds.w, kToolbarHeight}, t.plane);
}

float Page::layoutToolbar(const std::vector<ui::Widget*>& items) {
    using ui::Rect;
    using ui::Widget;
    constexpr float kLeft = 12, kHeight = 30, kGap = 8, kUnknownWidth = 160;
    ui::Window* w = window();
    const float x0 = bounds.x + kLeft;
    if (!w) return x0;
    ui::Canvas& c = w->canvas();
    const float y = bounds.y + (kToolbarHeight - kHeight) / 2;
    const float limit = bounds.r() - reserveRight - 4;

    // Start from the full presentation every time, and leave out as little as need be.
    std::vector<float> widths(items.size(), 0.f);
    float over = x0 - kGap - limit;
    for (size_t i = 0; i < items.size(); ++i) {
        Widget* it = items[i];
        it->unshrink();
        const float wanted = it->preferredWidth(c);
        widths[i] = wanted > 0 ? wanted : it->bounds.w > 0 ? it->bounds.w : kUnknownWidth;
        if (it->visible) over += widths[i] + kGap;
    }
    // From the right: what stands first is what the page is used with most.
    for (const Widget::ShrinkStep step :
         {Widget::ShrinkStep::Room, Widget::ShrinkStep::Caption, Widget::ShrinkStep::Choices}) {
        for (size_t i = items.size(); i-- > 0 && over > 0;) {
            if (!items[i]->visible) continue;
            const float less = items[i]->shrink(c, step, widths[i], over);
            widths[i] -= less;
            over -= less;
        }
    }

    float x = x0, end = x0;
    for (size_t i = 0; i < items.size(); ++i) {
        Widget* it = items[i];
        if (!it->visible) continue;
        if (x + widths[i] > limit + 0.5f) {
            it->setBounds(Rect{});   // no room: not painted and not hit-testable until the window grows
            continue;
        }
        it->setBounds(Rect{x, y, widths[i], kHeight});
        x += widths[i] + kGap;
        end = x;
    }
    return end;
}

}   // namespace app
