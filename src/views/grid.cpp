#include "views/grid.h"

#include <cmath>

#include "views/page_context.h"

namespace app {

using namespace tw;
using namespace ui;

Color inkColor(const Theme& t, Ink ink) {
    switch (ink) {
        case Ink::None: break;
        case Ink::Good: return t.good;
        case Ink::Warning: return t.warning;
        case Ink::Critical: return t.critical;
        case Ink::Faint: return t.text3;
    }
    return t.text;
}

Color changeTint(const Theme& t, RowChange change) {
    return (change == RowChange::Removed ? t.critical : t.good).alpha(0.13f);
}

GridHost gridHost(const PageContext& cx) {
    GridHost host;
    host.rowHeight = [&options = cx.options] {
        return options.rowHeight();
    };
    host.readLayout = [&settings = cx.settings](const std::wstring& key) {
        return settings.str(key);
    };
    host.writeLayout = [&settings = cx.settings](const std::wstring& key, const std::wstring& layout) {
        settings.set(key, layout);
    };
    return host;
}

Grid::Grid(GridHost host) : table(add<Table>()), host_(std::move(host)) {
    table->setRowHeight(host_.rowHeight());
    table->onLayoutChanged = [this] {
        if (!layoutKey_.empty()) host_.writeLayout(layoutKey_, table->saveLayout());
        if (!filterWords_.empty()) refreshView();   // which columns are visible decides what the filter finds
    };
    table->setModel(this);
}

void Grid::setColumns(std::vector<TableColumn> cols) {
    table->setColumns(std::move(cols));
}

void Grid::keepLayout(std::wstring key) {
    layoutKey_ = std::move(key);
    const std::wstring saved = host_.readLayout(layoutKey_);
    if (saved.empty()) return;
    table->loadLayout(saved);
    if (!rows_.empty()) refreshView();
}

void Grid::initialSort(int columnId, bool descending) {
    table->sortColumn = columnId;
    table->sortDescending = descending;
    if (!rows_.empty()) refreshView();
}

void Grid::setEmptyText(std::wstring noRows, std::wstring noneMatch) {
    emptyNoRows_ = std::move(noRows);
    emptyNoneMatch_ = std::move(noneMatch);
    showEmptyText();
    invalidate();
}

void Grid::layout() {
    table->setRowHeight(host_.rowHeight());
    table->setBounds(bounds);
}

void Grid::paint(Canvas& c) {
    paintChildren(c);
}

void Grid::setRows(std::vector<GridRow> rows) {
    rows_ = std::move(rows);
    // Keys are what selection goes by, so no two rows may share one. A row whose key is taken (the
    // same name listed twice, or two names with the same hash) gets another, the same one each time
    // the rows come in the same order.
    std::unordered_set<u64> taken;
    taken.reserve(rows_.size());
    constexpr u64 kNextKey = 0x9E3779B97F4A7C15ull;   // any large odd number: repeated adding does not come back round
    for (GridRow& r : rows_)
        while (!taken.insert(r.key).second)
            r.key += kNextKey;
    refreshView();
}

void Grid::setFilter(const std::wstring& text) {
    if (text == filterText_) return;
    filterText_ = text;
    filterWords_ = filterWords(text);
    refreshView();
}

bool Grid::matches(const GridRow& r, const std::vector<int>& columnIds) const {
    for (const FilterWord& word : filterWords_) {
        bool found = false;
        for (int id : columnIds) {
            if (id >= 0 && (size_t)id < r.cells.size() && containsI(r.cells[(size_t)id], word.text)) {
                found = true;
                break;
            }
        }
        if (found == word.exclude) return false;
    }
    return true;
}

void Grid::refreshView() {
    // Only what is on screen can match: a row that stays because of a hidden column looks like a mistake.
    std::vector<int> visibleIds;
    for (const TableColumn& c : table->columns)
        if (c.visible) visibleIds.push_back(c.id);
    view_.clear();
    view_.reserve(rows_.size());
    for (int i = 0; i < (int)rows_.size(); ++i)
        if (matches(rows_[(size_t)i], visibleIds)) view_.push_back(i);
    showEmptyText();

    if (table->sortColumn >= 0) {
        const size_t col = (size_t)table->sortColumn;
        const bool desc = table->sortDescending;
        const std::wstring none;
        std::stable_sort(view_.begin(), view_.end(), [&](int a, int b) {
            const GridRow& x = rows_[(size_t)a];
            const GridRow& y = rows_[(size_t)b];
            int r = 0;
            const bool xn = col < x.sortNum.size() && !std::isnan(x.sortNum[col]);
            const bool yn = col < y.sortNum.size() && !std::isnan(y.sortNum[col]);
            if (xn && yn)
                r = x.sortNum[col] < y.sortNum[col] ? -1 : x.sortNum[col] > y.sortNum[col] ? 1 : 0;
            else if (xn != yn)
                r = xn ? 1 : -1;   // rows without a value sort first ascending, last descending
            else
                r = compareI(col < x.cells.size() ? x.cells[col] : none, col < y.cells.size() ? y.cells[col] : none);
            return desc ? r > 0 : r < 0;
        });
    }
    keyToView_.clear();
    keyToView_.reserve(view_.size());
    for (int i = 0; i < (int)view_.size(); ++i)
        keyToView_[rows_[(size_t)view_[(size_t)i]].key] = i;
    table->dataChanged();
}

const GridRow* Grid::rowAt(int row) const {
    return (row >= 0 && row < (int)view_.size()) ? &rows_[(size_t)view_[(size_t)row]] : nullptr;
}

const GridRow* Grid::focused() const {
    int r = table->focusRow();
    const GridRow* gr = rowAt(r);
    return (gr && table->isSelected(gr->key)) ? gr : nullptr;
}

const GridRow* Grid::single() const {
    if (table->selection().size() != 1) return nullptr;
    auto it = keyToView_.find(*table->selection().begin());
    return it == keyToView_.end() ? nullptr : rowAt(it->second);
}

std::vector<const GridRow*> Grid::selected() const {
    std::vector<const GridRow*> out;
    for (int r : table->selectedRows())
        if (const GridRow* gr = rowAt(r)) out.push_back(gr);
    return out;
}

u64 Grid::rowKey(int row) const {
    const GridRow* r = rowAt(row);
    return r ? r->key : 0;
}

int Grid::rowOfKey(u64 key) const {
    auto it = keyToView_.find(key);
    return it == keyToView_.end() ? -1 : it->second;
}

void Grid::rowInfo(int row, TableRowInfo& info) const {
    const GridRow* r = rowAt(row);
    if (!r) return;
    info.dim = r->dim;
    info.depth = r->depth;
    if (r->change != RowChange::None) {
        if (Window* w = window()) {
            info.hasTint = true;
            info.tint = changeTint(w->theme(), r->change);
        }
    }
}

void Grid::cell(int row, int columnId, TableCell& out) const {
    const GridRow* r = rowAt(row);
    if (!r || columnId < 0) return;
    if ((size_t)columnId < r->cells.size()) out.text = r->cells[(size_t)columnId];
    Window* w = window();
    if (columnId == 0) {
        out.image = r->image;
        out.glyph = r->glyph;
        out.glyphColor = r->glyphInk != Ink::None && w ? inkColor(w->theme(), r->glyphInk) : r->glyphColor;
    }
    for (const GridCellStyle& s : r->styles) {
        if (s.column != columnId) continue;
        if (s.ink != Ink::None && w) {
            out.hasColor = true;
            out.color = inkColor(w->theme(), s.ink);
        }
        if (s.heat >= 0) out.heat = s.heat;
    }
}

std::wstring Grid::cellTooltip(int row, int columnId) const {
    const GridRow* r = rowAt(row);
    return r && onTooltip ? onTooltip(*r, columnId) : std::wstring();
}

void Grid::sortBy(int, bool) {
    refreshView();
}   // (the table has already noted which column and which way)

void Grid::activate(int row) {
    const GridRow* r = rowAt(row);
    if (r && onActivate) onActivate(*r);
}

void Grid::contextMenu(int row, int columnId, Point pos) {
    if (onContext) onContext(rowAt(row), columnId, pos);
}

void Grid::selectionChanged() {
    if (onSelection) onSelection();
}

bool Grid::keyDown(const KeyEvent& e) {
    return onKey ? onKey(e) : false;
}

bool Grid::charTyped(wchar_t ch) {
    return onChar ? onChar(ch) : false;
}

}   // namespace app
