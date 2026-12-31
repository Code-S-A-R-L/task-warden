// The "Mothers" view of the History page: programs that start others and leave, or keep launching
// short-lived ones, with what would start them again and the means to stop that.
#pragma once

#include "core/history.h"
#include "views/executor.h"
#include "views/grid.h"
#include "views/page_parts.h"

namespace app {

class HistoryMothers : public ui::Widget {
public:
    // What it asks of the page around it.
    struct Host {
        // another program is selected, or the list is a new one
        std::function<void()> changed;
        std::function<void(const std::wstring& filter)> showInTimeline;   // the timeline, with this in its filter box
    };
    HistoryMothers(const PageContext& cx, Host host);
    ~HistoryMothers() override { *alive_ = false; }
    void onRemoved() override { *alive_ = false; }

    void refresh();    // brings the list up to date, on another thread
    void onSample();   // a new sample has arrived while the view is shown
    void setFilter(const std::wstring& text) { grid_->setFilter(text); }
    size_t count() const { return groups_.size(); }
    std::wstring summary() const;
    ui::Widget* focusTarget() { return grid_->table; }

    // The selected program; null: none. For the buttons in the toolbar.
    const tw::MotherGroup* selected() const;
    const std::shared_ptr<bool>& alive() const { return alive_; }

    void layout() override { grid_->setBounds(bounds); }

private:
    void show(std::vector<tw::MotherGroup> groups);
    void menu(const GridRow* row, ui::Point pos);

    const PageContext& cx_;
    Host host_;
    Grid* grid_ = nullptr;
    std::vector<tw::MotherGroup> groups_;   // GridRow::data is the position in this list
    tw::u64 shownRevision_ = 0;             // of the history, when the list was made
    BackgroundRead making_;                 // a list being made
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    const std::unique_ptr<WorkLane> lane_;   // makes the lists: about one a second while the view is shown
};

}   // namespace app
