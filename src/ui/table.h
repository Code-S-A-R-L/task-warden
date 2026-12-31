// Virtualized table / tree-table: sortable, resizable, reorderable columns; multi-selection keyed by
// stable row ids; heat-mapped, bar and sparkline cells; smooth scrolling; frozen first column.
//
// ui/table.cpp holds the columns, the selection and the drawing, ui/table_input.cpp what the mouse
// and the keyboard do, ui/table_access.cpp what a screen reader is told.
#pragma once

#include "ui/controls.h"

namespace ui {

struct TableColumn {
    int id = 0;
    std::wstring title;
    float width = 100;
    Align align = Align::Left;
    bool visible = true;
    bool sortable = true;
    bool defaultDescending = false;   // first click sorts descending (numeric columns)
    float minWidth = 36;
    std::wstring category;      // groups the column chooser menu
    std::wstring tip;           // header tooltip
    std::wstring headerValue;   // optional summary shown above the title
    bool canHide = true;
};

struct TableBadge {
    wchar_t glyph = 0;
    Color color;
};

struct TableCell {
    std::wstring text;
    // A second figure in front of `text`, in secondary ink: what the row and everything below it in
    // the tree add up to. Where there is no room for both it is shown instead of `text`: the model
    // then says in the tooltip what `text` would have. Copying gives `text` only.
    std::wstring total;
    Font font = Font::Body;
    bool hasColor = false;
    Color color;         // text color override
    bool dim = false;    // secondary ink (zero / inactive values)
    int image = 0;       // ImageStore id drawn before the text
    wchar_t glyph = 0;   // icon glyph drawn before the text (when image == 0)
    Color glyphColor;
    float heat = -1;   // 0..1 sequential heat wash; < 0 = none
    float bar = -1;    // 0..1 thin meter under the text; < 0 = none
    Color barColor;
    bool hasBarColor = false;
    // sparkline samples (oldest first); need stay valid only until the next call to the model
    const float* spark = nullptr;
    int sparkCount = 0;
    float sparkMax = 100.f;
    Color sparkColor;
    TableBadge badges[4];
    int badgeCount = 0;

    void reset() {
        text.clear();
        total.clear();
        font = Font::Body;
        hasColor = dim = false;
        image = 0;
        glyph = 0;
        heat = bar = -1;
        hasBarColor = false;
        spark = nullptr;
        sparkCount = 0;
        sparkMax = 100.f;
        badgeCount = 0;
    }
    void badge(wchar_t g, Color c) {
        if (badgeCount < 4) badges[badgeCount++] = TableBadge{g, c};
    }
};

struct TableRowInfo {
    int depth = 0;
    bool hasChildren = false;
    bool expanded = false;
    bool isGroup = false;   // section header row
    bool dim = false;       // whole row in secondary ink
    bool hasTint = false;
    Color tint;   // row background wash
};

class Table;

// What a table shows. Asked for the rows on screen in every frame: these answer from memory, and
// asking changes nothing about what is shown (they are const; an answer that is worked out once and
// kept for the next time is kept in a mutable member).
//
// A row is known by its index only from one change of the rows to the next. What has to last longer
// (the selection, the action of a menu item) is kept as the row's key: a number that stays with the
// same thing for as long as it is listed.
class TableData {
public:
    virtual ~TableData() = default;
    virtual int rowCount() const = 0;
    virtual u64 rowKey(int row) const = 0;
    // Where the row with this key is now, -1: nowhere. Asked for every selected row each time the
    // rows change, so it must look the key up (a map, a binary search) and not search all rows.
    virtual int rowOfKey(u64 key) const = 0;
    virtual void rowInfo(int /*row*/, TableRowInfo& /*info*/) const {}
    virtual void cell(int row, int columnId, TableCell& out) const = 0;
    virtual std::wstring cellTooltip(int /*row*/, int /*columnId*/) const { return {}; }
};

// What the user does with it. Every index handed to these is good at the time of the call.
class TableActions {
public:
    virtual ~TableActions() = default;
    virtual void toggleExpand(int /*row*/) {}
    virtual void sortBy(int /*columnId*/, bool /*descending*/) {}
    virtual void activate(int /*row*/) {}   // double-click / Enter
    // The menu for the row with this key (none: for the empty area). While the menu is open the
    // rows go on changing: its items keep the key and look the row up when they are chosen.
    // Unless overridden, the form with an index is called.
    virtual void rowMenu(std::optional<u64> key, int columnId, Point pos) = 0;
    virtual void contextMenu(int /*row*/, int /*columnId*/, Point /*pos*/) {}   // row < 0: empty area
    virtual void selectionChanged() {}
    virtual bool keyDown(const KeyEvent&) { return false; }
    virtual bool charTyped(wchar_t) { return false; }
};

// Both, as the lists of this program implement them. A model is shown by one table; whichever of
// the two goes first lets go of the other.
class TableModel : public TableData, public TableActions {
public:
    TableModel() = default;
    ~TableModel() override;
    TableModel(const TableModel&) = delete;
    TableModel& operator=(const TableModel&) = delete;
    void rowMenu(std::optional<u64> key, int columnId, Point pos) override {
        contextMenu(key ? rowOfKey(*key) : -1, columnId, pos);
    }

private:
    friend class Table;
    Table* shownBy_ = nullptr;
};

class TableHeader;

class Table : public Widget, public Parts {
public:
    Table();
    ~Table() override;

    // Read-only (see Widget::visible): the columns in display order, set with setColumns(), and the
    // height of a row as wished, set with setRowHeight(). Rows are drawn a whole number of pixels high.
    const std::vector<TableColumn>& columns = columns_;
    const float& rowHeight = rowHeight_;
    int sortColumn = -1;
    bool sortDescending = false;
    int treeColumnId = -1;   // column that carries indent + expander (-1: none)
    int flexColumnId = -1;   // column that absorbs spare width
    // column that typing searches (-1: the tree column, or the one with the lowest id)
    int typeAheadColumnId = -1;
    bool multiSelect = true;
    bool showHeaderValues = false;
    bool freezeFirstColumn = false;
    bool typeAhead = true;
    bool autoScroll = false;   // stick to the bottom while new rows arrive
    // For all tables of the program, UI thread only. The user's preference: glide to the new
    // position over a few frames (true), or jump there in one. Every frame of a moving list is
    // most of the window sent to the graphics card again, so jumping is several times cheaper; it
    // is also what happens in safe graphics, in a hidden window, and when the window says so
    // (Window::motionAllowed).
    static bool smoothScrolling;
    std::wstring emptyText;
    std::function<void()> onLayoutChanged;   // columns resized / reordered / hidden, sort changed
    std::function<void()> onResetColumns;    // "Reset columns" menu entry (hidden when unset)

    void setModel(TableModel* m);   // null: nothing is shown
    TableModel* model() const { return model_; }
    void setColumns(std::vector<TableColumn> cols);
    void setRowHeight(float dips);
    void dataChanged();   // rows changed: revalidate selection + scroll range

    // selection
    const std::unordered_set<u64>& selection() const { return selected_; }
    std::vector<int> selectedRows() const;   // sorted row indices
    bool isSelected(u64 key) const { return selected_.count(key) != 0; }
    u64 focusKey() const { return focusKey_; }
    int focusRow() const;
    void selectKey(u64 key, bool scrollIntoView = true);
    void selectRow(int row, bool scrollIntoView = true);
    void clearSelection();
    void selectAll();

    void scrollToRow(int row, bool center = false);
    void scrollToBottom();
    bool atBottom() const;

    // For what a column says: title, tip, headerValue, canHide. (Null: there is no such column.) Whether
    // it is shown and how wide it is have calls of their own.
    TableColumn* column(int id);
    void setColumnVisible(int id, bool show);
    void autoFitColumn(int id);
    void autoFitAll();
    // Where the heading and its visible columns are drawn, left to right, in the window's units.
    struct ColumnPlace {
        std::wstring title;
        float left = 0, right = 0;
    };
    std::vector<ColumnPlace> columnPlaces(float& headingTop, float& headingBottom);
    std::wstring saveLayout() const;
    void loadLayout(std::wstring_view s);
    std::wstring selectionAsText(bool withHeader);
    void copySelection();
    // Which columns are shown, and - for the one whose heading was asked, if any - how wide it is and
    // where it stands.
    void showColumnMenu(Point pos, int columnId = -1);
    // what a click on its heading does; the same column again: the other way round
    void sortByColumn(int id);
    void moveColumn(int id, bool left);   // past the one beside it

    float headerHeight() const { return showHeaderValues ? 46.f : 30.f; }

    // Widget
    void layout() override;
    void beforeFrame() override;
    void paint(Canvas& c) override;
    bool paintQuiet(Canvas& c) override;
    bool animate(double now) override;
    void finishAnimation() override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onCaptureLost() override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseLeave() override;
    bool onWheel(const MouseEvent& e, float dx, float dy) override;
    bool onKey(const KeyEvent& e) override;
    bool onChar(wchar_t ch) override;
    bool focusable() const override { return true; }
    void onFocus(bool) override { invalidate(); }
    FocusCue focusCue() const override;   // (the row the keyboard is on shows it; this is for when there is none)
    HCURSOR cursor(Point p) override;
    std::wstring tooltip(Point p) override;

    // For those who cannot see it: a table of all its rows, on screen or not. The headings are a widget
    // of their own (ui/table_header.h).
    Role role() const override { return Role::Table; }
    void describe(PartInfo& out) const override;
    Parts* parts() override { return this; }
    bool describePart(const Part& part, PartInfo& out) const override;
    int partCount(const Part& of) const override;
    Part partAt(const Part& of, int index) const override;
    int indexOfPart(const Part& part) const override;
    Part partAround(const Part& part) const override;
    Part partUnder(Point p) const override;
    Part focusedPart() const override;
    size_t selectedCount() const override { return selected_.size(); }
    std::vector<Part> selectedParts() const override;
    void actOn(const Part& part, PartAction what) override;
    Part cellAt(int row, int column) const override;
    std::vector<PartRef> headingsOf(const Part& of) const override;
    bool partsFirst() const override { return false; }

private:
    friend class TableModel;
    friend class TableHeader;

    // The kinds of its parts: a row, known by its key, and a cell, known by the row's and the column's.
    enum : int { kRowPart = 1, kCellPart = 2 };
    Part rowPart(int row) const { return Part{kRowPart, data()->rowKey(row)}; }
    int firstListedRow() const;   // (of a very long list only the rows around the view are gone through)
    Rect rowRect(int row) const;
    bool describeRow(int row, PartInfo& out) const;
    bool describeCell(int row, int columnId, PartInfo& out) const;

    // Measures of a cell that drawing it and finding things in it have in common (DIPs).
    static constexpr float kPad = 8;            // left and right of the content
    static constexpr float kIndent = 16;        // per level of the tree
    static constexpr float kExpander = 16;      // the arrow in front of a row with children ...
    static constexpr float kExpanderBack = 3;   // ... which stands a little into the padding
    // ... and of a column.
    static constexpr float kResizeGrip = 5;          // from its edge, to either side: where it can be taken hold of
    static constexpr float kMaxColumnWidth = 4000;   // the most the user can give it, by hand or in a saved layout

    // ---- columns
    struct ColPos {
        int index;    // into columns
        float x, w;   // content coordinates (before horizontal scroll)
        bool frozen;
        bool operator==(const ColPos&) const = default;
    };
    void computeColumns();
    // ci: into cols_, which computeColumns() has just made
    const TableColumn& columnAt(int ci) const { return columns_[(size_t)cols_[(size_t)ci].index]; }
    int placeOf(int columnId) const;   // into cols_, -1: not shown
    float colScreenX(const ColPos& cp) const;
    float edgeOf(const ColPos& cp) const { return colScreenX(cp) + cp.w; }   // its right edge, in the window
    int colAt(float x) const;                                                // index into cols_, -1 if none
    int resizeEdgeAt(Point p) const;                             // index into cols_ whose right edge is under p
    static float fitting(const TableColumn& col, float width);   // within what a column may have
    void fitColumn(Canvas& c, TableColumn& col);   // as wide as its content, for the rows from the top of the view on
    float measureCell(Canvas& c, int row, const TableColumn& col, TableCell& cell);
    int typeAheadColumn() const;
    void changedLayout();        // lays out, asks for a frame, tells the owner
    void revealColumn(int ci);   // scrolls sideways until it can be seen

    // ---- rows and scrolling
    Rect headerRect() const;
    Rect bodyRect() const;
    // The model, for asking it about its rows. Drawing and measuring go through here, so that
    // nothing on their way can make it change what it shows.
    const TableData* data() const { return model_; }
    int rowCount() const { return model_ ? data()->rowCount() : 0; }
    void standOnPixels();
    float wholePixels(float dips) const;   // the length nearest to this one that is a whole number of pixels
    void measureRows();
    double contentHeight() const { return (double)rowCount() * rowStep_; }
    double maxScrollY() const { return std::max(0.0, contentHeight() - bodyRect().h); }
    float maxScrollX() const { return std::max(0.f, contentW_ - bounds.w); }
    void clampScroll();
    int rowsInView() const { return std::max(1, (int)(bodyRect().h / rowStep_)); }
    // pixel row of the window where row 0 begins (far above it in a scrolled list)
    i64 originPx(const Rect& body) const;
    int rowAt(float y) const;
    void scrollTo(double y);   // glides or jumps there
    bool glides() const;
    void updateGeometry();   // everything above, and the scroll bars, from the public fields
    void placeBars();

    // ---- selection
    // this row alone / everything from the anchor to it / leave the selection as it is
    enum class Select { Only, Extend, Keep };
    enum class Reveal { No, Yes };   // scroll the row into view
    void setFocusRow(int row, Select how, Reveal reveal);
    void notifySelection();
    void toggleExpanded(int row);   // has the model open or close it (the last thing its caller does)
    void moveFocus(int delta, const Mods& mods);
    void moveSideways(bool left);
    int parentRow(int row, const TableRowInfo& info) const;
    bool selectByKey(bool ctrl);
    void openMenuByKey();
    size_t appendSelection(std::wstring& out, bool withHeader);

    // ---- drawing
    void paintHeader(Canvas& c);
    void paintHeaderCell(Canvas& c, int ci, const Rect& hr);
    void paintRows(Canvas& c, i64 origin, int topPx, int bottomPx, const Rect& body);
    void paintRow(Canvas& c, int row, float y, const Rect& body);
    void paintGroupRow(Canvas& c, int row, const Rect& rr, const TableRowInfo& info);
    void paintCell(Canvas& c, int row, const ColPos& cp, const Rect& cellRect, const TableRowInfo& info);
    void paintWithTotal(Canvas& c, const Rect& r, Color ink, Align align);
    void paintSpark(Canvas& c, const Rect& r);
    void paintFrozenEdge(Canvas& c, const Rect& body);

    // Everything the picture of the table depends on apart from the rows' data, where it is scrolled
    // to and what the pointer is over. Compared as a whole: whatever is added here counts.
    struct Look {
        float x = 0, y = 0, w = 0, h = 0;   // bounds
        float bodyY = 0, bodyH = 0;
        float scale = 1;
        int rowPx = 0;
        float scrollX = 0, frozenW = 0, contentW = 0;
        bool dark = false, activeFocus = false, headerValues = false, vbar = false, hbar = false;
        int treeColumn = -1, sortColumn = -1;
        bool sortDescending = false;
        int drag = 0, reorderTarget = -1;
        std::vector<ColPos> cols;
        std::vector<std::pair<int, int>> colKinds;   // id and alignment
        bool operator==(const Look&) const = default;
    };
    void look(const Canvas& c, const Rect& body, Look& out) const;
    // What the pointer is over, each -1 when it is over none: a row, a heading, and the edge of a
    // column that can be dragged from there (the last two are indices into cols_).
    struct Hover {
        int row = -1, header = -1, edge = -1;
        bool operator==(const Hover&) const = default;
    };
    // What the last frame in the window was drawn from: enough to tell, next time, whether the
    // frame can be made by moving its rows (paintQuiet) and by how much.
    struct Painted {
        bool valid = false;
        i64 origin = 0;
        Look look;
        int rows = 0;
        Hover hover;
    } painted_;
    Look look_;   // (kept for its memory: compared in every frame made in place)

    // ---- mouse
    bool pressHeader(const MouseEvent& e);
    bool pressRow(const MouseEvent& e);
    bool pressForMenu(const MouseEvent& e);
    void releaseHeader(const MouseEvent& e, int columnId);
    void releaseReorder(int columnId, int target);
    void releaseForMenu(const MouseEvent& e, bool pressedHeader, std::optional<u64> key);
    bool onExpander(float x, const TableRowInfo& info) const;
    void toggleRow(u64 key);
    void startResize(int ci, float x);
    void dragColumn(float x);
    void endResize();    // the button came up: the widths stay as they are now
    void undoResize();   // everything as it was at the press
    void dragToPlace(float x);
    void endPress();
    Hover hoverAt(Point p) const;
    void refreshHover();   // the list moved, or changed, under a pointer that stands still
    // the edge that is drawn as a handle: under the pointer, or being dragged
    int litEdge() const;

    TableModel* model_ = nullptr;
    ScrollBar* vbar_ = nullptr;
    ScrollBar* hbar_ = nullptr;
    // the headings, for the keyboard; they are drawn with the rest of the table
    TableHeader* header_ = nullptr;
    // how many rows there were when somebody was last told that they changed
    int toldRows_ = 0;
    std::vector<TableColumn> columns_;
    float rowHeight_ = 26;
    std::vector<ColPos> cols_;   // the visible columns; made from columns_ by computeColumns()
    float contentW_ = 0;
    float frozenW_ = 0;
    // The flexible column once the user has set widths by hand: for as long as it has the width given
    // here, it does not take up spare width. Only what the table has lost in width since then does it
    // give back, down to the width that is its own, so that the columns beside it stay in view when
    // the window is made smaller; a table as wide as before shows it as wide as before.
    struct FlexHold {
        float width = 0;   // as it was last seen while the columns were being set
        float own = 0;     // what it had before it took up spare width
        float view = 0;    // how wide the table was then
    };
    std::optional<FlexHold> flexHeld_;
    bool isHeld(const TableColumn& flex) const { return flexHeld_ && flexHeld_->width == flex.width; }
    void holdFlexColumn();   // from now on it keeps the width it is shown with; nothing moves
    float scale_ = 1;        // the window's
    int rowPx_ = 26;         // the height of a row, in pixels
    double rowStep_ = 26;    // ... and the same in DIPs
    float scrollX_ = 0;
    // (Double precision: half a million rows are millions of DIPs high.)
    double scrollY_ = 0, targetY_ = 0;
    // the view was scrolled to the end when it last moved (for autoScroll)
    bool pinnedBottom_ = true;
    double lastStep_ = 0;   // when a glide last moved; 0: at rest
    std::unordered_set<u64> selected_;
    u64 focusKey_ = 0, anchorKey_ = 0;
    bool hasFocusKey_ = false;
    Hover hover_;
    TableCell cell_;   // for drawing only: its string keeps its memory from cell to cell

    // The press under way: endPress() ends it, whatever it was. Columns and rows are remembered by
    // id and key, because both lists can change while a button is held.
    enum class Drag { None, Resize, HeaderClick, Reorder, RowPress, MenuPress } drag_ = Drag::None;
    int dragColumnId_ = -1;
    float dragStartX_ = 0;
    // Resize: how it was at the press. The edge follows the pointer in the coordinates of the screen.
    struct ResizeStart {
        float shown = 0;   // the width the column was shown with
        float grab = 0;    // from its edge to where it was taken hold of
        float scrollX = 0;
        // For when the drag is given up, or nothing was moved:
        float width = 0, flexWidth = 0;   // of the column and of the flexible one
        std::optional<FlexHold> held;
        bool stretched = false;   // the flexible column was taking up spare width, or was held
    } resize_;
    // index into cols_ of the column it would go in front of; cols_.size(): to the end
    int reorderTarget_ = -1;
    bool pressedHeader_ = false;      // MenuPress: on the header, not on a row
    std::optional<u64> pressKey_;     // the row that was pressed
    bool pendingDeselect_ = false;    // that row alone is selected when the button comes up
    std::optional<u64> clickedKey_;   // the row of the last click: a double click is two on the same row

    // type-ahead
    std::wstring typeBuf_;
    double typeTime_ = 0;
};

}   // namespace ui
