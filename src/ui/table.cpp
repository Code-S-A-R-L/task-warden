#include "ui/table.h"

#include <cmath>

#include "core/hardening.h"
#include "ui/canvas_context.h"
#include "ui/controls_words.h"
#include "ui/table_header.h"

namespace ui {

namespace {
// Measures of a cell, shared by measuring its content and drawing it (DIPs; see also Table::kPad).
constexpr float kIcon = 16, kIconStep = 23;   // an icon, and how far it pushes the text
constexpr float kBadge = 14, kBadgeStep = 16, kBadgeGap = 6, kBadgeRoom = 4;
constexpr float kTextSlack = 2;   // what a text needs beyond its measured width
constexpr float kTotalGap = 8;    // between a figure and the total beside it (TableCell::total)
// columns
// the most that fitting to the content gives it: one long command line must not push every other
// column out of view
constexpr float kMaxFitWidth = 640;
constexpr int kFitRows = 300;       // rows looked at for that
constexpr float kTitleSlack = 16;   // room for the sort arrow beside a title
// how thick the edge of a column is drawn while it can be taken hold of
constexpr float kHandle = 2;
constexpr float kArrow = 13;
// gliding
constexpr double kGlideRate = 30;   // per second: what is left of the way shrinks by e in 1/30 s
// DIPs per second at least: the last crawl towards the goal cost as many frames as the rest of the
// move
constexpr double kGlideLeast = 360;
// seconds: the time given to the first step, and to one that comes late
constexpr double kGlideFirst = 0.016, kGlideLongest = 0.05;
constexpr double kArrived = 0.5;   // DIPs from the goal

// A number with its sign, percent and separators - no formula, whatever a spreadsheet makes of
// other cells that begin with a sign.
bool isNumber(std::wstring_view s) {
    return s.find_first_not_of(L"+-0123456789., %") == std::wstring_view::npos;
}

// A cell as one field of tab-separated text. Cells quote names, paths and command lines of other
// programs: nothing in them may pass for the end of a field or a row, or for a formula.
std::wstring clipboardField(std::wstring_view cell) {
    std::wstring s(cell);
    for (wchar_t& ch : s)
        if (ch < 0x20) ch = L' ';
    if (!isNumber(s)) s = tw::spreadsheetSafe(s);
    if (s.empty() || s[0] != L'"') return s;
    // Only a quote at the very start makes a spreadsheet read on to the next one, over tabs and
    // line ends: such a field is quoted as a whole.
    std::wstring quoted = L"\"";
    for (const wchar_t ch : s) {
        if (ch == L'"') quoted += L'"';
        quoted += ch;
    }
    return quoted + L'"';
}
}   // namespace

bool Table::smoothScrolling = true;

// ---------------------------------------------------------------- model
TableModel::~TableModel() {
    if (shownBy_) shownBy_->model_ = nullptr;
}

Table::Table() {
    vbar_ = add<ScrollBar>(true);
    vbar_->onScroll = [this](double to) {
        scrollY_ = targetY_ = std::clamp(to, 0.0, maxScrollY());
        lastStep_ = 0;
        pinnedBottom_ = atBottom();
        refreshHover();
        invalidate();
    };
    hbar_ = add<ScrollBar>(false);
    hbar_->onScroll = [this](double to) {
        scrollX_ = std::clamp((float)to, 0.f, maxScrollX());
        refreshHover();
        invalidate();
    };
    vbar_->takesKeys = hbar_->takesKeys = false;   // (the arrow keys scroll the list itself)
    header_ = add<TableHeader>(*this);
}

Table::~Table() {
    if (model_) model_->shownBy_ = nullptr;
}

void Table::setModel(TableModel* m) {
    if (model_) model_->shownBy_ = nullptr;
    if (m && m->shownBy_) m->shownBy_->model_ = nullptr;   // a model is shown by one table
    model_ = m;
    if (m) m->shownBy_ = this;
    endPress();
    selected_.clear();
    hasFocusKey_ = false;
    clickedKey_.reset();
    scrollX_ = 0;
    scrollY_ = targetY_ = lastStep_ = 0;
    dataChanged();
}

// ---------------------------------------------------------------- geometry
// The table stands on whole pixels: its edges, the line between heading and rows, and the scroll bars.
// When it scrolls, its rows are moved inside the picture that is already there (paintQuiet), and that is
// the picture drawing gives only if no pixel is shared. An edge at half a pixel (at 150%, every odd
// position) leaves the edge of the scroll bar among the rows that move, and the last row of pixels mixed
// with whatever lies below the table. So the rectangle it was given is taken inwards to the next whole
// pixel (the strip that is left, narrower than a pixel, stays its parent's), and the lengths inside it are
// whole pixels long.
void Table::standOnPixels() {
    if (const Window* w = window()) scale_ = w->scale();
    constexpr float kSlack = 0.01f;   // (a position that is a whole pixel, give or take the arithmetic, is that pixel)
    const float left = std::ceil(bounds.x * scale_ - kSlack), top = std::ceil(bounds.y * scale_ - kSlack);
    const float right = std::floor(bounds.r() * scale_ + kSlack), bottom = std::floor(bounds.b() * scale_ + kSlack);
    bounds =
        Rect{left / scale_, top / scale_, std::max(0.f, right - left) / scale_, std::max(0.f, bottom - top) / scale_};
}

float Table::wholePixels(float dips) const {
    return std::max(1.f, std::floor(dips * scale_ + 0.5f)) / scale_;
}

Rect Table::headerRect() const {
    return Rect{bounds.x, bounds.y, bounds.w, std::min(wholePixels(headerHeight()), bounds.h)};
}

Rect Table::bodyRect() const {
    const float hh = std::min(wholePixels(headerHeight()), bounds.h);
    return Rect{bounds.x, bounds.y + hh, bounds.w, std::max(0.f, bounds.h - hh)};
}

void Table::layout() {
    updateGeometry();
}
void Table::beforeFrame() {
    updateGeometry();
}

void Table::updateGeometry() {
    standOnPixels();
    computeColumns();
    measureRows();
    clampScroll();
    placeBars();
}

void Table::setColumns(std::vector<TableColumn> cols) {
    endPress();
    columns_ = std::move(cols);
    flexHeld_.reset();
    layout();
    invalidate();
}

void Table::setRowHeight(float dips) {
    if (rowHeight_ == dips) return;
    rowHeight_ = dips;
    layout();
    invalidate();
}

void Table::computeColumns() {
    cols_.clear();
    float x = 0;
    int flex = -1;
    for (int i = 0; i < (int)columns_.size(); ++i) {
        const TableColumn& col = columns_[(size_t)i];
        if (!col.visible) continue;
        if (col.id == flexColumnId) flex = (int)cols_.size();
        cols_.push_back(ColPos{i, x, col.width, freezeFirstColumn && cols_.empty()});
        x += col.width;
    }
    contentW_ = x;
    if (flex >= 0) {
        const float spare = bounds.w - contentW_;
        float extra = std::max(0.f, spare);
        if (const TableColumn& col = columnAt(flex); isHeld(col)) {
            const float lost = flexHeld_->view - bounds.w, most = col.width - flexHeld_->own;   // (see FlexHold)
            extra = -std::max(0.f, std::min({-spare, lost, most}));
        }
        if (extra != 0) {
            cols_[(size_t)flex].w += extra;
            for (size_t j = (size_t)flex + 1; j < cols_.size(); ++j)
                cols_[j].x += extra;
            contentW_ += extra;
        }
    }
    frozenW_ = (freezeFirstColumn && !cols_.empty()) ? cols_[0].w : 0.f;
}

void Table::holdFlexColumn() {
    const int ci = flexColumnId >= 0 ? placeOf(flexColumnId) : -1;
    if (ci < 0) return;
    TableColumn& col = columns_[(size_t)cols_[(size_t)ci].index];
    const float own = isHeld(col) ? flexHeld_->own : col.width;
    col.width = cols_[(size_t)ci].w;
    flexHeld_ = FlexHold{col.width, std::min(own, col.width), bounds.w};
}

// Rows are a whole number of pixels high: every row then moves by the same amount when the list
// scrolls, which is what lets pixels be moved instead of drawn and sent again (and at 125% and 175%
// the rows do not alternate between two heights).
void Table::measureRows() {
    rowPx_ = std::max(1, (int)std::floor(rowHeight_ * scale_ + 0.5f));
    const double step = (double)rowPx_ / scale_;
    if (step == rowStep_) return;
    // The rows have another height: the same ones stay in view.
    scrollY_ *= step / rowStep_;
    targetY_ *= step / rowStep_;
    rowStep_ = step;
}

void Table::clampScroll() {
    const double my = maxScrollY();
    targetY_ = std::clamp(targetY_, 0.0, my);
    scrollY_ = std::clamp(scrollY_, 0.0, my);
    // While a column is being resized the view stays where it was at the press, even when the columns
    // no longer reach its right edge: scrolled back at once, they would move away under the pointer.
    scrollX_ =
        std::clamp(scrollX_, 0.f, drag_ == Drag::Resize ? std::max(maxScrollX(), resize_.scrollX) : maxScrollX());
}

void Table::placeBars() {
    const Rect body = bodyRect();
    const float thick = wholePixels(ScrollBar::kThickness);
    const bool needH = contentW_ > bounds.w + 0.5f;
    vbar_->bounds = Rect{bounds.r() - thick, body.y, thick, std::max(0.f, body.h - (needH ? thick : 0.f))};
    vbar_->setRange(contentHeight(), body.h, scrollY_);
    hbar_->bounds = Rect{bounds.x + frozenW_, bounds.b() - thick, std::max(0.f, bounds.w - frozenW_ - thick), thick};
    hbar_->setRange(contentW_ - frozenW_, bounds.w - frozenW_, scrollX_);
    vbar_->setVisible(vbar_->needed(), Frame::Underway);
    hbar_->setVisible(needH, Frame::Underway);
    header_->bounds = headerRect();
}

// Row r lies at originPx + r * rowPx_, in pixels of the window: the one rule for drawing a row, for
// drawing it on its own (paintQuiet), and for finding the row under the pointer.
i64 Table::originPx(const Rect& body) const {
    return (i64)std::floor(((double)body.y - scrollY_) * scale_ + 0.5);
}

int Table::rowAt(float y) const {
    const Rect body = bodyRect();
    if (!model_ || y < body.y || y >= body.b()) return -1;
    // (a position is a whole pixel divided by the scale: the small addition gets that pixel back)
    const i64 px = (i64)std::floor((double)y * scale_ + 0.01) - originPx(body);
    if (px < 0) return -1;
    const i64 row = px / rowPx_;
    return row < rowCount() ? (int)row : -1;
}

float Table::colScreenX(const ColPos& cp) const {
    return bounds.x + cp.x - (cp.frozen ? 0.f : scrollX_);
}

int Table::placeOf(int columnId) const {
    for (int i = 0; i < (int)cols_.size(); ++i)
        if (columnAt(i).id == columnId) return i;
    return -1;
}

int Table::colAt(float x) const {
    if (frozenW_ > 0 && x >= bounds.x && x < bounds.x + frozenW_) return 0;
    if (x < bounds.x + frozenW_) return -1;
    for (int i = 0; i < (int)cols_.size(); ++i) {
        const ColPos& cp = cols_[(size_t)i];
        const float sx = colScreenX(cp);
        if (!cp.frozen && x >= sx && x < sx + cp.w) return i;
    }
    return -1;
}

// The nearest edge within reach; of two at the same place the one further right.
int Table::resizeEdgeAt(Point p) const {
    if (!headerRect().contains(p)) return -1;
    int at = -1;
    float nearest = kResizeGrip;
    for (int i = 0; i < (int)cols_.size(); ++i) {
        const ColPos& cp = cols_[(size_t)i];
        const float edge = edgeOf(cp), away = std::abs(p.x - edge);
        if (away > nearest || (!cp.frozen && edge < bounds.x + frozenW_)) continue;
        at = i;
        nearest = away;
    }
    return at;
}

// ---------------------------------------------------------------- data / selection
void Table::dataChanged() {
    // "Was the view at the bottom before the rows changed?" is remembered from the last scroll
    // movement; asking now would compare the old offset with the new, longer content.
    const bool stick = autoScroll && pinnedBottom_;
    if (model_) {
        // A key that is no longer listed leaves the selection, however many are selected: models
        // use numbers that Windows gives out again (thread ids, handles), and a new row must not
        // turn up selected because an old one was.
        std::erase_if(selected_, [this](u64 key) { return data()->rowOfKey(key) < 0; });
        if (hasFocusKey_ && data()->rowOfKey(focusKey_) < 0) hasFocusKey_ = false;
        if (hasFocusKey_ && data()->rowOfKey(anchorKey_) < 0) anchorKey_ = focusKey_;
    } else {
        selected_.clear();
        hasFocusKey_ = false;
    }
    updateGeometry();
    if (stick) scrollY_ = targetY_ = maxScrollY();
    pinnedBottom_ = atBottom();
    refreshHover();
    if (std::exchange(toldRows_, rowCount()) != rowCount()) accessChanged(AccessChange::Rows);
    invalidate();
}

std::vector<int> Table::selectedRows() const {
    std::vector<int> rows;
    if (!model_) return rows;
    rows.reserve(selected_.size());
    for (const u64 k : selected_) {
        const int r = data()->rowOfKey(k);
        if (r >= 0) rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}

int Table::focusRow() const {
    return (model_ && hasFocusKey_) ? data()->rowOfKey(focusKey_) : -1;
}

// Tells the model. It may rebuild its rows, or close the dialog this table is in: whoever calls
// this does nothing afterwards, or checks (Widget::Watch) and looks the row up again.
void Table::notifySelection() {
    accessChanged(AccessChange::Selection);
    if (model_) model_->selectionChanged();
}

void Table::selectKey(u64 key, bool scrollIntoView) {
    if (model_) selectRow(data()->rowOfKey(key), scrollIntoView);
}

void Table::selectRow(int row, bool scrollIntoView) {
    setFocusRow(row, Select::Only, scrollIntoView ? Reveal::Yes : Reveal::No);
}

void Table::clearSelection() {
    if (selected_.empty()) return;
    selected_.clear();
    invalidate();
    notifySelection();
}

void Table::selectAll() {
    if (!model_ || !multiSelect) return;
    const int n = rowCount();
    selected_.clear();
    selected_.reserve((size_t)n);
    for (int i = 0; i < n; ++i)
        selected_.insert(data()->rowKey(i));
    invalidate();
    notifySelection();
}

void Table::setFocusRow(int row, Select how, Reveal reveal) {
    if (row < 0 || row >= rowCount()) return;
    const u64 key = data()->rowKey(row);
    if (how == Select::Extend && multiSelect) {
        int a = hasFocusKey_ ? data()->rowOfKey(anchorKey_) : -1;
        if (a < 0) {
            a = row;
            anchorKey_ = key;
        }
        selected_.clear();
        for (int i = std::min(a, row); i <= std::max(a, row); ++i)
            selected_.insert(data()->rowKey(i));
    } else if (how != Select::Keep) {
        selected_.clear();
        selected_.insert(key);
        anchorKey_ = key;
    }
    focusKey_ = key;
    hasFocusKey_ = true;
    if (reveal == Reveal::Yes) scrollToRow(row);
    invalidate();
    notifySelection();
}

// ---------------------------------------------------------------- scrolling
void Table::scrollToRow(int row, bool center) {
    const double top = row * rowStep_, view = std::max<double>(bodyRect().h, rowStep_);
    if (center)
        scrollTo(top - (view - rowStep_) / 2);
    else if (top < targetY_)
        scrollTo(top);
    else if (top + rowStep_ > targetY_ + view)
        scrollTo(top + rowStep_ - view);
}

void Table::scrollToBottom() {
    scrollY_ = targetY_ = maxScrollY();
    lastStep_ = 0;
    pinnedBottom_ = true;
    refreshHover();
    invalidate();
}

bool Table::atBottom() const {
    return targetY_ >= maxScrollY() - rowStep_ * 0.5;
}

// Every frame of a moving list is work for the graphics card. Where nobody would see it move, or
// where that work cannot be spared, the list jumps: one frame per step, the way the original Task
// Manager scrolls.
bool Table::glides() const {
    const Window* w = window();
    return smoothScrolling && w && w->canAnimate() && w->graphics().capabilities().smoothScroll;
}

void Table::scrollTo(double y) {
    targetY_ = std::clamp(y, 0.0, maxScrollY());
    pinnedBottom_ = atBottom();
    if (targetY_ == scrollY_) return;
    if (glides())
        window()->startAnimation(this);
    else {
        finishAnimation();
        invalidateQuiet();   // the list moved, nothing else
    }
}

// One step towards targetY_: about seven frames for one wheel step.
bool Table::animate(double now) {
    const double gap = targetY_ - scrollY_;
    if (std::abs(gap) <= kArrived || !glides()) {
        finishAnimation();
        return false;
    }
    const double dt = lastStep_ > 0 ? std::clamp(now - lastStep_, 0.0, kGlideLongest) : kGlideFirst;
    lastStep_ = now;
    double step = gap * (1 - std::exp(-dt * kGlideRate));
    const double least = kGlideLeast * dt;
    if (std::abs(step) < least) step = std::copysign(std::min(std::abs(gap), least), gap);
    scrollY_ += step;
    if (std::abs(targetY_ - scrollY_) <= kArrived) {
        finishAnimation();
        return false;
    }
    refreshHover();
    return true;
}

void Table::finishAnimation() {
    scrollY_ = targetY_;
    lastStep_ = 0;
    refreshHover();
}

// ---------------------------------------------------------------- columns
TableColumn* Table::column(int id) {
    for (auto& c : columns_)
        if (c.id == id) return &c;
    return nullptr;
}

void Table::changedLayout() {
    layout();
    invalidate();
    fire(onLayoutChanged);
}

void Table::setColumnVisible(int id, bool show) {
    TableColumn* c = column(id);
    if (!c || c->visible == show) return;
    c->visible = show;
    changedLayout();
}

float Table::fitting(const TableColumn& col, float width) {
    return std::max(col.minWidth, std::min(width, kMaxColumnWidth));
}

float Table::measureCell(Canvas& c, int row, const TableColumn& col, TableCell& cell) {
    cell.reset();
    data()->cell(row, col.id, cell);
    float w = 2 * kPad + c.textWidth(cell.text, cell.font) + kTextSlack;
    if (!cell.total.empty()) w += c.textWidth(cell.total, cell.font) + kTotalGap;
    if (cell.image || cell.glyph) w += kIconStep;
    w += (float)cell.badgeCount * kBadgeStep;
    if (col.id == treeColumnId) {
        TableRowInfo info;
        data()->rowInfo(row, info);
        w += (float)info.depth * kIndent + kExpander;
    }
    return w;
}

void Table::fitColumn(Canvas& c, TableColumn& col) {
    float best = c.textWidth(col.title, Font::SmallBold) + 2 * kPad + kTitleSlack;
    if (showHeaderValues) best = std::max(best, c.textWidth(col.headerValue, Font::Subtitle) + 2 * kPad);
    const int n = rowCount();
    const int first = std::clamp((int)(scrollY_ / rowStep_), 0, std::max(0, n - 1)),
              last = std::min(n - 1, first + kFitRows);
    TableCell cell;
    for (int r = first; r <= last; ++r)
        best = std::max(best, measureCell(c, r, col, cell));
    col.width = fitting(col, std::min(std::ceil(best), kMaxFitWidth));
    if (col.id == flexColumnId) flexHeld_.reset();   // it takes up spare width again
}

std::vector<Table::ColumnPlace> Table::columnPlaces(float& headingTop, float& headingBottom) {
    computeColumns();
    const Rect heading = headerRect();
    headingTop = heading.y;
    headingBottom = heading.b();
    std::vector<ColumnPlace> places;
    for (int i = 0; i < (int)cols_.size(); ++i) {
        const ColPos& cp = cols_[(size_t)i];
        places.push_back(ColumnPlace{columnAt(i).title, colScreenX(cp), edgeOf(cp)});
    }
    return places;
}

void Table::autoFitColumn(int id) {
    Window* w = window();
    TableColumn* col = column(id);
    if (!w || !col || !model_) return;
    fitColumn(w->canvas(), *col);
    changedLayout();
}

void Table::autoFitAll() {
    Window* w = window();
    if (!w || !model_) return;
    for (auto& col : columns_)
        if (col.visible) fitColumn(w->canvas(), col);
    changedLayout();
}

std::wstring Table::saveLayout() const {
    std::wstring s = tw::format(L"sort=%d,%d;cols=", sortColumn, sortDescending ? 1 : 0);
    for (size_t i = 0; i < columns_.size(); ++i) {
        if (i) s += L'|';
        s += tw::format(L"%d:%d:%d", columns_[i].id, (int)std::lround(columns_[i].width), columns_[i].visible ? 1 : 0);
    }
    for (const TableColumn& c : columns_)
        if (c.id == flexColumnId && isHeld(c))
            s += tw::format(L";flex=0;held=%d,%d", (int)std::lround(flexHeld_->view), (int)std::lround(flexHeld_->own));
    return s;
}

void Table::loadLayout(std::wstring_view s) {
    endPress();
    bool held = false;
    int heldView = 0, heldOwn = -1;   // (see FlexHold)
    for (auto& part : tw::split(s, L';')) {
        if (tw::startsWithI(part, L"sort=")) {
            int id = -1, desc = 0;
            if (swscanf_s(part.c_str() + 5, L"%d,%d", &id, &desc) == 2 && (id < 0 || column(id))) {
                sortColumn = id;
                sortDescending = desc != 0;
            }
        } else if (tw::startsWithI(part, L"flex=")) {
            held = part.substr(5) == L"0";
        } else if (tw::startsWithI(part, L"held=")) {
            if (swscanf_s(part.c_str() + 5, L"%d,%d", &heldView, &heldOwn) != 2) heldOwn = -1;
        } else if (tw::startsWithI(part, L"cols=")) {
            std::vector<TableColumn> ordered;
            std::vector<bool> used(columns_.size(), false);
            for (auto& item : tw::split(std::wstring_view(part).substr(5), L'|')) {
                int id = 0, w = 0, vis = 1;
                if (swscanf_s(item.c_str(), L"%d:%d:%d", &id, &w, &vis) != 3) continue;
                for (size_t i = 0; i < columns_.size(); ++i) {
                    if (used[i] || columns_[i].id != id) continue;
                    used[i] = true;
                    TableColumn col = columns_[i];
                    col.width = fitting(col, (float)w);
                    col.visible = vis != 0 || !col.canHide;
                    ordered.push_back(std::move(col));
                    break;
                }
            }
            if (ordered.empty()) continue;
            // Columns unknown to the saved layout (added in a newer version) keep their default spot at the end.
            for (size_t i = 0; i < columns_.size(); ++i)
                if (!used[i]) ordered.push_back(columns_[i]);
            columns_ = std::move(ordered);
        }
    }
    const TableColumn* flex = column(flexColumnId);
    flexHeld_.reset();
    if (held && flex)
        flexHeld_ =
            FlexHold{flex->width, heldOwn > 0 ? std::min(fitting(*flex, (float)heldOwn), flex->width) : flex->width,
                     (float)heldView};
    layout();
}

void Table::revealColumn(int ci) {
    if (ci < 0 || ci >= (int)cols_.size() || cols_[(size_t)ci].frozen) return;
    const ColPos& cp = cols_[(size_t)ci];
    // (Of a column that is wider than there is room for: where it begins.)
    float to = scrollX_;
    if (cp.x + cp.w > to + bounds.w) to = cp.x + cp.w - bounds.w;
    if (cp.x < to + frozenW_) to = cp.x - frozenW_;
    to = std::clamp(to, 0.f, maxScrollX());
    if (to == scrollX_) return;
    scrollX_ = to;
    refreshHover();
    invalidate();
}

void Table::showColumnMenu(Point pos, int columnId) {
    Window* w = window();
    if (!w) return;
    Menu menu;
    bool categorized = false;
    for (auto& c : columns_)
        if (!c.category.empty()) categorized = true;
    auto addColumn = [this](MenuItem& to, const TableColumn& c) {
        to.add(c.title.empty() ? words::kColumnNoTitle : c.title,
               [this, id = c.id] {
                   if (const TableColumn* now = column(id)) setColumnVisible(id, !now->visible);
               })
            .check(c.visible)
            .enable(c.canHide);
    };
    if (categorized) {
        std::vector<std::wstring> cats;
        for (auto& c : columns_)
            if (std::find(cats.begin(), cats.end(), c.category) == cats.end()) cats.push_back(c.category);
        for (auto& cat : cats) {
            MenuItem& sub = menu.add(cat.empty() ? words::kColumnsGeneral : cat);
            for (auto& c : columns_)
                if (c.category == cat) addColumn(sub, c);
        }
    } else {
        for (auto& c : columns_)
            addColumn(menu.root, c);
    }
    menu.sep();
    if (const TableColumn* c = column(columnId); c && placeOf(columnId) >= 0) {
        // What the mouse does with the edge of a heading, and with the heading itself.
        const std::wstring title = c->title.empty() ? words::kColumnNoTitle : c->title;
        const int at = placeOf(columnId), firstFree = freezeFirstColumn ? 1 : 0;
        menu.add(tw::format(words::kFitColumn, title.c_str()), [this, columnId] { autoFitColumn(columnId); })
            .named(L"column.fit");
        menu.add(tw::format(words::kColumnLeft, title.c_str()), [this, columnId] { moveColumn(columnId, true); })
            .named(L"column.left")
            .enable(at > firstFree);
        menu.add(tw::format(words::kColumnRight, title.c_str()), [this, columnId] { moveColumn(columnId, false); })
            .named(L"column.right")
            .enable(at >= firstFree && at + 1 < (int)cols_.size());
        menu.sep();
    }
    menu.add(words::kFitColumns, [this] { autoFitAll(); }).named(L"columns.fit");
    if (onResetColumns) menu.add(words::kResetColumns, [this] { fire(onResetColumns); }).named(L"columns.reset");
    menu.popup(*w, pos);
}

void Table::moveColumn(int id, bool left) {
    computeColumns();
    const int at = placeOf(id);
    if (at < 0 || cols_[(size_t)at].frozen || (left && at <= (freezeFirstColumn ? 1 : 0))) return;
    const Watch watch(this);
    releaseReorder(id, std::min(left ? at - 1 : at + 2, (int)cols_.size()));   // (in front of that one)
    if (!watch.gone()) revealColumn(placeOf(id));
}

// ---------------------------------------------------------------- copying
// The selected rows as they are listed, tab-separated. Returns how many there were.
size_t Table::appendSelection(std::wstring& out, bool withHeader) {
    if (!model_) return 0;
    computeColumns();
    if (withHeader) {
        for (int i = 0; i < (int)cols_.size(); ++i) {
            if (i) out += L'\t';
            out += clipboardField(columnAt(i).title);
        }
        out += L"\r\n";
    }
    const std::vector<int> rows = selectedRows();
    TableCell cell;
    for (const int row : rows) {
        for (int i = 0; i < (int)cols_.size(); ++i) {
            if (i) out += L'\t';
            cell.reset();
            data()->cell(row, columnAt(i).id, cell);
            out += clipboardField(cell.text);
        }
        out += L"\r\n";
    }
    return rows.size();
}

std::wstring Table::selectionAsText(bool withHeader) {
    std::wstring out;
    appendSelection(out, withHeader);
    return out;
}

void Table::copySelection() {
    Window* w = window();
    if (!w) return;
    std::wstring text;
    const size_t n = appendSelection(text, selected_.size() > 1);
    if (n) copyText(*w, text, n == 1 ? std::wstring(words::kCopiedRow) : tw::format(words::kCopiedRows, n));
}

// ---------------------------------------------------------------- painting: cells and rows
void Table::paintSpark(Canvas& c, const Rect& r) {
    const int n = cell_.sparkCount;
    std::vector<Point>& pts = c.pathScratch();
    pts.resize((size_t)n + 2);
    const float mx = cell_.sparkMax > 0 ? cell_.sparkMax : 1.f;
    for (int i = 0; i < n; ++i) {
        const float v = cell_.spark[i] / mx;
        // (a sample that is not a number counts as 0)
        pts[(size_t)i] = Point{r.x + r.w * (float)i / (float)(n - 1), r.b() - (v > 0 ? std::min(v, 1.f) : 0.f) * r.h};
    }
    pts[(size_t)n] = Point{r.r(), r.b()};
    pts[(size_t)n + 1] = Point{r.x, r.b()};
    c.polygon(pts.data(), n + 2, cell_.sparkColor.alpha(0.14f));
    c.polyline(pts.data(), n, cell_.sparkColor, 1.25f);
}

void Table::paintCell(Canvas& c, int row, const ColPos& cp, const Rect& r, const TableRowInfo& info) {
    const Theme& t = c.theme();
    const TableColumn& col = columns_[(size_t)cp.index];
    cell_.reset();
    data()->cell(row, col.id, cell_);

    if (cell_.heat > 0.004f) {
        const float a = 0.07f + 0.50f * std::min(1.f, cell_.heat);
        c.fillRound(r.inset(1, 1), 2, t.heat.alpha(a));
    }

    float x = r.x + kPad;
    const float right = r.r() - kPad;
    if (col.id == treeColumnId) {
        x += (float)info.depth * kIndent;
        if (info.hasChildren)
            c.glyph(info.expanded ? icon::ChevronDown : icon::ChevronRight,
                    Rect{x - kExpanderBack, r.y, kExpander, r.h}, t.text2, Font::IconTiny);
        x += kExpander;
    }
    if (cell_.image) {
        c.image(cell_.image, Rect{x, c.centred(r.y, r.h, kIcon), kIcon, kIcon}, info.dim ? 0.55f : 1.f);
        x += kIconStep;
    } else if (cell_.glyph) {
        c.glyph(cell_.glyph, Rect{x, r.y, kIcon, r.h}, cell_.glyphColor, Font::IconSmall);
        x += kIconStep;
    }
    if (right <= x) return;

    if (cell_.spark && cell_.sparkCount > 1) {
        paintSpark(c, Rect{x, r.y + 5, right - x, r.h - 10});
        return;
    }

    const Color fg = cell_.hasColor ? cell_.color : ((info.dim || cell_.dim) ? t.text2 : t.text);
    Rect tr{x, r.y, right - x, r.h - 1};
    if (cell_.bar >= 0) {
        const Color bc = cell_.hasBarColor ? cell_.barColor : t.accent;
        const Rect track{r.x + kPad, r.b() - 6, r.w - 2 * kPad, 3};
        c.fillRound(track, 1.5f, bc.alpha(0.20f));
        const float fw = track.w * std::clamp(cell_.bar, 0.f, 1.f);
        if (fw > 0.5f) c.fillRound(Rect{track.x, track.y, std::max(3.f, fw), 3}, 1.5f, bc);
        tr.h -= 5;
    }
    if (cell_.badgeCount > 0 && col.align == Align::Left) {
        const float room = (float)cell_.badgeCount * kBadgeStep + kBadgeRoom;
        const float textW = std::min(c.textWidth(cell_.text, cell_.font), std::max(0.f, tr.w - room));
        c.text(cell_.text, Rect{tr.x, tr.y, textW + 1, tr.h}, fg, cell_.font, Align::Left);
        float bx = tr.x + textW + kBadgeGap;
        for (int i = 0; i < cell_.badgeCount && bx + kBadge <= right + 2; ++i) {
            c.glyph(cell_.badges[i].glyph, Rect{bx, r.y, kBadge, r.h}, cell_.badges[i].color, Font::IconSmall);
            bx += kBadgeStep;
        }
    } else if (cell_.total.empty()) {
        c.text(cell_.text, tr, fg, cell_.font, col.align);
    } else {
        paintWithTotal(c, tr, fg, col.align);
    }
}

// The text of a cell where it always is, and the total beside it: before it in a right-aligned
// column, so that the figures of the column still stand below each other.
void Table::paintWithTotal(Canvas& c, const Rect& r, Color ink, Align align) {
    const Color dim = c.theme().text2;
    const float room = r.w - c.textWidth(cell_.text, cell_.font) - kTotalGap;
    if (c.textWidth(cell_.total, cell_.font) > room) {
        c.text(cell_.total, r, dim, cell_.font, align);
        return;
    }
    const bool before = align == Align::Right;
    c.text(cell_.text, r, ink, cell_.font, before ? Align::Right : Align::Left);
    c.text(cell_.total, Rect{before ? r.x : r.r() - room, r.y, room, r.h}, dim, cell_.font,
           before ? Align::Right : Align::Left);
}

// The heading of a group of rows: its title across the first column, the group's values in the others.
void Table::paintGroupRow(Canvas& c, int row, const Rect& rr, const TableRowInfo& info) {
    const Theme& t = c.theme();
    if (row > 0) c.hline(rr.x, rr.r(), rr.y, t.hairline);
    if (cols_.empty()) return;
    float x = rr.x + kPad;
    if (info.hasChildren)
        c.glyph(info.expanded ? icon::ChevronDown : icon::ChevronRight, Rect{x - kExpanderBack, rr.y, kExpander, rr.h},
                t.text2, Font::IconTiny);
    x += kExpander;
    cell_.reset();
    data()->cell(row, columnAt(0).id, cell_);
    c.text(cell_.text, Rect{x, rr.y, std::max(0.f, frozenW_ > 0 ? frozenW_ - (x - rr.x) : rr.w - 40), rr.h - 1}, t.text,
           Font::BodyBold);
    c.pushClip(Rect{rr.x + std::max(frozenW_, cols_[0].w), rr.y, rr.w, rr.h});
    for (size_t i = 1; i < cols_.size(); ++i) {
        const float sx = colScreenX(cols_[i]);
        if (sx + cols_[i].w < rr.x || sx > rr.r()) continue;
        paintCell(c, row, cols_[i], Rect{sx, rr.y, cols_[i].w, rr.h}, info);
    }
    c.popClip();
}

void Table::paintRow(Canvas& c, int row, float y, const Rect& body) {
    const Theme& t = c.theme();
    TableRowInfo info;
    data()->rowInfo(row, info);
    const Rect rr{body.x, y, body.w, (float)rowStep_};
    const u64 key = data()->rowKey(row);
    const bool sel = selected_.count(key) != 0;
    const Window* w = window();
    const bool activeFocus = isFocused() && w && w->active();

    if (info.hasTint) c.fill(rr, info.tint);
    if (sel)
        c.fill(rr, activeFocus ? t.selection : t.selectionDim);
    else if (row == hover_.row)
        c.fill(rr, t.hover);
    // The keyboard is on this row, and that it is selected does not say so: it is not, or others are too.
    const bool outlined = hasFocusKey_ && key == focusKey_ && activeFocus && (!sel || selected_.size() > 1);

    if (info.isGroup) {
        paintGroupRow(c, row, rr, info);
        if (outlined) c.stroke(rr, t.text2, 1);
        return;
    }

    c.pushClip(Rect{body.x + frozenW_, y, std::max(0.f, body.w - frozenW_), rr.h});
    for (const ColPos& cp : cols_) {
        if (cp.frozen) continue;
        const float sx = colScreenX(cp);
        if (sx + cp.w < body.x + frozenW_ || sx > body.r()) continue;
        paintCell(c, row, cp, Rect{sx, y, cp.w, rr.h}, info);
    }
    c.popClip();
    if (frozenW_ > 0) {
        const Rect fr{body.x, y, frozenW_, rr.h};
        c.pushClip(fr);
        paintCell(c, row, cols_[0], fr, info);
        c.popClip();
    }
    if (outlined) c.stroke(rr, t.text2, 1);
}

// The rows that lie in these pixel rows of the window, each inside its own strip.
void Table::paintRows(Canvas& c, i64 origin, int topPx, int bottomPx, const Rect& body) {
    const int first = (int)std::max<i64>(0, (topPx - origin) / rowPx_),
              last = (int)std::min<i64>(rowCount() - 1, (bottomPx - 1 - origin) / rowPx_);
    for (int row = first; row <= last; ++row) {
        const float y = (float)(origin + (i64)row * rowPx_) / c.scale();
        c.pushClip(Rect{body.x, y, body.w, (float)rowStep_});
        paintRow(c, row, y, body);
        c.popClip();
    }
}

void Table::paintFrozenEdge(Canvas& c, const Rect& body) {
    if (frozenW_ > 0 && scrollX_ > 0.5f) c.vline(body.x + frozenW_ - c.onePx(), bounds.y, body.b(), c.theme().border);
}

// ---------------------------------------------------------------- painting: header
void Table::paintHeaderCell(Canvas& c, int ci, const Rect& hr) {
    const Theme& t = c.theme();
    const ColPos& cp = cols_[(size_t)ci];
    const TableColumn& col = columnAt(ci);
    const Rect cr{colScreenX(cp), hr.y, cp.w, hr.h};
    if (cr.r() < hr.x || cr.x > hr.r()) return;
    if (hover_.header == ci && (drag_ == Drag::None || drag_ == Drag::HeaderClick)) c.fill(cr, t.hover);
    Rect tr{cr.x + kPad, cr.y, std::max(0.f, cr.w - 2 * kPad), cr.h - 1};
    if (showHeaderValues) {
        c.text(col.headerValue, Rect{tr.x, cr.y + 5, tr.w, 22}, t.text, Font::Subtitle, col.align);
        tr.y = cr.y + 26;
        tr.h = 16;
    }
    if (col.id == sortColumn) {
        const float textW = std::min(c.textWidth(col.title, Font::SmallBold), std::max(0.f, tr.w - kArrow));
        const wchar_t arrow = sortDescending ? icon::ChevronDown : icon::ChevronUp;
        if (col.align == Align::Right) {
            c.text(col.title, Rect{tr.r() - textW, tr.y, textW + 1, tr.h}, t.text, Font::SmallBold, Align::Right);
            c.glyph(arrow, Rect{tr.r() - textW - kArrow, tr.y + 1, kArrow - 3, tr.h}, t.accent, Font::IconTiny);
        } else {
            c.text(col.title, Rect{tr.x, tr.y, textW + 1, tr.h}, t.text, Font::SmallBold, Align::Left);
            c.glyph(arrow, Rect{tr.x + textW + 3, tr.y + 1, kArrow - 3, tr.h}, t.accent, Font::IconTiny);
        }
    } else {
        c.text(col.title, tr, t.text2, Font::SmallBold, col.align);
    }
    c.vline(cr.r() - c.onePx(), cr.y + 8, cr.b() - 8, t.hairline);
}

int Table::litEdge() const {
    if (drag_ == Drag::Resize) return placeOf(dragColumnId_);
    return drag_ == Drag::None && hover_.edge < (int)cols_.size() ? hover_.edge : -1;
}

void Table::paintHeader(Canvas& c) {
    const Theme& t = c.theme();
    const Rect hr = headerRect();
    c.fill(hr, t.surface);
    c.pushClip(Rect{hr.x + frozenW_, hr.y, std::max(0.f, hr.w - frozenW_), hr.h});
    for (int i = 0; i < (int)cols_.size(); ++i)
        if (!cols_[(size_t)i].frozen) paintHeaderCell(c, i, hr);
    c.popClip();
    if (frozenW_ > 0) {
        const Rect fr{hr.x, hr.y, frozenW_, hr.h};
        c.pushClip(fr);
        c.fill(fr, t.surface);
        paintHeaderCell(c, 0, hr);
        c.popClip();
    }
    c.hline(hr.x, hr.r(), hr.b() - c.onePx(), t.hairline);

    if (const int edge = litEdge(); edge >= 0) {
        const float right = c.snap(edgeOf(cols_[(size_t)edge]));
        c.pushClip(hr);   // (it can have been dragged out of the table)
        if (cols_[(size_t)edge].frozen || right > hr.x + frozenW_)
            c.fill(Rect{right - kHandle, hr.y, kHandle, hr.h}, t.accent);
        c.popClip();
    }
    if (drag_ == Drag::Reorder && reorderTarget_ >= 0 && !cols_.empty()) {
        const bool toEnd = reorderTarget_ >= (int)cols_.size();
        const ColPos& cp = toEnd ? cols_.back() : cols_[(size_t)reorderTarget_];
        c.fill(Rect{colScreenX(cp) + (toEnd ? cp.w : 0.f) - 1, hr.y + 2, 2, hr.h - 4}, t.accent);
    }
}

// ---------------------------------------------------------------- painting: whole frames
void Table::look(const Canvas& c, const Rect& body, Look& out) const {
    const Window* w = window();
    out.x = bounds.x;
    out.y = bounds.y;
    out.w = bounds.w;
    out.h = bounds.h;
    out.bodyY = body.y;
    out.bodyH = body.h;
    out.scale = c.scale();
    out.rowPx = rowPx_;
    out.scrollX = scrollX_;
    out.frozenW = frozenW_;
    out.contentW = contentW_;
    out.dark = c.theme().dark;
    out.activeFocus = isFocused() && w && w->active();
    out.headerValues = showHeaderValues;
    out.vbar = vbar_->visible;
    out.hbar = hbar_->visible;
    out.treeColumn = treeColumnId;
    out.sortColumn = sortColumn;
    out.sortDescending = sortDescending;
    out.drag = (int)drag_;
    out.reorderTarget = reorderTarget_;
    out.cols = cols_;
    out.colKinds.clear();
    for (int i = 0; i < (int)cols_.size(); ++i)
        out.colKinds.emplace_back(columnAt(i).id, (int)columnAt(i).align);
}

void Table::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.surface);
    const Rect body = bodyRect();
    const i64 origin = originPx(body);
    const int n = rowCount();
    c.pushClip(body);
    if (n > 0)
        paintRows(c, origin, c.toPx(body.y), c.toPx(body.b()), body);
    else if (!emptyText.empty())
        c.text(emptyText, Rect{body.x + 20, body.y, body.w - 40, std::min(body.h, 120.f)}, t.text3, Font::Body,
               Align::Center);
    paintFrozenEdge(c, body);
    c.popClip();
    paintHeader(c);
    paintChildren(c);
    if (c.offscreen()) return;

    // What this frame was drawn from, for the next one to tell whether only the scroll position or
    // what the pointer is over changed (see paintQuiet).
    const i64 moved = origin - painted_.origin;
    const bool sameBody = painted_.valid && painted_.look.x == body.x && painted_.look.bodyY == body.y &&
                          painted_.look.w == body.w && painted_.look.bodyH == body.h;
    if (sameBody && moved != 0 && std::abs(moved) < c.frameHeight()) c.claimScrolled(body, (int)moved);
    painted_.valid = true;
    painted_.origin = origin;
    look(c, body, painted_.look);
    painted_.rows = n;
    painted_.hover = hover_;
    if (Window* w = window()) w->watchQuietArea(body);
}

// A frame in which nothing changed but where this list is scrolled to, or which row or heading the
// pointer is over (the window only calls this when nothing else asked for a frame: see
// Window::invalidateQuiet). The frame drawn last time is still in the canvas: the rows are moved
// inside it, and only what the move uncovered, the rows whose highlight changed and the scroll bars
// are drawn. At 2560x1400 that is about a quarter of the work of drawing the frame again.
// False: this frame cannot be made that way; the window then draws everything, as usual.
bool Table::paintQuiet(Canvas& c) {
    if (c.offscreen() || !painted_.valid || !model_) return false;
    const Rect body = bodyRect();
    const int n = rowCount();
    if (n != painted_.rows || n == 0) return false;
    look(c, body, look_);
    if (look_ != painted_.look) return false;

    const float s = c.scale();
    const i64 origin = originPx(body), moved = origin - painted_.origin;
    const int left = c.toPx(body.x), top = c.toPx(body.y), right = c.toPx(body.r()), bottom = c.toPx(body.b());
    // The scroll bars lie over the rows at the right and bottom edges and stay where they are: the
    // rows move only in the part of the body they do not cover.
    const int barX = vbar_->visible ? std::clamp(c.toPx(vbar_->bounds.x), left, right) : right;
    const int barY = hbar_->visible ? std::clamp(c.toPx(hbar_->bounds.y), top, bottom) : bottom;
    // nothing of the old picture stays on show
    if (moved != 0 && (std::abs(moved) >= barY - top || barX <= left)) return false;
    const int dy = (int)moved;
    if (dy != 0) c.moveRows(left, top, barX, barY, dy);

    // Draws one rectangle of the body afresh (pixels): background, the rows that cross it, and what lies over them.
    auto redraw = [&](i64 l, i64 tp, i64 r, i64 b) {
        const int x0 = (int)std::max<i64>(l, left), y0 = (int)std::max<i64>(tp, top), x1 = (int)std::min<i64>(r, right),
                  y1 = (int)std::min<i64>(b, bottom);
        if (x0 >= x1 || y0 >= y1) return;
        const Rect area{(float)x0 / s, (float)y0 / s, (float)(x1 - x0) / s, (float)(y1 - y0) / s};
        c.pushClip(area);
        c.fill(area, c.theme().surface);
        paintRows(c, origin, y0, y1, body);
        paintFrozenEdge(c, body);
        if (vbar_->visible) vbar_->paint(c);
        if (hbar_->visible) hbar_->paint(c);
        c.popClip();
    };
    if (dy < 0)
        redraw(left, barY + dy, barX, barY);   // moved up: new rows at the bottom
    else if (dy > 0)
        redraw(left, top, barX, top + dy);   // moved down: new rows at the top
    if (dy != 0) {
        redraw(barX, top, right, bottom);   // the vertical scroll bar and the rows under it
        redraw(left, barY, barX, bottom);   // the horizontal one
    }
    if (hover_.row != painted_.hover.row) {
        for (const int row : {painted_.hover.row, hover_.row})
            if (row >= 0 && row < n) redraw(left, origin + (i64)row * rowPx_, right, origin + ((i64)row + 1) * rowPx_);
    }
    if (hover_.header != painted_.hover.header || hover_.edge != painted_.hover.edge) {
        c.pushClip(headerRect());
        paintHeader(c);
        c.popClip();
    }
    // the window has those pixels too: it can move them the same way
    if (dy != 0) c.claimScrolledPx(left, top, barX, barY, dy);
    painted_.origin = origin;
    painted_.hover = hover_;
    return true;
}

}   // namespace ui
