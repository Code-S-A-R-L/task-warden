// Grid: a Table bundled with a simple in-memory row model (strings + optional numeric sort keys),
// text filtering, sorting and column-layout persistence. Backs most list-style views.
#pragma once

#include <limits>

#include "ui/widget_window.h"
#include "views/grid_util.h"

namespace app {

using tw::u64;
using tw::u8;

struct PageContext;   // views/page_context.h

// What a colour in a row says. Rows carry the meaning and the colour is taken from the theme when
// the row is drawn, so that rows built before a switch between dark and light are right after it.
enum class Ink : u8 { None, Good, Warning, Critical, Faint };
ui::Color inkColor(const ui::Theme& t, Ink ink);

// A row that has just appeared or has just gone is washed with a colour for a few seconds.
enum class RowChange : u8 { None, Added, Removed };
ui::Color changeTint(const ui::Theme& t, RowChange change);   // (not for None)

// How one cell is drawn, when it is not drawn plainly.
struct GridCellStyle {
    int column = -1;       // column id
    Ink ink = Ink::None;   // colour of its text
    float heat = -1;       // 0..1 heat wash behind it; < 0 = none
};

struct GridRow {
    u64 key = 0;                       // stable identity (selection survives refreshes)
    u64 data = 0;                      // caller payload (pid, index, ...)
    std::vector<std::wstring> cells;   // indexed by column id (0..n-1)
    std::vector<double> sortNum;       // optional numeric sort key per column (NaN/absent = sort by text)
    int image = 0;                     // first-column icon (ImageStore id)
    wchar_t glyph = 0;                 // or a glyph
    Ink glyphInk = Ink::None;          // its colour by meaning; None: glyphColor
    ui::Color glyphColor;              // its colour when that is no more than a colour (a graph's series)
    bool dim = false;
    RowChange change = RowChange::None;
    std::vector<GridCellStyle> styles;   // at most one per column; see style()
    int depth = 0;

    GridCellStyle& style(int column) {
        for (GridCellStyle& s : styles)
            if (s.column == column) return s;
        styles.push_back(GridCellStyle{column});
        return styles.back();
    }
    void num(size_t col, double v) {
        if (sortNum.size() <= col) sortNum.resize(col + 1, std::numeric_limits<double>::quiet_NaN());
        sortNum[col] = v;
    }
};

// Fills one cell of a row. Columns are told apart by an enum class of their own in each list; this is
// the one place where its value becomes the position in the row. The second form also gives a number
// to sort by, for a column whose text would sort wrongly.
template <class Column>
void setCell(GridRow& row, Column column, std::wstring text) {
    const size_t at = static_cast<size_t>(column);
    if (row.cells.size() <= at) row.cells.resize(at + 1);
    row.cells[at] = std::move(text);
}
template <class Column>
void setCell(GridRow& row, Column column, std::wstring text, double sortBy) {
    setCell(row, column, std::move(text));
    row.num(static_cast<size_t>(column), sortBy);
}

// What a grid asks of the program around it.
struct GridHost {
    std::function<float()> rowHeight;
    std::function<std::wstring(const std::wstring& key)> readLayout;   // empty: nothing saved
    std::function<void(const std::wstring& key, const std::wstring& layout)> writeLayout;
};
// for a grid on a page: the row height of the options, layouts in the settings
GridHost gridHost(const PageContext& cx);

class Grid : public ui::Widget, public ui::TableModel {
public:
    explicit Grid(GridHost host);

    ui::Table* const table;

    // Setting up, in this order: the columns, the order until the user picks another, and the setting
    // that column layout and sort order are read from now and written to whenever the user changes them.
    void setColumns(std::vector<ui::TableColumn> cols);
    void initialSort(int columnId, bool descending = false);
    void keepLayout(std::wstring key);

    // What other programs call the list, and what it is called for those who cannot see it (see
    // ui::Widget::scriptId and accessName).
    void nameList(std::wstring id, std::wstring name) {
        table->scriptId = std::move(id);
        table->accessName = std::move(name);
    }

    void stretchColumn(int columnId) { table->flexColumnId = columnId; }   // takes the width nobody else needs
    // What an empty list says: why there is nothing in it, and what it says instead when there are
    // rows but none passes the filter.
    void setEmptyText(std::wstring noRows, std::wstring noneMatch = L"Nothing matches the filter");
    void copySelection() { table->copySelection(); }

    void setRows(std::vector<GridRow> rows);
    void setFilter(const std::wstring& text);   // see filterWords(); a word is looked for in the visible columns
    const std::wstring& filter() const { return filterText_; }
    void refreshView();   // re-apply filter + sort
    int total() const { return (int)rows_.size(); }
    int shown() const { return (int)view_.size(); }
    const GridRow* rowAt(int row) const;
    const GridRow* focused() const;
    const GridRow* single() const;   // the selected row when exactly one is selected
    std::vector<const GridRow*> selected() const;

    std::function<void(const GridRow* row, int col, ui::Point pos)> onContext;
    std::function<void(const GridRow& row)> onActivate;
    std::function<bool(const ui::KeyEvent& e)> onKey;
    std::function<void()> onSelection;
    std::function<std::wstring(const GridRow& row, int col)> onTooltip;
    std::function<bool(wchar_t)> onChar;

    // Widget
    void layout() override;
    void paint(ui::Canvas& c) override;

    // TableModel
    int rowCount() const override { return (int)view_.size(); }
    u64 rowKey(int row) const override;
    int rowOfKey(u64 key) const override;
    void rowInfo(int row, ui::TableRowInfo& info) const override;
    void cell(int row, int columnId, ui::TableCell& out) const override;
    std::wstring cellTooltip(int row, int columnId) const override;
    void sortBy(int columnId, bool descending) override;
    void activate(int row) override;
    void contextMenu(int row, int columnId, ui::Point pos) override;
    void selectionChanged() override;
    bool keyDown(const ui::KeyEvent& e) override;
    bool charTyped(wchar_t ch) override;

private:
    bool matches(const GridRow& r, const std::vector<int>& columnIds) const;
    void showEmptyText() { table->emptyText = rows_.empty() ? emptyNoRows_ : emptyNoneMatch_; }

    GridHost host_;
    std::wstring layoutKey_;   // empty: the layout is not kept
    std::vector<GridRow> rows_;
    std::vector<int> view_;   // indices into rows_, in the order shown
    std::unordered_map<u64, int> keyToView_;
    std::wstring filterText_;
    std::vector<FilterWord> filterWords_;
    std::wstring emptyNoRows_, emptyNoneMatch_;
};

}   // namespace app
