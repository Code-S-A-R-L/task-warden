#include "ui/item_group.h"

namespace ui {

// ================================================================ the keyboard
int ItemGroup::selectedItem() const {
    const int n = itemCount();
    for (int i = 0; i < n; ++i) {
        Item it;
        describeItem(i, it);
        if (it.kind == Item::Kind::Stays && it.selected) return i;
    }
    return -1;
}

int ItemGroup::itemAtKeyboard() const {
    if (itemCount() == 0) return -1;
    const int at = keyboardAt_ ? itemOfKey(*keyboardAt_) : -1;
    return at >= 0 ? at : std::max(0, selectedItem());
}

void ItemGroup::setItemAtKeyboard(int index) {
    if (index < 0 || index >= itemCount()) return;
    keyboardAt_ = itemKey(index);
    revealItem(index);
    invalidate();
}

void ItemGroup::onFocus(bool focused) {
    if (!focused) keyboardAt_.reset();   // (the next time it begins with the one that is chosen then)
    invalidate();
}

bool ItemGroup::onKey(const KeyEvent& e) {
    const int n = itemCount(), at = itemAtKeyboard();
    if (at < 0 || e.mods.alt || e.mods.ctrl) return false;
    const Window* w = window();
    switch (e.vk) {
        case VK_LEFT:
        case VK_RIGHT:
            if (vertical()) return false;
            setItemAtKeyboard(std::clamp(at + (e.vk == VK_LEFT ? -1 : 1), 0, n - 1));
            return true;
        case VK_UP:
        case VK_DOWN:
            if (!vertical()) return false;
            setItemAtKeyboard(std::clamp(at + (e.vk == VK_UP ? -1 : 1), 0, n - 1));
            return true;
        case VK_HOME: setItemAtKeyboard(0); return true;
        case VK_END: setItemAtKeyboard(n - 1); return true;
        case VK_RETURN:
            if (w && w->hasOverlay()) return false;   // in a dialog it is the dialog that Enter answers
            [[fallthrough]];
        case VK_SPACE:
            if (!e.repeat) chooseItem(at);   // (last: it may be the end of this widget)
            return true;
        case VK_F10:
            if (!e.mods.shift) return false;
            [[fallthrough]];
        case VK_APPS: return openItemMenu(at);
        default: return false;
    }
}

FocusCue ItemGroup::focusCue() const {
    const int at = itemAtKeyboard();
    if (at < 0) return {};
    Item it;
    describeItem(at, it);
    return cueAround(it.bounds);
}

// ================================================================ for those who cannot see it
void ItemGroup::describe(PartInfo& out) const {
    Widget::describe(out);
    out.focusable = false;   // (it is one of its items that has the keyboard)
}

bool ItemGroup::describePart(const Part& part, PartInfo& out) const {
    const int i = indexOfPart(part);
    if (i < 0) return false;
    Item it;
    describeItem(i, it);
    out.role = itemRole(i);
    out.name = std::move(it.name);
    out.id = std::move(it.id);
    out.help = std::move(it.help);
    out.status = std::move(it.status);
    out.bounds = it.bounds;
    out.enabled = it.enabled && isEnabledInTree();
    out.onScreen = !it.bounds.empty() && it.bounds.intersects(bounds);
    out.focusable = focusable();
    out.position = i + 1;
    out.count = itemCount();
    if (it.kind == Item::Kind::Stays) out.selected = it.selected;
    out.pressable = it.kind == Item::Kind::Acts;
    return true;
}

Part ItemGroup::partAt(const Part& of, int index) const {
    return of.whole() && index >= 0 && index < itemCount() ? partOf(index) : Part{};
}

int ItemGroup::indexOfPart(const Part& part) const {
    return part.kind == kItem ? itemOfKey(part.key) : -1;
}

Part ItemGroup::partUnder(Point p) const {
    const int n = itemCount();
    for (int i = 0; i < n; ++i) {
        Item it;
        describeItem(i, it);
        if (it.bounds.contains(p)) return partOf(i);
    }
    return {};
}

Part ItemGroup::focusedPart() const {
    const int at = itemAtKeyboard();
    return at >= 0 ? partOf(at) : Part{};
}

std::vector<Part> ItemGroup::selectedParts() const {
    const int at = selectedItem();
    return at >= 0 ? std::vector<Part>{partOf(at)} : std::vector<Part>{};
}

void ItemGroup::actOn(const Part& part, PartAction what) {
    const int i = indexOfPart(part);
    if (i < 0) return;
    switch (what) {
        case PartAction::Focus:
            if (Window* w = window()) w->setFocus(this);
            setItemAtKeyboard(i);
            break;
        case PartAction::Reveal: revealItem(i); break;
        case PartAction::Press:
        case PartAction::Select:
        case PartAction::AddToSelection: chooseItem(i); break;
        default: break;   // (one of them is always chosen: none can be taken back)
    }
}

}   // namespace ui
