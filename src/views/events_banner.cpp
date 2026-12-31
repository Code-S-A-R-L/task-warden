#include "views/events_banner.h"

#include "ui/widget_window.h"
#include "views/page_host.h"

namespace app {

using namespace ui;

namespace {
constexpr float kButtonHeight = 30.f, kButtonGap = 24.f;   // the gap to the right edge of the page
constexpr float kInset = 6.f, kSideInset = 12.f;           // from the strip to the coloured panel in it
constexpr float kIconWidth = 24.f, kTextStart = 40.f;      // inside the panel
}   // namespace

ElevationBanner::ElevationBanner(PageHost& host, std::wstring message) : text(std::move(message)) {
    restart_ = add<Button>(L"Restart as administrator", icon::Shield, Button::Style::Accent);
    restart_->scriptId = L"banner.admin";
    restart_->onClick = [&host] {
        host.restartElevated();
    };
}

void ElevationBanner::layout() {
    Window* w = window();
    restart_->setVisible(!warning);
    const float width = w ? restart_->preferredWidth(w->canvas()) : 200.f;
    restart_->setBounds(
        Rect{bounds.r() - width - kButtonGap, bounds.y + (kHeight - kButtonHeight) / 2, width, kButtonHeight});
}

void ElevationBanner::paint(Canvas& c) {
    const Theme& t = c.theme();
    const Color ink = warning ? t.warning : t.accent;
    c.fill(bounds, t.surface);
    const Rect panel = bounds.inset(kSideInset, kInset, kSideInset, kInset);
    c.fillRound(panel, 6, ink.alpha(0.12f));
    c.glyph(warning ? icon::Warning : icon::Shield, Rect{panel.x + 8, panel.y, kIconWidth, panel.h}, ink, Font::Icon);
    const float right = warning ? panel.r() : restart_->bounds.x;
    c.text(text, Rect{panel.x + kTextStart, panel.y, std::max(0.f, right - panel.x - kTextStart - 12), panel.h}, t.text,
           Font::Body);
    paintChildren(c);
}

}   // namespace app
