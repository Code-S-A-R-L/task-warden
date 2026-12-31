#include "ui/widget_menu.h"

#include <cmath>

#include "ui/canvas_context.h"
#include "ui/controls_words.h"

namespace ui {

namespace {
constexpr size_t kMaxLabel = 260;   // characters of an item given to Windows (names in menus come from other programs)

struct MenuDeleter {
    using pointer = HMENU;
    void operator()(HMENU h) const noexcept { DestroyMenu(h); }   // (and every submenu attached to it)
};
using MenuHandle = std::unique_ptr<HMENU, MenuDeleter>;

// An item's text in two parts: the label, and the key that does the same.
std::wstring_view labelOf(const MenuItem& it) {
    return std::wstring_view(it.text).substr(0, it.text.find(L'\t'));
}
std::wstring_view keysOf(const MenuItem& it) {
    const size_t tab = it.text.find(L'\t');
    return tab == std::wstring::npos ? std::wstring_view() : std::wstring_view(it.text).substr(tab + 1);
}

// Text as a native menu wants it: an ampersand would mark the letter after it as a shortcut unless
// it is doubled, and a second tab or a line break would tear the item apart.
void appendNative(std::wstring& out, std::wstring_view text) {
    for (const wchar_t ch : text.substr(0, kMaxLabel)) {
        if (ch == L'&') out += L'&';
        out += ch < 0x20 ? L' ' : ch;
    }
}

// The items of `parent` as a menu of Windows. `table` receives the items that can be chosen; an
// item's id is its place in it, counted from 1. Null when Windows could not make all of it: half a
// menu would hide choices without a word.
MenuHandle buildMenu(const MenuItem& parent, std::vector<const MenuItem*>& table) {
    MenuHandle menu(CreatePopupMenu());
    if (!menu) return nullptr;
    size_t count = parent.sub.size();
    // no trailing separator
    for (auto it = parent.sub.rbegin(); it != parent.sub.rend() && it->separator; ++it)
        --count;
    UINT at = 0;
    for (auto it = parent.sub.begin(); at < count; ++it, ++at) {
        MENUITEMINFOW mi{sizeof(mi)};
        if (it->separator) {
            mi.fMask = MIIM_FTYPE;
            mi.fType = MFT_SEPARATOR;
            if (!InsertMenuItemW(menu.get(), at, TRUE, &mi)) return nullptr;
            continue;
        }
        std::wstring text;
        appendNative(text, labelOf(*it));
        if (const std::wstring_view keys = keysOf(*it); !keys.empty()) {
            text += L'\t';
            appendNative(text, keys);
        }
        mi.fMask = MIIM_STRING | MIIM_STATE | MIIM_FTYPE | MIIM_ID;
        mi.fType = MFT_STRING | (it->radio ? MFT_RADIOCHECK : 0);
        mi.fState = (it->enabled ? MFS_ENABLED : MFS_DISABLED) | (it->checked ? MFS_CHECKED : 0) |
                    (it->isDefault ? MFS_DEFAULT : 0);
        mi.dwTypeData = text.data();
        MenuHandle sub;
        if (!it->sub.empty()) {
            sub = buildMenu(*it, table);
            if (!sub) return nullptr;
            mi.fMask |= MIIM_SUBMENU;
            mi.hSubMenu = sub.get();
        } else {
            table.push_back(&*it);
            mi.wID = (UINT)table.size();
        }
        if (!InsertMenuItemW(menu.get(), at, TRUE, &mi)) return nullptr;
        (void)sub.release();   // it belongs to this menu now
    }
    return menu;
}

// Null: Windows cannot give us this menu (or must not be asked), and we have to draw it.
MenuHandle nativeMenu(const RenderContext& graphics, const MenuItem& root, std::vector<const MenuItem*>& table) {
    return graphics.capabilities().nativeMenus ? buildMenu(root, table) : nullptr;
}

// ---------------------------------------------------------------- self-drawn menu
// Used when native popup menus are unavailable (safe graphics, or Windows is out of menu handles).
// Lives inside the window as an overlay: it cannot extend past the window edge, so long menus
// scroll instead. Keyboard: arrows, Home, End, the first letter of an item, Enter, Esc.
class MenuOverlay : public Widget, public Parts {
public:
    MenuOverlay(MenuItem items, Point at, bool alignRight)
        : root_(std::move(items)), anchor_(at), alignRight_(alignRight) {
        while (!root_.sub.empty() && root_.sub.back().separator)
            root_.sub.pop_back();
        levels_.push_back(Level(root_));
    }

    bool focusable() const override { return true; }
    bool tabStop() const override { return false; }
    bool transient() const override { return true; }
    Widget* hitTest(Point) override { return this; }

    // The window has another size or another scale: every open level finds its place again.
    void layout() override {
        for (size_t li = 0; li < levels_.size(); ++li)
            place(li);
    }

    void paint(Canvas& c) override {
        const Theme& t = c.theme();
        for (const Level& lv : levels_) {
            drawPopupBox(c, lv.rect, PopupLook{.radius = 6, .fill = t.raised, .border = t.border});
            c.pushClip(lv.rect.inset(1, kPad));
            float y = lv.rect.y + kPad - lv.scroll;
            for (size_t i = 0; i < lv.items.size(); ++i) {
                const MenuItem& it = *lv.items[i];
                const float h = heightOf(it);
                const Rect row{lv.rect.x + kPad, y, lv.rect.w - 2 * kPad, h};
                y += h;
                if (row.b() < lv.rect.y || row.y > lv.rect.b()) continue;
                paintItem(c, it, row, (int)i == lv.hot);
            }
            c.popClip();
        }
    }

    void onMouseMove(const MouseEvent& e) override {
        const int li = levelAt(e.pos);
        if (li < 0) return;
        Level& lv = levels_[(size_t)li];
        const int idx = itemAt(lv, e.pos);
        if (idx == lv.hot) return;
        lv.hot = idx;
        closeFrom((size_t)li + 1);
        openSub((size_t)li);
        invalidate();
    }

    bool onMouseDown(const MouseEvent& e) override {
        if (levelAt(e.pos) < 0) close();   // a click anywhere else dismisses the menu
        return true;
    }

    void onMouseUp(const MouseEvent& e) override {
        const int li = levelAt(e.pos);
        if (li < 0) return;
        const int idx = itemAt(levels_[(size_t)li], e.pos);
        if (idx >= 0) activate((size_t)li, idx);
    }
    void onCaptureLost() override {}

    bool onWheel(const MouseEvent& e, float, float dy) override {
        const int li = levelAt(e.pos);
        if (li < 0) return true;
        Level& lv = levels_[(size_t)li];
        const Window* w = window();
        const WheelSteps wheel = w ? w->wheel() : WheelSteps{};
        const float notch = wheel.byPage ? viewOf(lv) : wheel.lines * kRowH;
        lv.scroll = std::clamp(lv.scroll - dy * notch, 0.f, std::max(0.f, lv.content - viewOf(lv)));
        invalidate();
        return true;
    }

    bool onKey(const KeyEvent& e) override {
        if (e.mods.alt) return false;   // Alt+F4 and its like belong to Windows, menu or no menu
        Level& lv = levels_.back();
        switch (e.vk) {
            case VK_ESCAPE:
                if (levels_.size() > 1)
                    levels_.pop_back();
                else
                    close();
                invalidate();
                return true;
            case VK_F10: close(); return true;
            case VK_DOWN: step(lv, 1); return true;
            case VK_UP: step(lv, -1); return true;
            case VK_HOME:
                lv.hot = -1;
                step(lv, 1);
                return true;
            case VK_END:
                lv.hot = -1;
                step(lv, -1);
                return true;
            case VK_LEFT:
                if (levels_.size() > 1) levels_.pop_back();
                invalidate();
                return true;
            case VK_RIGHT:
                if (openSub(levels_.size() - 1)) step(levels_.back(), 1);
                return true;
            case VK_RETURN:
            case VK_SPACE:
                if (lv.hot >= 0 && !e.repeat) activate(levels_.size() - 1, lv.hot);
                return true;
            default:
                if ((e.vk >= 'A' && e.vk <= 'Z') || (e.vk >= '0' && e.vk <= '9')) stepToLetter(lv, (wchar_t)e.vk);
                return true;   // the menu is modal: swallow everything else
        }
    }

    // ---- for those who cannot see it. The widget is the first menu, with its items as its parts; an
    // item whose submenu is open has that as its one part, and that its items.
    Role role() const override { return Role::Menu; }
    void describe(PartInfo& out) const override {
        Widget::describe(out);
        if (out.name.empty()) out.name = words::kMenu;
        out.bounds = levels_[0].rect;
    }
    void act(PartAction what) override {
        if (what == PartAction::Close)
            close();
        else
            Widget::act(what);
    }
    Parts* parts() override { return this; }

    bool describePart(const Part& part, PartInfo& out) const override {
        if (part.kind == kLevel) {
            if (part.key == 0 || part.key >= levels_.size()) return false;
            const Level& up = levels_[(size_t)part.key - 1];
            out.role = Role::Menu;
            if (up.hot >= 0) out.name = labelOf(*up.items[(size_t)up.hot]);
            out.bounds = levels_[(size_t)part.key].rect;
            return true;
        }
        const Place at = placeOf(part);
        if (at.index < 0) return false;
        const Level& lv = levels_[at.level];
        const MenuItem& it = *lv.items[(size_t)at.index];
        out.bounds = Rect{lv.rect.x + kPad, rowTop(lv, at.index), lv.rect.w - 2 * kPad, heightOf(it)};
        out.onScreen = out.bounds.intersects(lv.rect);
        if (it.separator) {
            out.role = Role::Splitter;
            return true;
        }
        out.role = Role::MenuItem;
        out.name = labelOf(it);
        out.keys = keysOf(it);
        out.id = it.id;
        out.enabled = it.enabled;
        out.focusable = out.pressable = true;
        if (it.checked || it.radio) out.checked = it.checked;
        if (!it.sub.empty()) out.expanded = hasOpenSub(at);
        out.position = at.index + 1;
        out.count = (int)lv.items.size();
        return true;
    }
    int partCount(const Part& of) const override {
        if (of.whole()) return (int)levels_[0].items.size();
        if (of.kind == kLevel) return of.key < levels_.size() ? (int)levels_[(size_t)of.key].items.size() : 0;
        const Place at = placeOf(of);
        return at.index >= 0 && hasOpenSub(at) ? 1 : 0;
    }
    Part partAt(const Part& of, int index) const override {
        if (of.kind == kItem) return Part{kLevel, placeOf(of).level + 1};
        const size_t li = of.whole() ? 0 : (size_t)of.key;
        return li < levels_.size() && index >= 0 && index < (int)levels_[li].items.size() ? partOf(levels_[li], index)
                                                                                          : Part{};
    }
    int indexOfPart(const Part& part) const override {
        if (part.kind == kLevel) return part.key > 0 && part.key < levels_.size() ? 0 : -1;
        return placeOf(part).index;
    }
    Part partAround(const Part& part) const override {
        if (part.kind == kLevel) {
            const Level* up = part.key > 0 && part.key < levels_.size() ? &levels_[(size_t)part.key - 1] : nullptr;
            return up && up->hot >= 0 ? partOf(*up, up->hot) : Part{};
        }
        const size_t li = placeOf(part).level;
        return li > 0 ? Part{kLevel, li} : Part{};
    }
    Part partUnder(Point p) const override {
        const int li = levelAt(p);
        const int index = li >= 0 ? itemAt(levels_[(size_t)li], p) : -1;
        return index >= 0 ? partOf(levels_[(size_t)li], index) : Part{};
    }
    // (A submenu that has just opened has nothing highlighted yet: then it is the item it belongs to.)
    Part focusedPart() const override {
        for (size_t li = levels_.size(); li-- > 0;)
            if (levels_[li].hot >= 0) return partOf(levels_[li], levels_[li].hot);
        return {};
    }
    void actOn(const Part& part, PartAction what) override {
        const Place at = placeOf(part);
        if (at.index < 0) return;
        Level& lv = levels_[at.level];
        const MenuItem& it = *lv.items[(size_t)at.index];
        switch (what) {
            case PartAction::Press: activate(at.level, at.index); break;   // (may be the end of the menu)
            case PartAction::Expand:
                if (it.sub.empty() || !it.enabled) break;
                lv.hot = at.index;
                openSub(at.level);
                invalidate();
                break;
            case PartAction::Collapse:
                if (hasOpenSub(at)) closeFrom(at.level + 1);
                invalidate();
                break;
            case PartAction::Focus:
                closeFrom(at.level + 1);
                lv.hot = at.index;
                reveal(lv);
                invalidate();
                break;
            case PartAction::Reveal: break;   // (what has the highlight is in view)
            default: break;
        }
    }

private:
    // The kinds of its parts: an item, known by where it is kept (which does not change while the menu
    // is open), and an open submenu, known by its number.
    enum : int { kItem = 1, kLevel = 2 };
    struct Place {
        size_t level = 0;
        int index = -1;   // -1: there is no such item, or its menu has closed
    };
    // One open menu: the first, or the submenu of an item of the one before it.
    struct Level {
        explicit Level(const MenuItem& parent) {
            items.reserve(parent.sub.size());
            for (const MenuItem& it : parent.sub)
                items.push_back(&it);
        }
        std::vector<const MenuItem*> items;   // (they stay where they are for as long as the overlay lives)
        Rect rect;
        int hot = -1;
        float scroll = 0, content = 0;
    };
    static Part partOf(const Level& lv, int index) { return Part{kItem, (u64)(ULONG_PTR)lv.items[(size_t)index]}; }
    Place placeOf(const Part& part) const {
        for (size_t li = 0; li < levels_.size() && part.kind == kItem; ++li) {
            const std::vector<const MenuItem*>& items = levels_[li].items;
            const auto at = std::find_if(items.begin(), items.end(),
                                         [&](const MenuItem* it) { return (u64)(ULONG_PTR)it == part.key; });
            if (at != items.end()) return Place{li, (int)(at - items.begin())};
        }
        return {};
    }
    // Is it this item's submenu that is open beside its menu?
    bool hasOpenSub(const Place& at) const {
        return at.level + 1 < levels_.size() && levels_[at.level].hot == at.index;
    }

    // Measures, shared by placing the menu and drawing it (DIPs).
    static constexpr float kRowH = 26, kSepH = 9, kPad = 4;
    static constexpr float kLabelX = 26;     // from the edge of a row to its label: room for the check mark
    static constexpr float kRightPad = 22;   // from the label's area to the right edge: room for the submenu arrow
    static constexpr float kKeysGap = 24;    // between a label and its key
    static constexpr float kMinW = 160, kMargin = 4, kOverlap = 3;

    static float heightOf(const MenuItem& it) { return it.separator ? kSepH : kRowH; }
    static float viewOf(const Level& lv) { return lv.rect.h - 2 * kPad; }

    static void paintItem(Canvas& c, const MenuItem& it, const Rect& row, bool pointed) {
        const Theme& t = c.theme();
        if (it.separator) {
            c.hline(row.x + 6, row.r() - 6, row.cy(), t.hairline);
            return;
        }
        if (pointed && it.enabled) c.fillRound(row, 4, t.selection);
        const Color ink = it.enabled ? t.text : t.text3;
        if (it.checked) {
            if (it.radio)
                c.circle(Point{row.x + kLabelX / 2, row.cy()}, 3, ink);
            else
                c.glyph(icon::Accept, Rect{row.x + 4, row.y, 18, row.h}, ink, Font::IconSmall);
        }
        const Rect inner{row.x + kLabelX, row.y, row.w - kLabelX - kRightPad, row.h};
        c.text(labelOf(it), inner, ink, it.isDefault ? Font::BodyBold : Font::Body);
        if (const std::wstring_view keys = keysOf(it); !keys.empty())
            c.text(keys, inner, t.text2, Font::Small, Align::Right);
        if (!it.sub.empty()) c.glyph(icon::ChevronRight, Rect{row.r() - 20, row.y, 16, row.h}, ink, Font::IconTiny);
    }

    void close() {
        if (Window* w = window()) w->popOverlay(this);
    }
    void closeFrom(size_t li) {
        if (levels_.size() > li) levels_.erase(levels_.begin() + (ptrdiff_t)li, levels_.end());
    }

    // Size and position of a level: under the pointer, or beside the item it belongs to.
    void place(size_t li) {
        Window* w = window();
        if (!w) return;
        Canvas& c = w->canvas();
        Level& lv = levels_[li];
        float labelW = 0, keysW = 0;
        lv.content = 0;
        for (const MenuItem* it : lv.items) {
            lv.content += heightOf(*it);
            if (it->separator) continue;
            labelW = std::max(labelW, c.textWidth(labelOf(*it), it->isDefault ? Font::BodyBold : Font::Body));
            if (const std::wstring_view keys = keysOf(*it); !keys.empty())
                keysW = std::max(keysW, c.textWidth(keys, Font::Small) + kKeysGap);
        }
        const Rect client = bounds.inset(kMargin);
        const float width = std::min(client.w, std::max(kMinW, 2 * kPad + kLabelX + labelW + keysW + kRightPad + kPad));
        const float height = std::min(client.h, lv.content + 2 * kPad);
        float x = alignRight_ ? anchor_.x - width : anchor_.x, y = anchor_.y;
        if (li > 0) {   // beside the parent row, flipping to the left when there is no room
            const Level& up = levels_[li - 1];
            x = up.rect.r() - kOverlap;
            if (x + width > client.r()) x = up.rect.x - width + kOverlap;
            y = rowTop(up, up.hot) - kPad;
        }
        x = std::max(client.x, std::min(x, client.r() - width));
        y = std::max(client.y, std::min(y, client.b() - height));
        const float s = w->scale();
        lv.rect = Rect{std::floor(x * s + 0.5f) / s, std::floor(y * s + 0.5f) / s, width, height};
        lv.scroll = std::clamp(lv.scroll, 0.f, std::max(0.f, lv.content - viewOf(lv)));
    }

    static float rowTop(const Level& lv, int index) {
        float y = lv.rect.y + kPad - lv.scroll;
        for (int i = 0; i < index && i < (int)lv.items.size(); ++i)
            y += heightOf(*lv.items[(size_t)i]);
        return y;
    }

    // The innermost open level under a point, -1: none.
    int levelAt(Point p) const {
        for (int li = (int)levels_.size() - 1; li >= 0; --li)
            if (levels_[(size_t)li].rect.contains(p)) return li;
        return -1;
    }

    static int itemAt(const Level& lv, Point p) {
        float y = lv.rect.y + kPad - lv.scroll;
        for (size_t i = 0; i < lv.items.size(); ++i) {
            const float h = heightOf(*lv.items[i]);
            if (p.y >= y && p.y < y + h) return lv.items[i]->separator ? -1 : (int)i;
            y += h;
        }
        return -1;
    }

    // Moves the highlight to the next (dir 1) or previous (-1) item that can be chosen.
    void step(Level& lv, int dir) {
        const int n = (int)lv.items.size();
        int i = lv.hot >= 0 ? lv.hot : dir > 0 ? -1 : 0;
        for (int tries = 0; tries < n; ++tries) {
            i = (i + dir + n) % n;
            if (lv.items[(size_t)i]->separator || !lv.items[(size_t)i]->enabled) continue;
            lv.hot = i;
            reveal(lv);
            break;
        }
        invalidate();
    }

    // Highlights the next item that begins with this letter or digit.
    void stepToLetter(Level& lv, wchar_t letter) {
        const int n = (int)lv.items.size();
        for (int tries = 1; tries <= n; ++tries) {
            const int i = (std::max(lv.hot, -1) + tries + n) % n;
            const MenuItem& it = *lv.items[(size_t)i];
            const std::wstring_view label = labelOf(it);
            if (it.separator || !it.enabled || label.empty() || towupper(label[0]) != letter) continue;
            lv.hot = i;
            reveal(lv);
            invalidate();
            return;
        }
    }

    static void reveal(Level& lv) {
        if (lv.hot < 0) return;
        const float top = rowTop(lv, lv.hot) + lv.scroll - (lv.rect.y + kPad);   // offset within the content
        if (top < lv.scroll)
            lv.scroll = top;
        else if (top + kRowH > lv.scroll + viewOf(lv))
            lv.scroll = top + kRowH - viewOf(lv);
    }

    bool openSub(size_t li) {
        const Level& lv = levels_[li];
        if (lv.hot < 0) return false;
        const MenuItem& it = *lv.items[(size_t)lv.hot];
        if (it.sub.empty() || !it.enabled) return false;
        closeFrom(li + 1);
        levels_.push_back(Level(it));
        place(li + 1);
        return true;
    }

    void activate(size_t li, int index) {
        const MenuItem& it = *levels_[li].items[(size_t)index];
        if (!it.enabled || it.separator) return;
        if (!it.sub.empty()) {
            levels_[li].hot = index;
            openSub(li);
            invalidate();
            return;
        }
        const std::function<void()> action = it.action;   // copy: the menu is gone when the action runs
        close();
        if (action) action();
    }

    MenuItem root_;
    Point anchor_;
    bool alignRight_;
    std::vector<Level> levels_;
};

void showSelfDrawn(const MenuItem& root, Window& w, Point clientPos, bool alignRight) {
    w.hideTooltip();
    w.pushOverlay(std::make_unique<MenuOverlay>(root, clientPos, alignRight));
}
}   // namespace

// ================================================================ MenuItem
MenuItem& MenuItem::add(std::wstring t, std::function<void()> a) {
    MenuItem& m = sub.emplace_back();
    m.text = std::move(t);
    m.action = std::move(a);
    return m;
}

void MenuItem::sep() {
    if (sub.empty() || sub.back().separator) return;
    sub.emplace_back().separator = true;
}

// ================================================================ Menu
bool Menu::popupAtScreen(const RenderContext& graphics, HWND owner, POINT screen) {
    if (root.sub.empty() || !owner) return false;
    std::vector<const MenuItem*> table;
    MenuHandle menu = nativeMenu(graphics, root, table);
    if (!menu) return false;
    const HWND before = GetForegroundWindow();
    const UINT cmd = graphics.seam().trackMenu(menu.get(), TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_RIGHTALIGN, screen,
                                               owner, root, table);
    menu.reset();
    PostMessageW(owner, WM_NULL, 0, 0);
    // Only while we are still in front: a menu that was dismissed by a click on another window has
    // left that window in front, and there it stays.
    if (before && before != owner && GetForegroundWindow() == owner && IsWindow(before)) SetForegroundWindow(before);
    if (cmd >= 1 && cmd <= table.size()) fire(table[cmd - 1]->action);
    return true;
}

void Menu::popup(Window& w, Point clientPos, bool alignRight) {
    if (root.sub.empty()) return;
    Seam& seam = w.graphics().seam();
    std::vector<const MenuItem*> table;
    MenuHandle menu = nativeMenu(w.graphics(), root, table);
    if (!menu) {
        if (seam.opensDrawnMenu(root)) showSelfDrawn(root, w, clientPos, alignRight);
        return;
    }
    POINT pt{std::lround(clientPos.x * w.scale()), std::lround(clientPos.y * w.scale())};
    ClientToScreen(w.hwnd(), &pt);
    w.hideTooltip();
    const UINT cmd = seam.trackMenu(menu.get(), TPM_RIGHTBUTTON | (alignRight ? TPM_RIGHTALIGN : TPM_LEFTALIGN), pt,
                                    w.hwnd(), root, table);
    menu.reset();
    if (!w.hwnd()) return;   // the window was closed while its menu was open
    PostMessageW(w.hwnd(), WM_NULL, 0, 0);
    if (cmd >= 1 && cmd <= table.size()) fire(table[cmd - 1]->action);
    w.invalidate();
}

}   // namespace ui
