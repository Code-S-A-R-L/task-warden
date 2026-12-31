// Processes page: tree / grouped / per-user / flat views over the process snapshot, with filtering,
// aggregation, highlighting of new and exited processes, and every process action.
//
// The page is the widget and what the user does with it. Which rows there are is decided by
// ProcListModel (views/proc_model.h), what a column means by the table in views/proc_columns.h, what
// the filter box understands by ProcFilter (views/proc_filter.h), and what is done to processes by
// views/proc_actions.h. The page's own code is in three files: processes_view.cpp (the widget),
// processes_cells.cpp (what the cells show) and processes_menu.cpp (menus, keys and actions).
#pragma once

#include "ui/table.h"
#include "views/pages.h"
#include "views/proc_info.h"

namespace app {

using tw::u32;
using tw::u64;

class BottomPane;
class DetailPane;
class FileFactsSource;
class FinderButton;
class ProcListModel;
struct ActionTarget;
struct ListedProcess;
struct ProcAgg;
struct ProcColumn;

class ProcessesPage : public Page, public ui::TableModel, public ProcessNavigator {
public:
    using Mode = ListMode;

    explicit ProcessesPage(const PageContext& context);
    ~ProcessesPage() override;

    // Page
    const wchar_t* name() const override { return L"Processes"; }
    wchar_t glyph() const override { return ui::icon::Processes; }
    void onSnapshot(const std::shared_ptr<const tw::Snapshot>& snap) override;
    void onFilter(const std::wstring& text) override;
    std::wstring filterPlaceholder() const override {
        return L"Filter processes   (name, PID, user, cpu>5, is:elevated \u2026)";
    }
    std::wstring filterText() const override { return filterText_; }
    std::wstring filterProblem() const override;
    bool onCommand(const ui::KeyEvent& e) override;
    void onOptionsChanged() override;
    void saveState() override;
    ui::Widget* defaultFocus() override;
    void onShown() override;
    void layout() override;
    void paint(ui::Canvas& c) override;
    void onRemoved() override;

    // TableModel
    int rowCount() const override;
    u64 rowKey(int row) const override;
    int rowOfKey(u64 key) const override;
    void rowInfo(int row, ui::TableRowInfo& info) const override;
    // (out.spark points into this page and is good until the next cell is asked for)
    void cell(int row, int column, ui::TableCell& out) const override;
    std::wstring cellTooltip(int row, int column) const override;
    void toggleExpand(int row) override;
    void sortBy(int column, bool descending) override;
    void activate(int row) override;
    void contextMenu(int row, int column, ui::Point pos) override;
    void selectionChanged() override;
    bool keyDown(const ui::KeyEvent& e) override;
    bool charTyped(wchar_t ch) override;

    // ProcessNavigator
    void selectPid(u32 pid) override;
    void showMode(std::wstring_view name) override;
    void openDetails(std::wstring_view tab) override;

private:
    void setMode(Mode m);
    void setDetailsVisible(bool on);

    // the list
    void buildToolbar();
    void buildTable();
    void buildDetails();
    void setUpColumns();
    void rebuild();
    void updateHeaderValues();
    void updateSortTip();
    void updateToolbar();
    void updateEmptyText();
    void openAll(bool open);

    // cells
    // what the program knows about files, for the list and the cells alike
    static std::unique_ptr<FileFactsSource> factsFrom(ProgramFiles& files);
    void processCell(const ListedProcess& p, const ProcColumn& column, ui::TableCell& out) const;
    void figureCell(const ProcColumn& column, double value, ui::TableCell& out) const;
    void totalCell(const ProcAgg& total, const ProcColumn& column, ui::TableCell& out) const;
    std::wstring branchTotalText(int row, const ProcColumn& column) const;
    void groupCell(int row, const ProcColumn& column, ui::TableCell& out) const;
    void nameCell(const ListedProcess& p, ui::TableCell& out) const;
    void statusCell(const ListedProcess& p, ui::TableCell& out) const;
    void signerCell(const tw::ProcIdentity& id, ui::TableCell& out) const;
    void graphCell(const tw::ProcRow& p, const ProcColumn& column, ui::TableCell& out) const;
    const ui::Theme& theme() const;

    // the selection
    // What an action is for: the processes of all selected rows, those of groups included.
    std::vector<const tw::ProcRow*> selectedProcesses() const;
    // What the details pane is for: the process of the row the keyboard is on, if that row is
    // selected. A group row has none: no member speaks for the others.
    const tw::ProcRow* focusedProcess() const;
    bool focusInList() const;
    void copyImagePath();

    // actions
    void endSelected(bool wholeTree);
    void end(std::vector<tw::ProcRef> chosen, bool wholeTree);
    void addActions(ui::Menu& m, const std::vector<const tw::ProcRow*>& selected);
    void addProgramActions(ui::Menu& m, const tw::ProcRow& p);
    void addCopyMenu(ui::Menu& m, const std::vector<const tw::ProcRow*>& selected);
    void askForRestart(const tw::ProcRow& p);
    void setPriority(std::vector<ActionTarget> targets, u32 priorityClass);
    void showOptionsMenu();

    ui::Table* table_ = nullptr;
    ui::Segmented* modeSeg_ = nullptr;
    ui::Button* endBtn_ = nullptr;
    ui::Button* detailsBtn_ = nullptr;
    ui::Button* moreBtn_ = nullptr;
    FinderButton* finderBtn_ = nullptr;
    std::unique_ptr<BottomPane> pane_;   // where the details pane goes
    DetailPane* detail_ = nullptr;
    bool detailsVisible_ = false;
    float toolbarEnd_ = 0;

    Mode mode_ = Mode::Tree;
    bool subtreeTotals_ = true;
    // the column whose heading says that the tree is sorted by the totals of its branches
    int branchColumn_ = -1;
    std::wstring filterText_;
    std::unique_ptr<FileFactsSource> files_;
    std::unique_ptr<ProcListModel> list_;
    mutable std::vector<float> spark_;   // the samples of the graph cell asked for last
    u32 pendingSelectPid_ = 0;           // to be selected when the first sample has arrived
    u32 detailPid_ = 0;                  // the process the sampler collects threads for
    u64 detailKey_ = 0;
    std::unordered_set<u64> ending_;   // processes that are being ended at the moment
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}   // namespace app
