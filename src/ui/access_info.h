// What a widget says about itself to programs that read or work the window for somebody: a screen
// reader, speech input, a magnifier that follows the keyboard, a test. The window is drawn by
// ourselves, so Windows knows nothing of what is in it but what is said here.
//
// Plain data, asked for on the window's thread and only when such a program asks (ui/access.h hands
// it to UI Automation, the interface Windows has for this).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/base.h"

namespace ui {

class Widget;

// What kind of thing it is.
enum class Role : u8 {
    None,   // nothing to tell of: what lies in it counts as lying in what is around it
    Group,
    Button,
    CheckBox,
    Choices,   // a switch with several positions ...
    Choice,    // ... and one of them
    Tabs,
    Tab,
    List,   // things to choose from, each with a name
    ListItem,
    Table,
    Row,
    Cell,
    Header,       // the headings of a table ...
    HeaderItem,   // ... and one of them
    Edit,
    Text,
    Graph,
    Dialog,
    Menu,
    MenuItem,
    Splitter,
    ScrollBar,
    StatusBar,
};

// Something that a widget draws itself and that has no widget of its own: a row of a table, a tab, an
// item of a menu. The numbers mean something to that widget alone. They stay with the same thing for
// as long as it is there (a row's key, not its index: rows move). Part{} is the widget itself.
struct Part {
    int kind = 0;
    u64 key = 0;
    int sub = 0;
    bool whole() const { return kind == 0; }
    bool operator==(const Part&) const = default;
};
struct PartRef {
    const Widget* widget = nullptr;
    Part part;
};

struct PartInfo {
    Role role = Role::None;
    std::wstring name;     // what it is called: the first thing a person hears of it
    std::wstring id;       // for other programs: stays the same when the wording changes
    std::wstring help;     // more about it: mostly what its tooltip says
    std::wstring value;    // the text in a text box
    std::wstring keys;     // the keys that do the same
    std::wstring status;   // how it stands, where nothing below says so ("sorted, largest first")
    Rect bounds;           // in the window, DIPs
    bool enabled = true;
    bool onScreen = true;      // false: scrolled out of view
    bool focusable = false;    // the keyboard can be on it
    bool pressable = false;    // PartAction::Press does something
    bool revealable = false;   // PartAction::Reveal does: it lies in something that scrolls
    // Nothing: it is not something that can be ticked, selected, opened.
    std::optional<bool> checked, selected, expanded;
    int level = 0;                  // in a tree, from 1; 0: it is in none
    int position = 0, count = 0;    // the third of twelve; 0: not said
    int row = -1, column = -1;      // of a cell
    int rows = -1, columns = -1;    // of a table
    bool severalSelected = false;   // of a table: more than one row may be
};

enum class PartAction : u8 {
    Press,    // what a click does (a check box: the tick changes)
    Select,   // it alone
    AddToSelection,
    RemoveFromSelection,
    Expand,
    Collapse,
    Focus,    // the keyboard goes there; nothing else changes
    Reveal,   // scrolls it into view
    Close,    // (a dialog, a menu)
};

// What has changed, for those who listen (see Widget::accessChanged).
enum class AccessChange : u8 {
    Selection,   // which rows are selected, which tab is open
    Checked,
    Expanded,
    Rows,     // rows were added or have gone
    Opened,   // a dialog, a menu
    Closed,
};

// Implemented by widgets that draw several things themselves (see Part).
//
// They make a tree: a widget has rows, a row has cells. Its owner may change it between any two
// calls, so every one of these has an answer for a part that is not there any more.
class Parts {
public:
    // False: there is no such part (any more). `out.role` and what is asked for in every case (its
    // name, where it is) are to be filled in; the rest is as it stands above.
    virtual bool describePart(const Part& part, PartInfo& out) const = 0;
    virtual int partCount(const Part& of) const = 0;            // directly in this part, or in the widget
    virtual Part partAt(const Part& of, int index) const = 0;   // (0 <= index < partCount)
    virtual int indexOfPart(const Part& part) const = 0;        // among those beside it; -1: it is not there
    virtual Part partAround(const Part&) const { return {}; }   // what it lies in; Part{}: directly in the widget
    virtual Part partUnder(Point) const { return {}; }          // Part{}: the widget itself
    virtual Part focusedPart() const { return {}; }             // where in the widget the keyboard is
    virtual size_t selectedCount() const { return 0; }
    virtual std::vector<Part> selectedParts() const { return {}; }
    virtual void actOn(const Part& part, PartAction what) = 0;   // (one that is no longer there: nothing happens)
    // Of tables: a cell by where it stands, and the headings - of a cell its own, of the widget all.
    virtual Part cellAt(int /*row*/, int /*column*/) const { return {}; }
    virtual std::vector<PartRef> headingsOf(const Part&) const { return {}; }
    // Are they told of before the widgets that lie in this one, or after them?
    virtual bool partsFirst() const { return true; }

protected:
    ~Parts() = default;
};

// "Run new task  (Ctrl+N)" -> "Run new task": tooltips and hints put what is secondary into brackets,
// two blanks behind the rest, or on further lines. What is left can serve as a name.
std::wstring withoutAside(std::wstring_view hint);

}   // namespace ui
