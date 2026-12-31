// What a table tells those who cannot see it (see ui/access_info.h): a grid of rows and cells, every
// row with the name of what it stands for, and the headings as things that can be gone to and pressed.
//
// Nothing is kept for this. A row or a cell is described when somebody asks for it, from the model, as
// it is drawn: a list of five hundred rows costs nothing until then.
#include "ui/controls_words.h"
#include "ui/table_header.h"

namespace ui {

namespace {
// So many rows are gone through one after the other by a program that asks for "everything in the
// list". A longer list (a log, the open files of the whole system) shows it those around the view; the
// others can be asked for by their number (cellAt), and the arrow keys and typing get to every one.
constexpr int kMostListed = 5000;
}   // namespace

// ================================================================ the table
void Table::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = words::kList;
    out.rows = rowCount();
    out.columns = (int)cols_.size();
    out.severalSelected = multiSelect;
    if (out.rows == 0) out.status = emptyText;
}

FocusCue Table::focusCue() const {
    const Window* w = window();
    if (!w || !w->keysInUse() || focusRow() >= 0) return {};
    return FocusCue{bodyRect(), 2};
}

int Table::firstListedRow() const {
    const int n = rowCount();
    if (n <= kMostListed) return 0;
    const int seen = (int)(scrollY_ / rowStep_);
    return std::clamp(seen - kMostListed / 2, 0, n - kMostListed);
}

Rect Table::rowRect(int row) const {
    const Rect body = bodyRect();
    return Rect{body.x, (float)((double)(originPx(body) + (i64)row * rowPx_) / scale_), body.w, (float)rowStep_};
}

bool Table::describeRow(int row, PartInfo& out) const {
    TableRowInfo info;
    data()->rowInfo(row, info);
    // What the row is about: the text of the column that says so, or of the first that says anything.
    TableCell cell;
    data()->cell(row, typeAheadColumn(), cell);
    for (int i = 0; i < (int)cols_.size() && cell.text.empty(); ++i) {
        cell.reset();
        data()->cell(row, columnAt(i).id, cell);
    }
    out.role = Role::Row;
    out.name = std::move(cell.text);
    out.bounds = rowRect(row);
    out.onScreen = out.bounds.intersects(bodyRect());
    out.focusable = out.revealable = true;
    out.pressable = !info.isGroup;
    out.selected = isSelected(data()->rowKey(row));
    if (info.hasChildren) out.expanded = info.expanded;
    if (treeColumnId >= 0) out.level = info.depth + 1;
    out.position = row + 1;
    out.count = rowCount();
    out.row = row;
    return true;
}

bool Table::describeCell(int row, int columnId, PartInfo& out) const {
    const int ci = placeOf(columnId);
    if (ci < 0) return false;
    const ColPos& cp = cols_[(size_t)ci];
    TableCell cell;
    data()->cell(row, columnId, cell);
    out.role = Role::Cell;
    out.name = std::move(cell.text);
    out.id = tw::format(L"column.%d", columnId);
    out.help = data()->cellTooltip(row, columnId);
    if (out.name.empty()) out.name = withoutAside(out.help);   // (a cell that shows a picture and nothing else)
    if (!cell.total.empty()) out.status = tw::format(words::kWithBranch, cell.total.c_str());
    const Rect line = rowRect(row);
    out.bounds = Rect{colScreenX(cp), line.y, cp.w, line.h};
    const Rect body = bodyRect();
    out.onScreen = out.bounds.intersects(body) && (cp.frozen || out.bounds.r() > body.x + frozenW_);
    out.revealable = true;
    out.row = row;
    out.column = ci;
    return true;
}

bool Table::describePart(const Part& part, PartInfo& out) const {
    const int row = model_ && !part.whole() ? data()->rowOfKey(part.key) : -1;
    if (row < 0) return false;
    if (!(part.kind == kRowPart ? describeRow(row, out) : describeCell(row, part.sub, out))) return false;
    out.enabled = isEnabledInTree();
    return true;
}

// ---------------------------------------------------------------- the tree they make: rows, and cells in them
int Table::partCount(const Part& of) const {
    if (of.whole()) return std::min(rowCount(), kMostListed);
    return of.kind == kRowPart ? (int)cols_.size() : 0;
}

Part Table::partAt(const Part& of, int index) const {
    if (index < 0 || index >= partCount(of)) return {};
    if (of.whole()) return rowPart(firstListedRow() + index);
    return Part{kCellPart, of.key, columnAt(index).id};
}

int Table::indexOfPart(const Part& part) const {
    const int row = model_ && !part.whole() ? data()->rowOfKey(part.key) : -1;
    if (row < 0) return -1;
    if (part.kind == kCellPart) return placeOf(part.sub);
    const int index = row - firstListedRow();
    return index < partCount(Part{}) ? std::max(index, -1) : -1;
}

Part Table::partAround(const Part& part) const {
    return part.kind == kCellPart ? Part{kRowPart, part.key} : Part{};
}

Part Table::partUnder(Point p) const {
    const int row = rowAt(p.y), ci = colAt(p.x);
    if (row < 0) return {};
    return ci >= 0 ? cellAt(row, ci) : rowPart(row);
}

Part Table::focusedPart() const {
    return focusRow() >= 0 ? Part{kRowPart, focusKey_} : Part{};
}

std::vector<Part> Table::selectedParts() const {
    std::vector<Part> all;
    all.reserve(selected_.size());
    for (const int row : selectedRows())
        all.push_back(rowPart(row));
    return all;
}

Part Table::cellAt(int row, int column) const {
    if (row < 0 || row >= rowCount() || column < 0 || column >= (int)cols_.size()) return {};
    return Part{kCellPart, data()->rowKey(row), columnAt(column).id};
}

std::vector<PartRef> Table::headingsOf(const Part& of) const {
    std::vector<PartRef> all;
    if (of.whole()) {
        for (int i = 0; i < header_->itemCount(); ++i)
            all.push_back(PartRef{header_, header_->partAt(Part{}, i)});
    } else if (const int ci = of.kind == kCellPart ? placeOf(of.sub) : -1; ci >= 0) {
        all.push_back(PartRef{header_, header_->partAt(Part{}, ci)});
    }
    return all;
}

void Table::actOn(const Part& part, PartAction what) {
    const int row = model_ && !part.whole() ? data()->rowOfKey(part.key) : -1;
    if (row < 0) return;
    if (what == PartAction::Reveal) {
        scrollToRow(row);
        if (part.kind == kCellPart) revealColumn(placeOf(part.sub));
        return;
    }
    TableRowInfo info;
    data()->rowInfo(row, info);
    switch (what) {   // (each of these ends in a call to the model: the last thing done here)
        case PartAction::Press: model_->activate(row); break;
        case PartAction::Select: setFocusRow(row, Select::Only, Reveal::Yes); break;
        case PartAction::AddToSelection:
            if (!multiSelect)
                setFocusRow(row, Select::Only, Reveal::Yes);
            else if (!isSelected(part.key))
                toggleRow(part.key);
            break;
        case PartAction::RemoveFromSelection:
            if (isSelected(part.key)) toggleRow(part.key);
            break;
        case PartAction::Expand:
        case PartAction::Collapse:
            if (info.hasChildren && info.expanded != (what == PartAction::Expand)) toggleExpanded(row);
            break;
        case PartAction::Focus: {
            const Watch watch(this);
            if (Window* w = window()) w->setFocus(this);
            if (!watch.gone()) setFocusRow(row, Select::Keep, Reveal::Yes);
            break;
        }
        default: break;
    }
}

// ================================================================ the headings
void TableHeader::describe(PartInfo& out) const {
    ItemGroup::describe(out);
    if (out.name.empty()) out.name = words::kHeadings;
}

void TableHeader::describeItem(int index, Item& out) const {
    const TableColumn& col = table_.columnAt(index);
    const Table::ColPos& cp = table_.cols_[(size_t)index];
    out.name = col.title.empty() ? words::kNoTitle : col.title;
    if (table_.showHeaderValues && !col.headerValue.empty()) out.name += L": " + col.headerValue;   // ("CPU: 12 %")
    out.id = tw::format(L"column.%d", col.id);
    out.help = col.tip;
    out.kind = col.sortable ? Item::Kind::Acts : Item::Kind::Shows;
    if (col.id == table_.sortColumn) out.status = table_.sortDescending ? words::kSortedDown : words::kSortedUp;
    // As much of it as can be seen: a heading can lie partly under one that does not scroll, or beyond
    // the edge.
    const float left = std::max(table_.colScreenX(cp), bounds.x + (cp.frozen ? 0.f : table_.frozenW_));
    const float right = std::min(table_.edgeOf(cp), bounds.r());
    out.bounds = Rect{left, bounds.y, std::max(0.f, right - left), bounds.h};
}

bool TableHeader::openItemMenu(int index) {
    Item it;
    describeItem(index, it);
    table_.showColumnMenu(Point{it.bounds.x, it.bounds.b()}, table_.columnAt(index).id);
    return true;
}

bool TableHeader::onKey(const KeyEvent& e) {
    if (e.vk == VK_DOWN && !e.mods.ctrl && !e.mods.alt) {   // to the rows, which are right below
        if (Window* w = window()) w->setFocus(&table_);
        return true;
    }
    return ItemGroup::onKey(e);
}

}   // namespace ui
