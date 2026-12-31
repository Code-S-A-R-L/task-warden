// What the mouse and the keyboard do to a table (see ui/table.h).
//
// The rows and columns can change between any two events, and during a call to the model or to one
// of the table's own handlers. So a press remembers the row's key and the column's id, every event
// begins by looking at the columns as they are now, and a call that leaves the table is the last
// thing its function does (or is followed by a check that the table is still there).
#include <cmath>

#include "ui/table_header.h"

namespace ui {

namespace {
constexpr float kReorderStart = 6;                         // DIPs a heading is dragged before it comes loose
constexpr float kExpanderEarly = 2, kExpanderReach = 18;   // around the arrow of a row with children
constexpr float kCharStep = 24;            // DIPs for one of the "characters" that a horizontal wheel notch counts in
constexpr float kArrowStep = 60;           // DIPs for the arrow keys left and right
constexpr float kMenuX = 60;               // where the menu key opens the menu of a row, from the left edge
constexpr double kTypeAheadPause = 1.0;    // seconds without a key after which typing starts afresh
constexpr double kTypeAheadLimit = 0.05;   // seconds that looking for one typed character may take
}   // namespace

// ---------------------------------------------------------------- pressing
void Table::endPress() {
    drag_ = Drag::None;
    dragColumnId_ = -1;
    reorderTarget_ = -1;
    pressedHeader_ = false;
    pressKey_.reset();
    pendingDeselect_ = false;
}

bool Table::onMouseDown(const MouseEvent& e) {
    if (!model_) return false;
    computeColumns();
    endPress();
    if (e.button == MouseButton::Right) return pressForMenu(e);
    if (e.button != MouseButton::Left) return false;
    return headerRect().contains(e.pos) ? pressHeader(e) : pressRow(e);
}

bool Table::pressForMenu(const MouseEvent& e) {
    drag_ = Drag::MenuPress;
    clickedKey_.reset();
    pressedHeader_ = headerRect().contains(e.pos);
    if (pressedHeader_) return true;
    const int row = rowAt(e.pos.y);
    if (row < 0) {
        clearSelection();
        return true;
    }
    pressKey_ = data()->rowKey(row);
    if (!selected_.count(*pressKey_)) setFocusRow(row, Select::Only, Reveal::No);
    return true;
}

bool Table::pressHeader(const MouseEvent& e) {
    clickedKey_.reset();
    dragStartX_ = e.pos.x;
    if (const int edge = resizeEdgeAt(e.pos); edge >= 0) {
        if (e.clicks >= 2)
            autoFitColumn(columnAt(edge).id);
        else
            startResize(edge, e.pos.x);
        return true;
    }
    if (const int ci = colAt(e.pos.x); ci >= 0) {
        drag_ = Drag::HeaderClick;
        dragColumnId_ = columnAt(ci).id;
    }
    return true;
}

// Is this point of a row its expander? (The heading of a group has it at the left edge.)
bool Table::onExpander(float x, const TableRowInfo& info) const {
    float at = bounds.x;
    if (!info.isGroup) {
        const int ci = treeColumnId >= 0 ? placeOf(treeColumnId) : -1;
        if (ci < 0) return false;
        at = colScreenX(cols_[(size_t)ci]) + (float)info.depth * kIndent;
    }
    at += kPad - kExpanderBack;
    return x >= at - kExpanderEarly && x < at + kExpanderReach;
}

void Table::toggleExpanded(int row) {
    accessChanged(AccessChange::Expanded, rowPart(row));
    model_->toggleExpand(row);
}

void Table::toggleRow(u64 key) {
    if (!selected_.erase(key)) selected_.insert(key);
    focusKey_ = anchorKey_ = key;
    hasFocusKey_ = true;
    invalidate();
    notifySelection();
}

bool Table::pressRow(const MouseEvent& e) {
    const int row = rowAt(e.pos.y);
    if (row < 0) {
        clickedKey_.reset();
        if (!e.mods.ctrl && !e.mods.shift) clearSelection();
        return true;
    }
    TableRowInfo info;
    data()->rowInfo(row, info);
    const u64 key = data()->rowKey(row);
    if (info.hasChildren && onExpander(e.pos.x, info)) {
        clickedKey_.reset();
        toggleExpanded(row);
        return true;
    }
    // Windows calls two clicks at one place a double click. In a list that re-sorts itself every
    // second they can have hit two different rows, and then they were two single clicks.
    if (e.clicks >= 2 && clickedKey_ == key) {
        clickedKey_.reset();   // (the first click has selected the row; nothing about the selection changes now)
        if (info.isGroup || (info.hasChildren && treeColumnId < 0))
            toggleExpanded(row);
        else
            model_->activate(row);
        return true;
    }
    clickedKey_ = key;
    drag_ = Drag::RowPress;
    pressKey_ = key;
    if (e.mods.ctrl && multiSelect) {
        toggleRow(key);
    } else if (e.mods.shift && multiSelect) {
        setFocusRow(row, Select::Extend, Reveal::No);
    } else if (selected_.count(key) && selected_.size() > 1) {
        pendingDeselect_ = true;
        focusKey_ = key;
        hasFocusKey_ = true;
        invalidate();
    } else {
        setFocusRow(row, Select::Only, Reveal::No);
    }
    return true;
}

// ---------------------------------------------------------------- moving
Table::Hover Table::hoverAt(Point p) const {
    if (headerRect().contains(p)) return Hover{-1, colAt(p.x), resizeEdgeAt(p)};
    if (vbar_->visible && vbar_->bounds.contains(p)) return Hover{};
    return Hover{rowAt(p.y), -1, -1};
}

void Table::refreshHover() {
    const Window* w = window();
    hover_ = w && w->hover() == this ? hoverAt(w->mousePos()) : Hover{};
}

// ---------------------------------------------------------------- resizing a column
// The edge that is dragged stays under the pointer: what is left of it does not move, what is right
// of it moves along. The flexible column would get in the way of that. As long as it takes up the
// spare width it gives and takes the difference itself, and an edge to the right of it does not
// move at all. So it is held at the width it is shown with, from the press on. (To the left of it
// an edge follows the pointer anyway, and it may go on filling up the table.)
void Table::startResize(int ci, float x) {
    const TableColumn& col = columnAt(ci);
    const int fi = flexColumnId >= 0 ? placeOf(flexColumnId) : -1;
    resize_ = ResizeStart{};
    resize_.shown = cols_[(size_t)ci].w;
    resize_.grab = x - edgeOf(cols_[(size_t)ci]);
    resize_.scrollX = scrollX_;
    resize_.width = col.width;
    resize_.held = flexHeld_;
    if (fi >= 0) {
        resize_.flexWidth = columnAt(fi).width;
        resize_.stretched = isHeld(columnAt(fi)) || cols_[(size_t)fi].w > columnAt(fi).width;
    }
    drag_ = Drag::Resize;
    dragColumnId_ = col.id;
    if (fi >= 0 && fi <= ci) {
        holdFlexColumn();
        updateGeometry();
    }
    invalidate();
}

void Table::dragColumn(float x) {
    TableColumn* col = column(dragColumnId_);
    const int ci = placeOf(dragColumnId_);
    if (!col || ci < 0) {   // the owner has taken it away
        endPress();
        return;
    }
    const ColPos& at = cols_[(size_t)ci];
    // Nothing jumps because a column was wider or narrower than a drag could make it. The edge of a
    // column that does not scroll has to stay in the table, or it could not be taken hold of again.
    const float least = std::min(col->minWidth, resize_.shown);
    const float most =
        std::max(at.frozen ? std::min(kMaxColumnWidth, bounds.w - kResizeGrip) : kMaxColumnWidth, resize_.shown);
    const float wanted = x - resize_.grab - colScreenX(at);
    const float width =
        x == dragStartX_ && scrollX_ == resize_.scrollX ? resize_.shown : std::max(least, std::min(wanted, most));
    if (width == col->width) return;
    col->width = width;
    if (col->id == flexColumnId && flexHeld_) {
        flexHeld_->width = width;
        flexHeld_->own = std::min(flexHeld_->own, width);
    }
    updateGeometry();
    invalidate();
}

void Table::endResize() {
    const TableColumn* col = column(dragColumnId_);
    // a click on the edge, no more: the flexible column is as free as it was
    if (!col || col->width == resize_.shown) {
        undoResize();
        return;
    }
    // With no width to spare, neither at the press nor now, it need not be held for things to stay
    // where they are, and can take up width again when the window is made larger.
    if (col->id != flexColumnId && !resize_.stretched && contentW_ >= bounds.w) flexHeld_ = resize_.held;
    endPress();
    updateGeometry();   // (now the columns have to fill the view again, if it was scrolled)
    refreshHover();
    fire(onLayoutChanged);
}

void Table::undoResize() {
    if (TableColumn* col = column(dragColumnId_)) col->width = resize_.width;
    if (TableColumn* flex = column(flexColumnId); flex && resize_.stretched) flex->width = resize_.flexWidth;
    flexHeld_ = resize_.held;
    endPress();
    updateGeometry();
    refreshHover();
}

void Table::dragToPlace(float x) {
    int target = (int)cols_.size();
    for (int i = 0; i < (int)cols_.size(); ++i) {
        if (x >= colScreenX(cols_[(size_t)i]) + cols_[(size_t)i].w / 2) continue;
        target = i;
        break;
    }
    if (freezeFirstColumn && target == 0) target = 1;
    if (target == reorderTarget_) return;
    reorderTarget_ = target;
    invalidate();
}

void Table::onMouseMove(const MouseEvent& e) {
    computeColumns();
    if (drag_ == Drag::HeaderClick && std::abs(e.pos.x - dragStartX_) > kReorderStart) {
        const int ci = placeOf(dragColumnId_);
        if (ci >= 0 && !cols_[(size_t)ci].frozen) drag_ = Drag::Reorder;
    }
    if (drag_ == Drag::Resize)
        dragColumn(e.pos.x);
    else if (drag_ == Drag::Reorder)
        dragToPlace(e.pos.x);
    if (drag_ != Drag::None) return;
    const Hover now = hoverAt(e.pos);
    if (now == hover_) return;
    hover_ = now;
    invalidateQuiet();   // only which row, heading or edge is lit changed: other rows' pictures stay good
}

void Table::onMouseLeave() {
    if (hover_ == Hover{}) return;
    hover_ = Hover{};
    invalidateQuiet();
}

// ---------------------------------------------------------------- releasing
void Table::onMouseUp(const MouseEvent& e) {
    computeColumns();
    if (drag_ == Drag::Resize) {
        dragColumn(e.pos.x);   // (the pointer may have gone on since it was last heard of)
        invalidate();
        if (drag_ == Drag::Resize) endResize();
        return;
    }
    const Drag what = drag_;
    const int columnId = dragColumnId_, target = reorderTarget_;
    const bool header = pressedHeader_, deselect = pendingDeselect_;
    const std::optional<u64> key = pressKey_;
    endPress();
    if (what == Drag::None) return;
    invalidate();
    switch (what) {
        case Drag::HeaderClick: releaseHeader(e, columnId); break;
        case Drag::Reorder: releaseReorder(columnId, target); break;
        case Drag::MenuPress: releaseForMenu(e, header, key); break;
        case Drag::RowPress: {
            const int row = rowAt(e.pos.y);
            if (deselect && row >= 0 && data()->rowKey(row) == key) setFocusRow(row, Select::Only, Reveal::No);
            break;
        }
        default: break;
    }
}

// The mouse was taken away, or Esc pressed, in the middle of it: everything is as before.
void Table::onCaptureLost() {
    if (drag_ == Drag::Resize) undoResize();
    endPress();
    invalidate();
}

void Table::releaseHeader(const MouseEvent& e, int columnId) {
    const int ci = headerRect().contains(e.pos) ? colAt(e.pos.x) : -1;
    if (ci >= 0 && columnAt(ci).id == columnId) sortByColumn(columnId);
}

void Table::sortByColumn(int columnId) {
    const TableColumn* col = column(columnId);
    if (!col || !col->sortable) return;
    if (sortColumn == columnId)
        sortDescending = !sortDescending;
    else {
        sortColumn = columnId;
        sortDescending = col->defaultDescending;
    }
    invalidate();
    const Watch watch(this);
    if (model_) model_->sortBy(sortColumn, sortDescending);
    if (!watch.gone()) fire(onLayoutChanged);
}

void Table::releaseReorder(int columnId, int target) {
    const int from = placeOf(columnId);
    if (from < 0 || target < 0 || target == from || target == from + 1) return;
    const int src = cols_[(size_t)from].index;
    int dst = target < (int)cols_.size() ? cols_[(size_t)target].index : (int)columns_.size();
    TableColumn moved = std::move(columns_[(size_t)src]);
    columns_.erase(columns_.begin() + src);
    if (dst > src) --dst;
    columns_.insert(columns_.begin() + dst, std::move(moved));
    changedLayout();
}

void Table::releaseForMenu(const MouseEvent& e, bool pressedHeader, std::optional<u64> key) {
    if (!bounds.contains(e.pos) || headerRect().contains(e.pos) != pressedHeader) return;
    if (pressedHeader) {
        const int ci = colAt(e.pos.x);
        showColumnMenu(e.pos, ci >= 0 ? columnAt(ci).id : -1);
        return;
    }
    // The menu is for the row that was pressed, wherever the list has moved it since.
    if (!model_ || (key && data()->rowOfKey(*key) < 0)) return;
    const int ci = colAt(e.pos.x);
    model_->rowMenu(key, ci >= 0 ? columnAt(ci).id : -1, e.pos);
}

// ---------------------------------------------------------------- wheel, pointer, tooltip
bool Table::onWheel(const MouseEvent&, float dx, float dy) {
    const Window* w = window();
    const WheelSteps wheel = w ? w->wheel() : WheelSteps{};
    if (dy != 0) {
        const double rows = wheel.byPage ? std::max(1, rowsInView() - 1) : (double)wheel.lines;
        scrollTo(targetY_ - dy * rows * rowStep_);
    }
    if (dx != 0) {
        scrollX_ = std::clamp(scrollX_ + dx * wheel.chars * kCharStep, 0.f, maxScrollX());
        refreshHover();
        invalidate();
    }
    return true;
}

HCURSOR Table::cursor(Point p) {
    if (drag_ == Drag::Resize || (drag_ == Drag::None && resizeEdgeAt(p) >= 0)) return LoadCursorW(nullptr, IDC_SIZEWE);
    return nullptr;
}

std::wstring Table::tooltip(Point p) {
    Window* w = window();
    if (!model_ || !w) return {};
    computeColumns();
    Canvas& c = w->canvas();
    const int ci = colAt(p.x);
    if (ci < 0) return {};
    const TableColumn& col = columnAt(ci);
    const float shown = cols_[(size_t)ci].w;
    if (headerRect().contains(p)) {
        if (!col.tip.empty()) return col.tip;
        return c.textWidth(col.title, Font::SmallBold) > shown - 2 * kPad ? col.title : std::wstring();
    }
    const int row = rowAt(p.y);
    if (row < 0) return {};
    std::wstring tip = data()->cellTooltip(row, col.id);
    if (!tip.empty()) return tip;
    TableCell cell;
    // what is cut off in the list can be read here
    return measureCell(c, row, col, cell) > shown + 1 ? cell.text : std::wstring();
}

// ---------------------------------------------------------------- keyboard
void Table::moveFocus(int delta, const Mods& mods) {
    const int n = rowCount();
    if (n == 0) return;
    int cur = focusRow();
    if (cur < 0) cur = delta > 0 ? -1 : n;
    setFocusRow(std::clamp(cur + delta, 0, n - 1),
                mods.shift  ? Select::Extend
                : mods.ctrl ? Select::Keep
                            : Select::Only,
                Reveal::Yes);
}

// The arrow keys left and right: in a tree they close and open rows and go to the parent and to the
// first child, in a plain list they scroll.
void Table::moveSideways(bool left) {
    const int row = focusRow();
    TableRowInfo info;
    if (row >= 0) data()->rowInfo(row, info);
    if (row < 0 || (treeColumnId < 0 && !info.isGroup)) {
        scrollX_ = std::clamp(scrollX_ + (left ? -kArrowStep : kArrowStep), 0.f, maxScrollX());
        refreshHover();
        invalidate();
    } else if (info.hasChildren && info.expanded == left) {
        toggleExpanded(row);
    } else if (!left) {   // open already: to the first child
        if (info.hasChildren && row + 1 < rowCount()) setFocusRow(row + 1, Select::Only, Reveal::Yes);
    } else if (const int up = parentRow(row, info); up >= 0) {
        setFocusRow(up, Select::Only, Reveal::Yes);
    }
}

// The row that this one lies in, or the heading of its group. -1: none.
int Table::parentRow(int row, const TableRowInfo& info) const {
    for (int r = row - 1; r >= 0; --r) {
        TableRowInfo up;
        data()->rowInfo(r, up);
        if (up.depth < info.depth || (up.isGroup && !info.isGroup)) return r;
    }
    return -1;
}

// The space bar selects the row the keyboard is on, which Ctrl+arrow has moved to without selecting
// it; with Ctrl it joins the selection or leaves it. False: in the middle of typing a name it is a
// letter like any other.
bool Table::selectByKey(bool ctrl) {
    const int row = focusRow();
    if (row < 0 || (typeAhead && !typeBuf_.empty() && tw::monotonicSeconds() - typeTime_ <= kTypeAheadPause))
        return false;
    if (ctrl && multiSelect)
        toggleRow(focusKey_);
    else
        setFocusRow(row, Select::Only, Reveal::Yes);
    return true;
}

// The menu of the row the keyboard is on, beside it if it can be seen; otherwise that of the list. As
// with the mouse the row is selected first, if it is not: what the menu offers is for what is selected.
void Table::openMenuByKey() {
    int row = focusRow();
    if (row >= 0 && !selected_.count(focusKey_)) {
        const Watch watch(this);
        setFocusRow(row, Select::Only, Reveal::Yes);
        if (watch.gone() || !model_) return;
        row = focusRow();
    }
    const Rect body = bodyRect();
    float y = body.y + kPad;
    if (row >= 0)
        y = std::clamp((float)((double)(originPx(body) + (i64)row * rowPx_ + rowPx_ / 2) / scale_), body.y,
                       std::max(body.y, body.b() - 4));
    model_->rowMenu(row >= 0 ? std::optional<u64>(focusKey_) : std::nullopt, cols_.empty() ? -1 : columnAt(0).id,
                    Point{bounds.x + kMenuX, y});
}

bool Table::onKey(const KeyEvent& e) {
    // (What the headings have no use for is not for the rows either: Delete there must not end what is
    // selected here.)
    if (!model_ || header_->isFocused()) return false;
    const Watch watch(this);
    if (model_->keyDown(e) || watch.gone()) return true;
    if (!model_) return false;
    computeColumns();
    const int n = rowCount(), page = std::max(1, rowsInView() - 1);
    const bool ctrl = e.mods.ctrl && !e.mods.alt;   // (AltGr is Ctrl+Alt, and makes letters)
    switch (e.vk) {
        case VK_UP: moveFocus(-1, e.mods); return true;
        case VK_DOWN: moveFocus(1, e.mods); return true;
        case VK_PRIOR: moveFocus(-page, e.mods); return true;
        case VK_NEXT: moveFocus(page, e.mods); return true;
        case VK_HOME: moveFocus(-n, e.mods); return true;
        case VK_END: moveFocus(n, e.mods); return true;
        case VK_LEFT: moveSideways(true); return true;
        case VK_RIGHT: moveSideways(false); return true;
        case VK_SPACE: return selectByKey(ctrl);
        case VK_RETURN:
            if (const int row = focusRow(); row >= 0 && !e.repeat) model_->activate(row);
            return true;
        case VK_F10:
            if (!e.mods.shift) break;
            openMenuByKey();
            return true;
        case VK_APPS: openMenuByKey(); return true;
        case 'A':
            if (!ctrl) break;
            selectAll();
            return true;
        case 'C':
            if (!ctrl) break;
            copySelection();
            return true;
        case VK_ESCAPE:
            if (selected_.empty()) break;
            clearSelection();
            return true;
    }
    return false;
}

// The column that typing searches: the one the owner names, or else the one that says what a row is
// - not simply the first on the screen, which the user can drag away or hide.
int Table::typeAheadColumn() const {
    if (typeAheadColumnId >= 0) return typeAheadColumnId;
    if (treeColumnId >= 0) return treeColumnId;
    int id = columns_.empty() ? 0 : columns_[0].id;
    for (const TableColumn& c : columns_)
        id = std::min(id, c.id);
    return id;
}

bool Table::onChar(wchar_t ch) {
    if (!model_) return false;
    const Watch watch(this);
    if (model_->charTyped(ch) || watch.gone()) return true;
    if (!model_ || !typeAhead || ch < 0x20 || columns_.empty()) return false;
    const double t0 = tw::monotonicSeconds();
    if (t0 - typeTime_ > kTypeAheadPause) typeBuf_.clear();
    typeTime_ = t0;
    typeBuf_.push_back(ch);
    const int n = rowCount();
    if (n == 0) return true;
    // One letter goes to the next row that begins with it, the same letter again to the one after
    // that. A longer beginning is looked for from the current row on.
    const bool oneLetter =
        std::all_of(typeBuf_.begin(), typeBuf_.end(), [&](wchar_t c) { return towlower(c) == towlower(typeBuf_[0]); });
    const std::wstring_view wanted = oneLetter ? std::wstring_view(typeBuf_).substr(0, 1) : std::wstring_view(typeBuf_);
    const int from = std::max(0, focusRow() + (oneLetter ? 1 : 0)), columnId = typeAheadColumn();
    TableCell cell;
    for (int i = 0; i < n; ++i) {
        const int r = (from + i) % n;
        cell.reset();
        data()->cell(r, columnId, cell);
        if (tw::startsWithI(cell.text, wanted)) {
            setFocusRow(r, Select::Only, Reveal::Yes);
            break;
        }
        // In a very long list the search ends unfinished rather than hold the window up at every key.
        if ((i & 63) == 63 && tw::monotonicSeconds() - t0 > kTypeAheadLimit) break;
    }
    return true;
}

}   // namespace ui
