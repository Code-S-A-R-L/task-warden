#include "ui/canvas_context.h"

namespace ui {

Seam& Seam::none() {
    class Nothing final : public Seam {};
    static Nothing nothing;
    return nothing;
}

UINT Seam::trackMenu(HMENU menu, UINT flags, POINT screen, HWND owner, const MenuItem&,
                     std::span<const MenuItem* const>) {
    SetForegroundWindow(owner);
    return static_cast<UINT>(TrackPopupMenuEx(menu, flags | TPM_RETURNCMD, screen.x, screen.y, owner, nullptr));
}

void RenderContext::requestSafeGraphics(bool on) {
    if (safeRequested_.exchange(on) != on) ++generation_;
}

void RenderContext::windowLostGdi() {
    ++windowsWithoutGdi_;
    ++generation_;
}

void RenderContext::windowRegainedGdi() {
    --windowsWithoutGdi_;
    ++generation_;
}

const FontFamilies& RenderContext::families() {
    if (!familiesKnown_) familiesKnown_ = findFontFamilies(families_);
    return families_;
}

BYTE RenderContext::smoothing() {
    if (!smoothingKnown_) {
        smoothing_ = smoothingQuality();
        smoothingKnown_ = true;
    }
    return smoothing_;
}

void RenderContext::systemSettingsChanged() {
    if (!smoothingKnown_) return;
    const BYTE before = smoothing_;
    smoothing_ = smoothingQuality();
    if (smoothing_ != before) ++generation_;
}

Capabilities RenderContext::capabilities() const {
    const bool gdi = !safeGraphics();
    Capabilities c;
    c.gdiText = gdi;
    c.nativeEdits = gdi && seam_.provides(Facility::Edit);
    c.nativeMenus = gdi && seam_.provides(Facility::Menu);
    c.smoothScroll = gdi;
    return c;
}

}   // namespace ui
