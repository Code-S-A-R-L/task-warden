// Tests for the widgets (src/ui) as far as they work without a window: the text box that edits its own
// text, the queue from the worker threads to the window, lists with their selection and their columns,
// and the two small boxes that lie over everything.
//
// What the mouse does to a list is played by calling what the window would call.
#include "harness.h"

#include "ui/canvas_context.h"
#include "ui/canvas_text_units.h"
#include "ui/controls_textbox.h"
#include "ui/strip.h"
#include "ui/table.h"
#include "ui/widget_notices.h"
#include "ui/widget_queue.h"

#include <cmath>

using namespace tests;
using namespace ui;

namespace {

// ---------------------------------------------------------------- the text box
KeyEvent key(UINT vk, Mods mods = {}) {
    return KeyEvent{vk, mods, false};
}
constexpr Mods kCtrl{.ctrl = true}, kShift{.shift = true}, kAltGr{.ctrl = true, .alt = true};

void testLineEditor() {
    using Did = LineEditor::Did;
    LineEditor e;
    CHECK(e.key(key(VK_BACK)) == Did::Moved && e.key(key(VK_DELETE)) == Did::Moved &&
          e.key(key(VK_LEFT)) == Did::Moved && e.key(key(VK_TAB)) == Did::Nothing && e.text().empty());
    e.selectAll();
    CHECK(!e.allSelected());   // (there is nothing to select)
    e.set(L"one two  ");
    CHECK(e.caret() == 9 && e.key(key(VK_BACK, kCtrl)) == Did::Changed && e.text() == L"one " &&
          e.key(key(VK_BACK, kCtrl)) == Did::Changed && e.text().empty());
    e.set(L"one two");
    // Ctrl+Alt makes letters: it is not Ctrl
    CHECK(e.key(key(VK_BACK, kAltGr)) == Did::Changed && e.text() == L"one tw");
    CHECK(e.key(key(VK_HOME)) == Did::Moved && e.caret() == 0 && e.insert(L">") && e.text() == L">one tw" &&
          e.caret() == 1 && e.key(key(VK_DELETE)) == Did::Changed && e.text() == L">ne tw");
    CHECK(e.key(key(VK_END)) == Did::Moved && e.caret() == e.text().size() && !e.insert(L""));
    e.selectAll();
    CHECK(e.allSelected() && e.insert(L"new") && e.text() == L"new" && !e.allSelected() && e.caret() == 3);
    e.selectAll();
    CHECK(e.insert(L"") && e.text().empty());   // nothing in place of everything
    e.set(L"abc");
    e.selectAll();
    CHECK(e.key(key(VK_DELETE)) == Did::Changed && e.text().empty());
    e.set(L"abc");
    e.selectAll();
    CHECK(e.key(key(VK_LEFT)) == Did::Moved && !e.allSelected() && e.text() == L"abc");

    // One character as a reader sees it, whatever it is made of.
    for (const wchar_t* one : {L"\xD83D\xDE00", L"e\u0301\u0302", L"\xD83D\xDC69\x200D\xD83D\xDCBB"}) {
        e.set(std::wstring(L"a") + one + L"b");
        CHECK(e.key(key(VK_LEFT)) == Did::Moved && e.key(key(VK_LEFT)) == Did::Moved && e.caret() == 1 &&
              e.key(key(VK_DELETE)) == Did::Changed && e.text() == L"ab");
        e.set(std::wstring(L"a") + one);
        CHECK(e.key(key(VK_BACK)) == Did::Changed && e.text() == L"a");
    }

    // As much as there is room for, and no half of a character.
    e.set(L"");
    CHECK(e.insert(std::wstring(kMaxBoxText + 900, L'x')) && e.text().size() == kMaxBoxText && !e.insert(L"y"));
    e.key(key(VK_BACK));
    CHECK(!e.insert(L"\xD83D\xDE00") && e.text().size() == kMaxBoxText - 1 && e.insert(L"yz") &&
          e.text().size() == kMaxBoxText && e.text().back() == L'y');
    e.selectAll();
    CHECK(e.insert(std::wstring(kMaxBoxText - 1, L'z') + L"\xD83D\xDE00") && e.text().size() == kMaxBoxText - 1);

    Random random(31);
    const wchar_t* pieces[] = {
        L"a", L"word ", L"  ", L"\u4E2D", L"\xD83D\xDE00", L"e\u0301", L"\xD83D\xDC69\x200D\xD83D\xDCBB"};
    const UINT keys[] = {VK_LEFT, VK_LEFT, VK_RIGHT, VK_HOME, VK_END, VK_BACK, VK_BACK, VK_DELETE};
    e.set(L"");
    std::wstring trail;   // the last edits, for the message of a failure
    for (int i = 0; i < 20000; ++i) {
        const u32 what = random.below(20);
        if (what == 0) {
            e.selectAll();
            trail += L" all";
        } else if (what < 10) {
            const u32 piece = random.below(_countof(pieces));
            e.insert(pieces[piece]);
            trail += format(L" +%u", piece);
        } else {
            const UINT k = keys[random.below(_countof(keys))];
            const bool ctrl = !random.below(6);
            e.key(key(k, ctrl ? kCtrl : Mods{}));
            trail += format(L" %ls%02X", ctrl ? L"^" : L"", k);
        }
        if (trail.size() > 160) trail.erase(0, trail.size() - 160);
        const std::wstring& s = e.text();
        bool whole = e.caret() <= s.size() && textBoundary(s, e.caret());
        for (size_t k = 0; k < s.size() && whole; ++k) {
            if (IS_HIGH_SURROGATE(s[k])) {
                ++k;   // (not inside the macro, which names its argument twice)
                whole = k < s.size() && IS_LOW_SURROGATE(s[k]);
            } else {
                whole = !IS_LOW_SURROGATE(s[k]);
            }
        }
        if (!whole) {
            std::wstring units;
            for (const wchar_t ch : s)
                units += format(L" %04X", ch);
            return void(
                expect(false, L"no edit leaves half a character, or the caret in the middle of one",
                       format(L"edit %d; caret %zu; text:%ls; edits:%ls", i, e.caret(), units.c_str(), trail.c_str())));
        }
        if (s.size() > 300) e.set(L"");
    }
}

// ---------------------------------------------------------------- the queue
void testQueue() {
    UiQueue& queue = UiQueue::get();
    std::vector<int> ran;
    const auto say = [&](int what) {
        return [&ran, what] {
            ran.push_back(what);
        };
    };
    CHECK(!queue.post(say(1)));   // nobody is there to run it
    queue.run();
    CHECK(ran.empty());
    const HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!window) abandon(L"Windows gives this program no window, not even an invisible one");
    queue.open(window);

    for (int i = 0; i < 5; ++i)
        CHECK(queue.post(say(i)));
    queue.run();
    CHECK((ran == std::vector<int>{0, 1, 2, 3, 4}));
    ran.clear();
    // What a function posts is for the next time; one that runs out of memory takes no other with it.
    queue.post([&] {
        say(1)();
        queue.post(say(9));
    });
    queue.post([&] {
        say(2)();
        throw std::bad_alloc();
    });
    queue.post(say(3));
    queue.run();
    CHECK((ran == std::vector<int>{1, 2, 3}));
    queue.run();
    CHECK((ran == std::vector<int>{1, 2, 3, 9}));
    ran.clear();
    // A function with a message loop of its own (a menu): what comes behind it is run in there, once.
    queue.post([&] {
        say(1)();
        queue.run();
        say(4)();
    });
    queue.post(say(2));
    queue.post(say(3));
    queue.run();
    CHECK((ran == std::vector<int>{1, 2, 3, 4}));
    ran.clear();

    // From several threads at once: nothing is lost, and what one thread posts stays in its order.
    constexpr int kThreads = 4, kEach = 1000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kEach; ++i)
                queue.post(say(t * kEach + i));
        });
    for (int i = 0; i < 200; ++i)
        queue.run();
    for (std::thread& t : threads)
        t.join();
    queue.run();
    int last[kThreads] = {-1, -1, -1, -1}, disorder = 0;
    for (const int v : ran) {
        disorder += v % kEach != last[v / kEach] + 1;
        last[v / kEach] = v % kEach;
    }
    expect(ran.size() == kThreads * kEach && disorder == 0, L"4000 functions from four threads",
           format(L"%zu ran, %d out of order", ran.size(), disorder));

    // Windows takes only so many messages. The functions are there all the same, and the window is told again.
    const auto drain = [&] {
        MSG msg;
        int announced = 0;
        while (PeekMessageW(&msg, window, 0, 0, PM_REMOVE))
            announced += msg.message == WM_APP_POST;
        return announced;
    };
    CHECK(drain() > 0);
    ran.clear();
    for (int i = 0; i < 10500; ++i)
        queue.post(say(i));
    if (queue.wakeLost()) {
        drain();
        queue.wakeAgain();
        CHECK(!queue.wakeLost() && drain() == 1);
    } else {
        note(L"this Windows takes more than 10,500 messages: a refused one could not be tried");
    }
    queue.run();
    CHECK(ran.size() == 10500);

    // Closed with work left: it is dropped, not run, and what it held may post again on its way out.
    struct Poster {
        ~Poster() {
            *said = UiQueue::get().post([] {}) ? 2 : 1;
        }
        int* said;
    };
    int said = 0;
    ran.clear();
    auto held = std::shared_ptr<Poster>(new Poster{&said});
    queue.post([held, &ran] { ran.push_back(1); });
    held.reset();
    CHECK(said == 0);
    queue.close();
    CHECK(said == 1 && !queue.post(say(1)) && !queue.wakeLost());
    queue.run();
    CHECK(ran.empty());
    drain();
    DestroyWindow(window);
}

// ---------------------------------------------------------------- lists
class List : public TableModel {
public:
    void setRows(std::vector<u64> keys) {
        keys_ = std::move(keys);
        at_.clear();
        for (size_t i = 0; i < keys_.size(); ++i)
            at_.emplace(keys_[i], static_cast<int>(i));
    }
    void setCount(int n) {
        std::vector<u64> keys(static_cast<size_t>(n));
        for (size_t i = 0; i < keys.size(); ++i)
            keys[i] = i + 1;
        setRows(std::move(keys));
    }
    int rowCount() const override { return static_cast<int>(keys_.size()); }
    u64 rowKey(int row) const override { return keys_.at(static_cast<size_t>(row)); }
    int rowOfKey(u64 k) const override {
        const auto it = at_.find(k);
        return it == at_.end() ? -1 : it->second;
    }
    void cell(int row, int columnId, TableCell& out) const override {
        out.text = text ? text(rowKey(row), columnId) : format(L"%llu/%d", rowKey(row), columnId);
    }
    void sortBy(int columnId, bool descending) override {
        sorted = columnId;
        sortedDescending = descending;
        ++sorts;
        if (onSort) onSort();
    }
    void activate(int row) override { activated.push_back(rowKey(row)); }
    void rowMenu(std::optional<u64> k, int, Point) override { menus.push_back(k); }
    void selectionChanged() override { ++selections; }

    std::function<std::wstring(u64, int)> text;
    std::function<void()> onSort;
    std::vector<u64> activated;
    std::vector<std::optional<u64>> menus;
    int sorted = -1, sorts = 0, selections = 0;
    bool sortedDescending = false;

private:
    std::vector<u64> keys_;
    std::unordered_map<u64, int> at_;
};

std::vector<TableColumn> fourColumns() {
    std::vector<TableColumn> cols(4);
    const wchar_t* titles[] = {L"Name", L"Second", L"Third", L"Fourth"};
    const float widths[] = {200, 100, 80, 80};
    for (int i = 0; i < 4; ++i) {
        cols[static_cast<size_t>(i)].id = i + 1;
        cols[static_cast<size_t>(i)].title = titles[i];
        cols[static_cast<size_t>(i)].width = widths[i];
    }
    cols[0].canHide = false;
    return cols;
}

// A table on its own, 600 x 400 at (10, 20), and the hand on the mouse.
struct Shown {
    explicit Shown(int rows = 10, int flex = -1) {
        list.setCount(rows);
        table.flexColumnId = flex;
        table.setModel(&list);
        table.setBounds(Rect{10, 20, 600, 400});
        table.setColumns(fourColumns());
        table.onLayoutChanged = [this] {
            ++layouts;
        };
    }
    std::vector<Table::ColumnPlace> places() {
        float top = 0, bottom = 0;
        return table.columnPlaces(top, bottom);
    }
    static MouseEvent at(float x, float y, int clicks = 0, MouseButton::Id button = MouseButton::Left) {
        return MouseEvent{Point{x, y}, button, clicks, {}};
    }
    void press(float x, float y = kHeading) { table.onMouseDown(at(x, y, 1)); }
    void move(float x, float y = kHeading) { table.onMouseMove(at(x, y, 0, MouseButton::None)); }
    void release(float x, float y = kHeading) { table.onMouseUp(at(x, y)); }
    void drag(float from, float to) {
        press(from);
        for (int i = 1; i <= 5; ++i)
            move(from + (to - from) * static_cast<float>(i) / 5);
        release(to);
    }
    // (while it is not scrolled)
    float rowY(int row) const { return 20 + 30 + 26 * (static_cast<float>(row) + 0.5f); }

    static constexpr float kHeading = 32;
    List list;
    Table table;
    int layouts = 0;
};

bool alike(float a, float b) {
    return std::abs(a - b) < 0.01f;
}
std::wstring told(const std::vector<Table::ColumnPlace>& places) {
    std::wstring s;
    for (const Table::ColumnPlace& p : places)
        s += format(L"%s %g..%g  ", p.title.c_str(), p.left, p.right);
    return s;
}
bool same(const std::vector<Table::ColumnPlace>& a, const std::vector<Table::ColumnPlace>& b, float within = 0.01f) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](const auto& p, const auto& q) {
               return p.title == q.title && std::abs(p.left - q.left) <= within &&
                      std::abs(p.right - q.right) <= within;
           });
}

void testSelection() {
    for (const int n : {300, 100000}) {
        Shown s(n);
        s.table.selectAll();
        std::vector<u64> odd;
        for (int k = 1; k <= n; k += 2)
            odd.push_back(static_cast<u64>(k));
        s.list.setRows(odd);
        s.table.dataChanged();
        const std::vector<int> rows = s.table.selectedRows();
        expect(s.table.selection().size() == odd.size() && rows.size() == odd.size() && rows.front() == 0 &&
                   rows.back() == static_cast<int>(odd.size()) - 1,
               format(L"half of %d selected rows go, the others stay selected", n),
               format(L"%zu of %zu", s.table.selection().size(), odd.size()));
        // The numbers that have gone are given out again: those rows are other ones.
        s.list.setCount(n);
        s.table.dataChanged();
        CHECK(s.table.selection().size() == odd.size() && !s.table.isSelected(2) && s.table.isSelected(1));
        s.list.setRows({});
        s.table.dataChanged();
        CHECK(s.table.selection().empty() && s.table.focusRow() == -1);
    }
    Shown s;
    s.table.selectKey(5);
    CHECK(s.table.focusRow() == 4 && s.table.isSelected(5));
    s.list.setRows({9, 8, 7, 6, 5, 4});   // sorted the other way: the selection stays with its row
    s.table.dataChanged();
    CHECK(s.table.focusRow() == 4 && s.table.selectedRows() == std::vector<int>{4});
    s.list.setRows({9, 8});
    s.table.dataChanged();
    s.list.setRows({9, 5, 8});
    s.table.dataChanged();
    CHECK(s.table.focusRow() == -1 && s.table.selection().empty());

    // The keyboard
    Shown k;
    k.table.onKey(key(VK_DOWN));
    CHECK(k.table.focusRow() == 0);
    k.table.onKey(key(VK_END, kShift));
    CHECK(k.table.selection().size() == 10 && k.table.focusRow() == 9);
    k.table.onKey(key(VK_HOME));
    k.table.onKey(key(VK_DOWN, kCtrl));
    k.table.onKey(key(VK_DOWN, kCtrl));
    CHECK(k.table.selectedRows() == std::vector<int>{0} && k.table.focusRow() == 2);
    k.table.onKey(key(VK_SPACE, kCtrl));
    CHECK((k.table.selectedRows() == std::vector<int>{0, 2}));
    k.table.onKey(key(VK_RETURN));
    CHECK(k.list.activated == std::vector<u64>{3});
    k.table.onKey(KeyEvent{VK_RETURN, {}, true});   // held down: not again and again
    CHECK(k.list.activated.size() == 1);
    k.table.multiSelect = false;
    k.table.onKey(key(VK_END, kShift));
    CHECK(k.table.selectedRows() == std::vector<int>{9});
    k.table.onKey(key(VK_ESCAPE));
    CHECK(k.table.selection().empty());
    k.list.text = [](u64 row, int) {
        return format(L"%s%llu", row % 3 ? L"alpha" : L"beta", row);
    };
    k.table.onKey(key(VK_HOME));
    k.table.onChar(L'b');
    CHECK(k.table.focusRow() == 2);   // the first row that begins with it
    k.table.onChar(L'e');
    CHECK(k.table.focusRow() == 2);

    // The mouse
    Shown m;
    m.press(50, m.rowY(3));
    m.release(50, m.rowY(3));
    CHECK(m.table.selectedRows() == std::vector<int>{3} && m.list.activated.empty());
    m.table.onMouseDown(Shown::at(50, m.rowY(3), 2));
    CHECK(m.list.activated == std::vector<u64>{4});
    m.press(50, m.rowY(3));
    m.release(50, m.rowY(3));
    // the list sorts itself between two clicks: they are two single ones
    m.list.setRows({10, 9, 8, 7, 6, 5, 4, 3, 2, 1});
    m.table.dataChanged();
    m.table.onMouseDown(Shown::at(50, m.rowY(3), 2));
    CHECK(m.list.activated.size() == 1 && m.table.selectedRows() == std::vector<int>{3} && m.table.isSelected(7));
    // The menu is for the row that was pressed, wherever it is when the button comes up. For one
    // that has gone there is none.
    m.table.onMouseDown(Shown::at(50, m.rowY(0), 1, MouseButton::Right));
    m.list.setRows({1, 2, 3, 10});
    m.table.dataChanged();
    m.table.onMouseUp(Shown::at(50, m.rowY(0), 0, MouseButton::Right));
    CHECK(m.list.menus.size() == 1 && m.list.menus[0] == std::optional<u64>(10));
    m.table.onMouseDown(Shown::at(50, m.rowY(0), 1, MouseButton::Right));
    m.list.setRows({2, 3});
    m.table.dataChanged();
    m.table.onMouseUp(Shown::at(50, m.rowY(0), 0, MouseButton::Right));
    CHECK(m.list.menus.size() == 1);

    // Copied for a spreadsheet: no field ends early, and none is a formula.
    Shown copy(1);
    copy.list.text = [](u64, int column) {
        return std::wstring(column == 1 ? L"=1+1" : column == 2 ? L"a\tb\r\nc" : column == 3 ? L"\"x\" y" : L"-12.5 %");
    };
    copy.table.selectAll();
    const std::wstring row = copy.table.selectionAsText(false);
    expect(row.size() > 4 && row[0] != L'=' && row.find(L"\ta b  c\t") != std::wstring::npos &&
               row.find(L"\t\"\"\"x\"\" y\"\t") != std::wstring::npos && row.ends_with(L"\t-12.5 %\r\n"),
           L"a copied row", row);
    CHECK(copy.table.selectionAsText(true).starts_with(L"Name\tSecond\tThird\tFourth\r\n"));
}

// ---------------------------------------------------------------- columns
// The edge that is dragged stays under the pointer, what is left of it does not move, and no column but
// the flexible one changes its width.
void testDragging() {
    int wrong = 0;
    for (const bool frozen : {false, true})
        for (const int flex : {-1, 1, 2, 4})
            for (const float wide : {600.f, 300.f})   // with width to spare, and scrolled
                for (int edge = 0; edge < 4; ++edge)
                    for (const float grab : {-3.f, 0.f, 4.f}) {
                        Shown s(10, flex);
                        s.table.freezeFirstColumn = frozen;
                        s.table.setBounds(Rect{10, 20, wide, 400});
                        if (wide < 460) s.table.onWheel(MouseEvent{}, 1, 0);
                        const auto before = s.places();
                        const size_t c = static_cast<size_t>(edge);
                        const float from = before[c].right + grab;
                        // out of reach
                        if (from >= 10 + wide || (frozen && edge && before[c].right < before[0].right + 5)) continue;
                        const std::wstring where =
                            format(L"edge %d of %d wide, flexible %d, frozen %d, taken hold of at %+g", edge,
                                   static_cast<int>(wide), flex, frozen, grab);
                        s.press(from);
                        for (const float by : {1.f, 17.f, 60.f, 5.f, -20.f, -40.f, 30.f}) {
                            s.move(from + by);
                            const auto now = s.places();
                            bool ok = now.size() == 4 && alike(now[c].right, before[c].right + by);
                            for (size_t i = 0; i <= c && ok; ++i)
                                ok = alike(now[i].left, before[i].left);
                            for (size_t i = 0; i < 4 && ok; ++i)
                                ok = i == c || static_cast<int>(i) + 1 == flex ||
                                     alike(now[i].right - now[i].left, before[i].right - before[i].left);
                            if (!ok && ++wrong <= 5)
                                expect(false, L"the edge follows the pointer: " + where,
                                       format(L"after %+g: ", by) + told(before) + L"-> " + told(now));
                        }
                        const auto last = s.places();
                        s.release(from + 30);
                        const auto after = s.places();
                        // Letting go changes no width. (A view that was scrolled may have to come
                        // back for the columns to fill it.)
                        bool kept = after.size() == 4 && s.layouts == 1 && s.list.sorts == 0;
                        for (size_t i = 0; i < 4 && kept; ++i)
                            kept = alike(after[i].right - after[i].left, last[i].right - last[i].left) &&
                                   (wide < 460 || alike(after[i].left, last[i].left));
                        if (!kept && ++wrong <= 5)
                            expect(false, L"letting go changes nothing: " + where, told(last) + L"-> " + told(after));
                        // What is saved gives the same picture again.
                        Shown again(10, flex);
                        again.table.freezeFirstColumn = frozen;
                        again.table.setBounds(Rect{10, 20, wide, 400});
                        again.table.loadLayout(s.table.saveLayout());
                        auto loaded = again.places();
                        const bool sameWidths =
                            std::equal(loaded.begin(), loaded.end(), after.begin(), [](const auto& p, const auto& q) {
                                return std::abs((p.right - p.left) - (q.right - q.left)) <= 1;
                            });
                        if (!sameWidths && ++wrong <= 5)
                            expect(false, L"a saved layout looks the same: " + where,
                                   s.table.saveLayout() + L": " + told(after) + L"-> " + told(loaded));
                    }
    expect(wrong == 0, L"columns are resized as they should be", format(L"%d times they were not", wrong));
}

void testColumns() {
    {   // the limits
        Shown s;
        const auto before = s.places();
        s.drag(before[1].right, -5000);
        CHECK(alike(s.places()[1].right - s.places()[1].left, 36) && alike(s.places()[1].left, before[1].left));
        s.drag(s.places()[1].right, 90000);
        CHECK(alike(s.places()[1].right - s.places()[1].left, 4000));
        s.drag(s.places()[1].left, 500);
        CHECK(alike(s.places()[0].right, 500));
        Shown frozen;   // the edge of a column that does not scroll cannot be dragged out of the list
        frozen.table.freezeFirstColumn = true;
        frozen.drag(frozen.places()[0].right, 5000);
        CHECK(frozen.places()[0].right < 10 + 600);
    }
    {   // a click on an edge, and a drag that is given up, leave everything as it was
        for (const int flex : {-1, 1, 3}) {
            Shown s(10, flex);
            const auto before = s.places();
            const std::wstring saved = s.table.saveLayout();
            for (const auto& place : before) {
                s.press(place.right);
                s.release(place.right);
                s.press(place.right);
                s.move(place.right + 40);
                s.move(place.right - 15);
                s.table.onCaptureLost();
            }
            expect(same(before, s.places()) && s.table.saveLayout() == saved && s.layouts == 0 && s.list.sorts == 0,
                   format(L"nothing was dragged, nothing changes (flexible %d)", flex), told(s.places()));
        }
    }
    {   // a flexible column whose neighbours were set by hand gives way when the list gets narrower, and comes back
        Shown s(10, 1);
        s.drag(s.places()[1].right, s.places()[1].right + 30);
        const auto set = s.places();
        CHECK(alike(set[0].right - set[0].left, 340) && alike(set[1].right - set[1].left, 130));
        s.table.setBounds(Rect{10, 20, 500, 400});
        CHECK(alike(s.places()[0].right - s.places()[0].left, 240) &&
              alike(s.places()[1].right - s.places()[1].left, 130));
        s.table.setBounds(Rect{10, 20, 600, 400});
        CHECK(same(set, s.places()));
        s.table.setBounds(Rect{10, 20, 100, 400});
        CHECK(s.places()[0].right - s.places()[0].left > 199);   // not below the width that is its own
    }
    {   // headings: a click sorts, dragging one moves its column
        Shown s;
        auto places = s.places();
        const auto middle = [&](size_t i) {
            return (places[i].left + places[i].right) / 2;
        };
        s.press(middle(2));
        s.release(middle(2));
        CHECK(s.list.sorted == 3 && !s.list.sortedDescending && s.table.sortColumn == 3);
        s.press(middle(2));
        s.release(middle(2));
        CHECK(s.list.sorted == 3 && s.list.sortedDescending && s.layouts == 2);
        s.press(middle(2));
        s.release(middle(1));   // (without a move in between: let go over another heading)
        CHECK(s.list.sorts == 2);
        s.drag(middle(3), places[1].left + 5);
        places = s.places();
        CHECK(places.size() == 4 && places[1].title == L"Fourth" && places[2].title == L"Second" &&
              places[3].title == L"Third" && s.list.sorts == 2);
        s.drag(middle(0), places[3].right + 50);
        CHECK(s.places()[3].title == L"Name" && s.places()[0].title == L"Fourth");
        s.table.setColumnVisible(2, false);
        CHECK(s.places().size() == 3 && s.places()[1].title == L"Third");
    }
}

void testLayouts() {
    const auto broken = [](Shown& s) -> std::wstring {
        std::vector<int> ids;
        for (const TableColumn& c : s.table.columns) {
            ids.push_back(c.id);
            if (!std::isfinite(c.width) || c.width < c.minWidth || c.width > 4000)
                return format(L"column %d is %g wide", c.id, c.width);
            if (!c.canHide && !c.visible) return format(L"column %d is hidden", c.id);
        }
        std::sort(ids.begin(), ids.end());
        if (ids != std::vector<int>{1, 2, 3, 4}) return L"columns are missing, or there twice";
        if (s.table.sortColumn >= 0 && !s.table.column(s.table.sortColumn))
            return format(L"sorted by column %d, which there is not", s.table.sortColumn);
        for (const auto& p : s.places())
            if (!std::isfinite(p.left) || !(p.right >= p.left)) return L"places: " + told(s.places());
        return {};
    };
    const wchar_t* const kLayouts[] = {L"",
                                       L";",
                                       L"sort=",
                                       L"sort=99,1",
                                       L"sort=-5,1",
                                       L"sort=2",
                                       L"cols=",
                                       L"cols=1",
                                       L"cols=1:0:1|2:-500:1|3:99999999:1|4:2147483648:1",
                                       L"cols=1:100:0",
                                       L"cols=1:100:1|1:200:1|1:300:1",
                                       L"cols=7:100:1",
                                       L"cols=4:50:1|3:50:1",
                                       L"cols=:::|||::1:1",
                                       L"cols=2:nan:1",
                                       L"flex=0",
                                       L"flex=0;held=",
                                       L"flex=0;held=-1,-1",
                                       L"flex=0;held=2147483647,2147483647",
                                       L"flex=0;held=-2147483648,1",
                                       L"flex=1;held=600,200",
                                       L"held=600,200",
                                       L"sort=1,1;sort=2,0;cols=1:90:1;cols=2:90:1;flex=0",
                                       L"SORT=2,1;COLS=2:90:1",
                                       L"nonsense;more of it=1"};
    for (const wchar_t* layout : kLayouts)
        for (const int flex : {-1, 1, 3}) {
            Shown s(10, flex);
            s.table.loadLayout(layout);
            const std::wstring wrong = broken(s);
            if (!wrong.empty())
                expect(false, format(L"the layout \"%s\" with flexible column %d", layout, flex), wrong);
        }
    Random random(32);
    std::wstring wrong;
    for (int i = 0; i < 20000 && wrong.empty(); ++i) {
        Shown s(3, random.below(2) ? 1 : 3);
        std::wstring layout = L"sort=2,1;cols=1:210:1|2:100:0|3:80:1|4:80:1;flex=0;held=600,200";
        for (u32 n = random.below(6); n; --n)
            layout[random.below(static_cast<u32>(layout.size()))] = L"0123456789-:;|,=scx\xD800"[random.below(20)];
        s.table.loadLayout(layout);
        wrong = broken(s);
        if (!wrong.empty()) wrong += L" after " + layout;
    }
    expect(wrong.empty(), L"damaged layouts", wrong);
    Shown s;
    s.table.loadLayout(L"sort=3,1;cols=4:90:1|3:70:0|2:100:1|1:200:1");
    CHECK(s.table.saveLayout() == L"sort=3,1;cols=4:90:1|3:70:0|2:100:1|1:200:1" && s.places().size() == 3 &&
          s.places()[0].title == L"Fourth");
}

// Things that go away in the middle of it.
void testChanges() {
    const auto other = [] {
        std::vector<TableColumn> cols(2);
        cols[0].id = 11;
        cols[1].id = 12;
        return cols;
    };
    for (const float grab : {0.f, -40.f}) {   // the edge of a column, and its heading
        Shown s(10, 1);
        const float from = s.places()[1].right + grab;
        s.press(from);
        s.move(from + 20);
        s.table.setColumns(other());
        const auto fresh = s.places();
        s.move(from + 60);
        s.release(from + 60);
        CHECK(fresh.size() == 2 && same(fresh, s.places()) && s.list.sorts == 0 && s.layouts == 0);
        s.press(from);
        s.move(from + 20);
        s.table.setColumns({});
        s.move(from - 60);
        s.release(from - 60);
        CHECK(s.places().empty());
    }
    {   // the column is hidden while its edge is held
        Shown s;
        const float from = s.places()[1].right;
        s.press(from);
        s.move(from + 20);
        s.table.setColumnVisible(2, false);
        s.move(from + 40);
        s.release(from + 40);
        CHECK(s.places().size() == 3 && alike(s.places()[0].right - s.places()[0].left, 200));
    }
    {   // the model goes first, or is given to another table
        Table table, second;
        table.setBounds(Rect{0, 0, 300, 200});
        table.setColumns(fourColumns());
        {
            List list;
            list.setCount(1000);
            table.setModel(&list);
            table.selectAll();
            table.onMouseDown(Shown::at(20, 60, 1));
        }
        CHECK(!table.model() && table.selectedRows().empty());
        table.onMouseUp(Shown::at(20, 60));
        table.onKey(key(VK_DOWN));
        table.onChar(L'a');
        table.onWheel(MouseEvent{}, 0, -3);
        table.dataChanged();
        CHECK(table.selection().empty() && table.focusRow() == -1 && table.selectionAsText(true).empty());
        List list;
        list.setCount(5);
        table.setModel(&list);
        second.setModel(&list);
        CHECK(!table.model() && second.model() == &list);
        second.setModel(nullptr);
        CHECK(!second.model());
    }
    {   // what a handler does may be the end of the table
        List list;
        list.setCount(5);
        auto table = std::make_unique<Table>();
        table->setBounds(Rect{0, 0, 600, 200});
        table->setColumns(fourColumns());
        table->setModel(&list);
        table->onLayoutChanged = [&] {
            table.reset();
        };
        Table* raw = table.get();
        raw->onMouseDown(Shown::at(300, 10, 1));
        raw->onMouseUp(Shown::at(320, 10));
        CHECK(!table);
        table = std::make_unique<Table>();
        table->setBounds(Rect{0, 0, 600, 200});
        table->setColumns(fourColumns());
        table->setModel(&list);
        list.onSort = [&] {
            table.reset();
        };
        raw = table.get();
        raw->onMouseDown(Shown::at(250, 10, 1));
        raw->onMouseUp(Shown::at(250, 10));
        CHECK(!table && list.sorts == 1);
    }
}

// ---------------------------------------------------------------- drawn
struct Picture {
    static constexpr int kW = 500, kH = 340;
    explicit Picture(RenderContext& graphics) : canvas(Canvas::Use::Picture, graphics) {
        if (!canvas.attachBitmap(kW, kH, 1)) abandon(L"no picture could be made to draw in");
        canvas.begin(Theme::darkTheme());
        canvas.fill(Rect{0, 0, kW, kH}, Color::hex(0x204060));
        paper = canvas.frame()[0];
    }
    // Is everything outside this rectangle as it was, and something inside it not?
    bool drawnWithin(int l, int t, int r, int b) const {
        size_t inside = 0, outside = 0;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                if (((canvas.frame()[y * kW + x] ^ paper) & 0xFFFFFF) != 0)
                    ++(x >= l && x < r && y >= t && y < b ? inside : outside);
        return inside > 0 && outside == 0;
    }
    Canvas canvas;
    u32 paper = 0;
};

// The readout on the taskbar is drawn light on black, and a pixel is as opaque as it is bright. Over a dark
// taskbar it keeps what was drawn; over a light one white turns black, and a colour the dark shade of itself.
void testInk() {
    const auto ink = [](u32 drawn, bool darkInk, u32 least = 1) {
        return ui::StripWindow::inkPixel(drawn, darkInk, least);
    };
    CHECK(ink(0x00FFFFFF, false) == 0xFFFFFFFF && ink(0x00804020, false) == 0x80804020);
    CHECK(ink(0, false) == 0x01000000 && ink(0, false, 0) == 0 && ink(0, true) == 0x01000000);
    CHECK(ink(0x00FFFFFF, true) == 0xFF000000 && ink(0x00B0B0B0, true) == 0xB0000000);
    // a warning's red and an answered ping's green stay what they are
    CHECK(ink(0x00FF5C52, true) == 0xFFAD0A00 && ink(0x004DFF6B, true) == 0xFF00B21E);
    // (Windows wants the colour multiplied by the opacity: never more of a colour than that.)
    bool multiplied = true;
    for (const u32 drawn : {0x00123456u, 0x00FF0000u, 0x0000FF7Fu, 0x00010101u, 0x007F7F80u})
        for (const bool dark : {false, true}) {
            const u32 out = ink(drawn, dark), opacity = out >> 24;
            multiplied = multiplied && ((out >> 16) & 0xFF) <= opacity && ((out >> 8) & 0xFF) <= opacity &&
                         (out & 0xFF) <= opacity;
        }
    CHECK(multiplied);
}

void testNotices() {
    const Rect client{0, 0, Picture::kW, Picture::kH};
    const std::wstring longText(100000, L'W'), lines = L"first line\nand a second one\r\n\nand the last";
    RenderContext graphics;
    for (const bool safe : {false, true}) {
        graphics.requestSafeGraphics(safe);
        const wchar_t* how = safe ? L"with the built-in font" : L"with the fonts of Windows";
        for (const Point at : {Point{0, 0}, Point{499, 339}, Point{250, 5}, Point{0, 339}})
            for (const std::wstring& text : {std::wstring(L"A few words"), lines}) {
                Picture p(graphics);
                Tooltip tip;
                tip.show(text, at);
                tip.paint(p.canvas, client);
                p.canvas.end();
                expect(p.drawnWithin(2, 2, Picture::kW - 1, Picture::kH - 1) && p.canvas.clipFaults() == 0,
                       format(L"a tooltip at %g, %g stays in the window, %s", at.x, at.y, how));
            }
        for (const std::wstring& text : {std::wstring(L"Copied 1 row"), lines, longText})
            for (const bool error : {false, true}) {
                Picture p(graphics);
                Toast toast;
                toast.show(text, error, 100);
                toast.paint(p.canvas, client);
                p.canvas.end();
                expect(p.drawnWithin(2, Picture::kH - 100, Picture::kW - 2, Picture::kH - 20) &&
                           p.canvas.clipFaults() == 0,
                       format(L"a message of %zu characters, %s", text.size(), how));
            }
        Picture small(graphics);
        Tooltip tip;
        Toast toast;
        tip.show(longText, Point{5, 5});
        toast.show(longText, true, 0);
        for (const Rect& tiny : {Rect{0, 0, 0, 0}, Rect{0, 0, 1, 1}, Rect{0, 0, 30, 10}}) {
            tip.paint(small.canvas, tiny);
            toast.paint(small.canvas, tiny);
        }
        CHECK(small.canvas.clipFaults() == 0);
    }

    Tooltip tip;
    CHECK(!tip.showing() && !tip.hide());
    tip.show(L"text", Point{100, 100});
    CHECK(tip.showing() && !tip.leftBehind(Point{103, 98}) && tip.leftBehind(Point{106, 100}) &&
          tip.leftBehind(Point{100, 94}) && tip.hide() && !tip.showing() && !tip.hide());
    Toast toast;
    CHECK(!toast.expire(1e9));
    toast.show(L"done", false, 100);
    CHECK(toast.showing() && !toast.expire(102.9) && toast.expire(103) && !toast.showing() && !toast.expire(104));
    toast.show(L"done", false, 100);
    toast.show(L"failed", true, 101);   // takes the place of the first, with its own and longer time
    CHECK(!toast.expire(106.9) && toast.expire(107));
}

void testDrawnList() {
    RenderContext graphics;
    for (const bool safe : {false, true}) {
        graphics.requestSafeGraphics(safe);
        for (const int rows : {0, 3, 100000})
            for (const bool frozen : {false, true}) {
                Shown s(rows, frozen ? 1 : -1);
                s.table.freezeFirstColumn = frozen;
                s.table.emptyText = L"Nothing to show";
                s.table.sortColumn = 2;
                s.table.setBounds(Rect{40, 30, 380, 250});
                s.table.selectRow(rows / 2);
                s.table.onWheel(MouseEvent{}, 1, 0);
                s.table.prepareFrame();
                Picture p(graphics);
                s.table.paint(p.canvas);
                const std::vector<u32> first(p.canvas.frame(), p.canvas.frame() + Picture::kW * Picture::kH);
                s.table.paint(p.canvas);
                p.canvas.end();
                expect(p.drawnWithin(40, 30, 420, 280) && p.canvas.clipFaults() == 0,
                       format(L"a list of %d rows draws in its own place", rows));
                expect(std::equal(first.begin(), first.end(), p.canvas.frame()),
                       format(L"and drawn twice it looks the same (%d rows)", rows));
            }
    }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"widgets_test",
                    {{L"line-editor", L"the text box that edits its own text", testLineEditor},
                     {L"queue", L"from the worker threads to the window", testQueue, nullptr, 60},
                     {L"selection", L"rows that come, go and move under the selection", testSelection},
                     {L"dragging", L"the edges of columns, dragged with the mouse", testDragging},
                     {L"columns", L"limits, clicks, headings that are moved", testColumns},
                     {L"layouts", L"saved columns, also damaged ones", testLayouts},
                     {L"changes", L"columns, rows and lists that go away meanwhile", testChanges},
                     {L"notices", L"tooltips and messages", testNotices},
                     {L"ink", L"what the readout draws, on a dark and on a light taskbar", testInk},
                     {L"drawn-list", L"a list, drawn", testDrawnList}});
}
