// The headings of a table as the keyboard and a screen reader find them: a stop of its own behind the
// rows, where the arrow keys go from heading to heading, Space or Enter sorts by one and the menu key
// opens its menu. Part of ui/table.h.
//
// It draws nothing, and the mouse does not find it: the table draws its headings itself and knows
// where on them the pointer is.
#pragma once

#include "ui/table.h"

namespace ui {

class TableHeader : public ItemGroup {
public:
    explicit TableHeader(Table& table) : table_(table) {}

    // ItemGroup: one item for each column that is shown, in the order in which they stand
    int itemCount() const override { return (int)table_.cols_.size(); }
    void describeItem(int index, Item& out) const override;
    void chooseItem(int index) override { table_.sortByColumn(table_.columnAt(index).id); }
    Role itemRole(int) const override { return Role::HeaderItem; }
    bool openItemMenu(int index) override;
    void revealItem(int index) override { table_.revealColumn(index); }
    u64 itemKey(int index) const override { return (u64)(u32)table_.columnAt(index).id; }
    int itemOfKey(u64 key) const override { return table_.placeOf((int)(u32)key); }

    // Widget
    void paint(Canvas&) override {}
    Widget* hitTest(Point) override { return nullptr; }
    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return table_.model() && ItemGroup::focusable(); }
    Role role() const override { return Role::Header; }
    void describe(PartInfo& out) const override;

private:
    Table& table_;
};

}   // namespace ui
