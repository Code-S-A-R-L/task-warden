// A widget that shows several things of one kind and draws them itself: the tabs of a tab bar, the
// positions of a switch, the headings of a table. What they have in common is here: Tab stops at the
// group once, the arrow keys go from one to the next, Space or Enter chooses the one the outline is
// around - and a screen reader is told of every one of them.
#pragma once

#include "ui/widget.h"

namespace ui {

class ItemGroup : public Widget, public Parts {
public:
    struct Item {
        std::wstring name;
        std::wstring id;   // as Widget::scriptId, for this item
        std::wstring help, status;
        Rect bounds;
        bool enabled = true;
        // What choosing it means. Stays: it is the one that is open or holds from then on, and
        // `selected` says whether that is this one. Acts: it does something, as a button does.
        // Shows: nothing, it is there to be read (and to have a menu).
        enum class Kind : u8 { Stays, Acts, Shows } kind = Kind::Stays;
        bool selected = false;
    };
    virtual int itemCount() const = 0;
    virtual void describeItem(int index, Item& out) const = 0;   // (0 <= index < itemCount)
    virtual void chooseItem(int index) = 0;                      // does what a click on it does
    virtual Role itemRole(int index) const = 0;
    // Opens the menu of one of them (the menu key, Shift+F10). False: it has none.
    virtual bool openItemMenu(int /*index*/) { return false; }
    virtual void revealItem(int /*index*/) {}         // brings it into view, where not all of them are
    virtual bool vertical() const { return false; }   // they stand below each other: arrow keys up and down
    // Items that can change places have a number that goes with them. (It is not to change while they
    // are shown: the keyboard, and other programs, stay with the item of that number.)
    virtual u64 itemKey(int index) const { return (u64)index; }
    virtual int itemOfKey(u64 key) const { return key < (u64)itemCount() ? (int)key : -1; }

    // The one the arrow keys have come to. It is the one that is chosen when the keyboard gets here. -1:
    // there are no items.
    int itemAtKeyboard() const;
    void setItemAtKeyboard(int index);

    // Widget
    bool focusable() const override { return itemCount() > 0; }
    bool focusOnClick() const override { return false; }
    void onFocus(bool focused) override;
    bool onKey(const KeyEvent& e) override;
    FocusCue focusCue() const override;
    void describe(PartInfo& out) const override;
    Parts* parts() override { return this; }

    // Parts
    bool describePart(const Part& part, PartInfo& out) const override;
    int partCount(const Part& of) const override { return of.whole() ? itemCount() : 0; }
    Part partAt(const Part& of, int index) const override;
    int indexOfPart(const Part& part) const override;
    Part partUnder(Point p) const override;
    Part focusedPart() const override;
    size_t selectedCount() const override { return selectedParts().size(); }
    std::vector<Part> selectedParts() const override;
    void actOn(const Part& part, PartAction what) override;

protected:
    // The outline around one of them, for the space it has (inside `bounds` of the item).
    virtual FocusCue cueAround(const Rect& item) const { return FocusCue{item}; }

private:
    static constexpr int kItem = 1;   // the kind of part they are
    Part partOf(int index) const { return Part{kItem, itemKey(index), 0}; }
    int selectedItem() const;

    std::optional<u64> keyboardAt_;   // the number of that item; nothing: the arrow keys have not been used yet
};

}   // namespace ui
