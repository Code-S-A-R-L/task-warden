// A pane along the bottom of a view, whose height the user changes by dragging its upper edge: the
// chain under the timeline of the History page, the details under the process list. The height is
// kept in the settings.
#pragma once

#include <optional>

#include "ui/controls.h"
#include "views/settings_store.h"

namespace app {

class BottomPane {
public:
    // `owner` is the view the pane is in: it gets the splitter, and is laid out anew while that is
    // dragged. `setting` holds the height, and says what the least and the largest are.
    BottomPane(ui::Widget& owner, SettingsStore& settings, const NumberKey& setting);
    BottomPane(const BottomPane&) = delete;
    BottomPane& operator=(const BottomPane&) = delete;

    // Cuts the pane off the bottom of `area`, with the splitter between it and what is left there.
    ui::Rect place(ui::Rect& area);
    void hide() { splitter_->setVisible(false); }

private:
    float fitting(float height) const;   // the nearest height that leaves room for both parts

    SettingsStore& settings_;
    const NumberKey setting_;
    ui::Splitter* splitter_ = nullptr;
    float height_ = 0;      // as the user chose it; a small window shows less of it
    float available_ = 0;   // the height both parts share, as last laid out
    struct Drag {
        float chosen = 0;   // height_ when it began, for when it is given up
        float shown = 0;    // what was on the screen then: the edge follows the pointer from there
    };
    std::optional<Drag> drag_;   // while the edge is being dragged
};

}   // namespace app
