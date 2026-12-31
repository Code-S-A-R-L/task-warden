#include "views/history_pane.h"

namespace app {

using namespace ui;

namespace {
constexpr float kLeastAbove = 160.f;   // what the pane leaves to the part above it
constexpr float kSplitterHeight = 7.f;
}   // namespace

BottomPane::BottomPane(Widget& owner, SettingsStore& settings, const NumberKey& setting)
    : settings_(settings), setting_(setting), height_((float)settings.get(setting)) {
    splitter_ = owner.add<Splitter>();
    splitter_->horizontal = true;
    splitter_->onDrag = [this, &owner](float delta) {
        if (!drag_) drag_ = Drag{height_, fitting(height_)};
        height_ = delta == 0 ? drag_->chosen : fitting(drag_->shown - delta);
        owner.layout();
        owner.invalidate();
    };
    splitter_->onDragEnd = [this] {
        drag_.reset();
        settings_.set(setting_, (int)height_);
    };
}

float BottomPane::fitting(float height) const {
    const float least = (float)setting_.min;
    return std::clamp(std::min(height, (float)setting_.max), least, std::max(least, available_ - kLeastAbove));
}

Rect BottomPane::place(Rect& area) {
    available_ = area.h;
    // (in a small window it is only shown smaller: the height the user chose is kept)
    const Rect pane = area.takeBottom(fitting(height_));
    splitter_->setVisible(true);
    splitter_->setBounds(area.takeBottom(kSplitterHeight));
    return pane;
}

}   // namespace app
