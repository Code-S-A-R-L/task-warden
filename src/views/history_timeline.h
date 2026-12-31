// The "Timeline" view of the History page: the processes, newest first, and under them where the
// selected one came from - the chain of who started whom.
#pragma once

#include "views/executor.h"
#include "views/grid.h"
#include "views/history_list.h"
#include "views/history_pane.h"

namespace app {

class HistoryTimeline : public ui::Widget, public ui::TableModel {
public:
    // What it asks of the page around it.
    struct Host {
        std::function<void()> changed;   // what the toolbar shows about it is different now
        std::function<void(const std::wstring& text)> setFilterBox;   // the filter is this now, though nobody typed it
    };
    HistoryTimeline(const PageContext& cx, Host host);
    ~HistoryTimeline() override { *alive_ = false; }
    void onRemoved() override { *alive_ = false; }

    void refresh();    // brings the list up to date, on another thread
    void onSample();   // a new sample has arrived while the view is shown
    void onShown() { readClock(); }
    void setFilter(const std::wstring& text);   // what the filter box says
    bool shortLivedOnly() const { return shortOnly_; }
    void setShortLivedOnly(bool on);
    void showRecord(tw::u64 id);   // selects it, dropping a filter that hides it
    void saveAs(bool json);        // what is listed, in the order it is listed
    bool canSave() const { return !list_.view.empty() && !saving_; }
    void saveLayout();

    std::wstring summary() const;
    bool notSaved() const { return !status_.saving; }   // what is recorded is lost when the program ends
    // where the history is kept, or why only in memory: for a person to read
    std::wstring whereKept() const;
    size_t listed() const { return list_.view.size(); }
    size_t total() const { return list_.all.size(); }
    bool chainShown() const { return paneOpen_; }                           // the pane under the list is open
    const std::vector<tw::AncestryStep>& chain() const { return steps_; }   // what it shows: the oldest ancestor first
    ui::Widget* focusTarget() { return table_; }

    // Widget
    void layout() override;
    void paint(ui::Canvas& c) override;

    // TableModel
    int rowCount() const override { return (int)list_.view.size(); }
    tw::u64 rowKey(int row) const override { return list_.row(row).id; }
    int rowOfKey(tw::u64 key) const override;
    void rowInfo(int row, ui::TableRowInfo& info) const override { info.dim = list_.row(row).isEnded(); }
    void cell(int row, int columnId, ui::TableCell& out) const override;
    std::wstring cellTooltip(int row, int columnId) const override;
    void sortBy(int, bool) override { refresh(); }
    void selectionChanged() override { syncPane(); }
    void activate(int row) override;
    void contextMenu(int row, int columnId, ui::Point pos) override;
    bool charTyped(wchar_t ch) override;

private:
    struct Built;   // what the other thread hands back
    void buildTable();
    void buildChain();
    void build();
    void adopt(Built& b, tw::u64 number);
    void readClock();

    // the pane
    tw::u64 selectedId() const;   // 0: nothing is selected
    void syncPane();
    void requestChain(tw::u64 id);
    void showChain(std::vector<tw::AncestryStep> steps);
    void chainMenu(const GridRow* row, ui::Point pos);

    const PageContext& cx_;
    Host host_;
    ui::Table* table_ = nullptr;
    Grid* chain_ = nullptr;
    std::unique_ptr<BottomPane> pane_;
    ui::Rect caption_;
    std::wstring captionText_;
    bool captionWarns_ = false, paneOpen_ = false;

    HistoryList list_;
    std::wstring filterText_;
    bool shortOnly_ = false;
    // What the history said about itself when the list was made. (Until then: nothing is wrong.)
    tw::ProcessHistory::Status status_{.saving = true};
    std::wstring folder_;      // where its files are; empty: it has none
    bool wantsFiles_ = true;   // it is meant to write them
    tw::u32 keepDays_ = 0;
    tw::u64 shownRevision_ = 0;   // of the history, when the list was made
    tw::u64 now_ = 0;             // the time of the latest sample: "Lived" counts up to it
    LocalDay today_;

    // Lists are made one at a time. Every request has a number, and the list made last answers the
    // latest one; so a wish that depends on a request (pendingSelect_) knows which list to wait for.
    tw::u64 wanted_ = 0;
    bool building_ = false;
    // select this record in the first list made for that request or a later one
    tw::u64 pendingSelect_ = 0, pendingFrom_ = 0;

    std::vector<tw::AncestryStep> steps_;   // the chain on show, the oldest ancestor first
    tw::u64 chainWanted_ = 0;               // the record whose chain is to be shown
    bool chainBusy_ = false;                // a chain is being looked up

    bool saving_ = false;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    // makes the lists (about one a second while the view is shown) and looks up the chains
    const std::unique_ptr<WorkLane> lane_;
};

}   // namespace app
