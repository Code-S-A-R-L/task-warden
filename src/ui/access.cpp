#include "ui/access.h"

#include "core/product_names.h"
#include "ui/access_element.h"

using Microsoft::WRL::ComPtr;

namespace ui {

namespace {
// Names and texts quote what comes from other programs, which can be of any length.
constexpr size_t kMostText = 4096;
void bound(std::wstring& s) {
    if (s.size() > kMostText) s.resize(kMostText);
}

// What is kept until it can be told. More than this at once is no news but noise: a screen reader reads
// one thing after the other.
constexpr size_t kMostChanges = 32, kMostNotices = 8;

// Is anything said about this widget itself?
bool isTold(const Widget& w) {
    return w.visible && !w.bounds.empty() && w.role() != Role::None;
}

void collectTold(const Widget& in, std::vector<Widget*>& out) {
    for (const auto& child : in.children()) {
        if (!child->visible || child->bounds.empty()) continue;
        if (child->role() == Role::None)
            collectTold(*child, out);
        else
            out.push_back(child.get());
    }
}

// The nearest thing around this widget that something is said about; null: the window.
Widget* toldAround(const Widget& w) {
    Widget* at = w.parent();
    while (at && at->role() == Role::None)
        at = at->parent();
    return at;
}

// Of a tick, or of something that opens: the property that changed, and what it was and is now.
void tellTurned(IRawElementProviderSimple* e, PROPERTYID property, int was, int is) {
    VARIANT before, after;
    VariantInit(&before);
    VariantInit(&after);
    before.vt = after.vt = VT_I4;
    before.lVal = was;
    after.lVal = is;
    UiaRaiseAutomationPropertyChangedEvent(e, property, before, after);
}
}   // namespace

// ================================================================ life
bool Accessibility::available() {
    // (oleaut32: what is told is told in its strings and arrays.)
    return tw::haveDll(L"uiautomationcore.dll") && tw::haveDll(L"oleaut32.dll");
}

bool Accessibility::isAskedFor(LPARAM what) {
    return static_cast<long>(what) == static_cast<long>(UiaRootObjectId);
}

Accessibility::Accessibility(Window& window)
    : window_(window), link_(std::make_shared<AccessLink>(*this, window.hwnd())) {}

Accessibility::~Accessibility() {
    windowGone();
}

LRESULT Accessibility::answer(WPARAM wp, LPARAM lp) {
    if (gone_) return 0;
    const ComPtr<AccessElement> top = AccessElement::make(link_, AccessTarget{});
    return UiaReturnRawElementProvider(window_.hwnd(), wp, lp, top->simple());
}

// The window is being destroyed. Whoever still holds something of it is cut off, so that nobody waits
// for answers that will not come.
void Accessibility::windowGone() noexcept {
    if (gone_) return;
    gone_ = true;
    link_->cut();
    numbers_.clear();
    widgets_.clear();
    changes_.clear();
    notices_.clear();
    try {
        for (AccessElement* e : link_->hold(nullptr)) {
            UiaDisconnectProvider(e->simple());
            e->Release();
        }
    } catch (const std::bad_alloc&) {
        // They stay connected, and hear that what they stand for is not there.
    }
    // (how Windows wants to be told that this was all)
    if (window_.hwnd()) UiaReturnRawElementProvider(window_.hwnd(), 0, 0, nullptr);
}

// ================================================================ widgets and their numbers
u32 Accessibility::numberOf(const Widget* w) {
    if (!w) return 0;
    if (const auto known = numbers_.find(w); known != numbers_.end()) return known->second;
    const u32 number = lastNumber_ + 1;
    // (Elements have to be able to change what they stand for. Widgets are handed about here as what
    // can be read, because most of what is done with them is reading.)
    widgets_.emplace(number, const_cast<Widget*>(w));
    try {
        numbers_.emplace(w, number);
    } catch (const std::bad_alloc&) {
        widgets_.erase(number);
        throw;
    }
    lastNumber_ = number;
    return number;
}

Widget* Accessibility::find(u32 number) const {
    const auto at = widgets_.find(number);
    return at == widgets_.end() ? nullptr : at->second;
}

// Called for every widget that goes, whoever listens: quick when nobody has been told of it.
void Accessibility::widgetGone(const Widget* w) noexcept {
    if (gone_ || numbers_.empty()) return;
    for (auto at = numbers_.begin(); at != numbers_.end();) {
        if (!at->first->isInside(w)) {
            ++at;
            continue;
        }
        const u32 number = at->second;
        widgets_.erase(number);
        at = numbers_.erase(at);
        if (toldKeyboardAt_ && toldKeyboardAt_->widget == number) toldKeyboardAt_.reset();
        try {
            goneNumbers_.push_back(number);   // (let go in tellChanges: not in the middle of a tree that is changing)
        } catch (const std::bad_alloc&) {
            // Its elements stay connected until their holders let go. They find nothing any more.
        }
    }
}

void Accessibility::disconnectGone() {
    if (goneNumbers_.empty()) return;
    const std::vector<u32> gone = std::exchange(goneNumbers_, {});
    for (AccessElement* e : link_->hold(&gone)) {
        UiaDisconnectProvider(e->simple());
        e->Release();
    }
}

// ================================================================ how things lie in each other
std::vector<Widget*> Accessibility::toldIn(const Widget* w) const {
    std::vector<Widget*> all;
    if (w) {
        collectTold(*w, all);
        return all;
    }
    const auto add = [&](Widget* top) {
        if (!top || !top->visible) return;
        if (top->role() == Role::None)
            collectTold(*top, all);
        else
            all.push_back(top);
    };
    add(window_.root_.get());
    for (const Window::Overlay& o : window_.overlays_)
        add(o.widget.get());
    return all;
}

Accessibility::Found Accessibility::childOf(Widget& w, const Part& part, bool last) {
    const Parts* const parts = w.parts();
    const int n = parts ? parts->partCount(part) : 0;
    const auto ofParts = [&]() -> Found {
        if (n <= 0) return std::nullopt;
        return target(&w, parts->partAt(part, last ? n - 1 : 0));
    };
    if (!part.whole()) return ofParts();
    // In the widget itself lie its parts and the widgets in it, the ones before the others.
    const std::vector<Widget*> widgets = toldIn(&w);
    const bool partsNearer = parts && parts->partsFirst() != last;
    if (n > 0 && (partsNearer || widgets.empty())) return ofParts();
    if (widgets.empty()) return std::nullopt;
    return target(last ? widgets.back() : widgets.front());
}

// The part behind this one (step 1), or before it (-1).
Accessibility::Found Accessibility::beside(Widget& w, const Part& part, int step) {
    const Parts* const parts = w.parts();
    const int at = parts ? parts->indexOfPart(part) : -1;
    if (at < 0) return std::nullopt;
    const Part around = parts->partAround(part);
    const int to = at + step;
    if (to >= 0 && to < parts->partCount(around)) return target(&w, parts->partAt(around, to));
    if (!around.whole() || (step > 0) != parts->partsFirst()) return std::nullopt;
    const std::vector<Widget*> widgets = toldIn(&w);
    if (widgets.empty()) return std::nullopt;
    return target(step > 0 ? widgets.front() : widgets.back());
}

Accessibility::Found Accessibility::besideWidget(Widget& w, int step) {
    Widget* const around = toldAround(w);
    const std::vector<Widget*> all = toldIn(around);
    const auto at = std::find(all.begin(), all.end(), &w);
    if (at == all.end()) return std::nullopt;
    const ptrdiff_t to = (at - all.begin()) + step;
    if (to >= 0 && to < (ptrdiff_t)all.size()) return target(all[(size_t)to]);
    const Parts* const parts = around ? around->parts() : nullptr;
    if (!parts || (step > 0) == parts->partsFirst()) return std::nullopt;
    const int n = parts->partCount(Part{});
    if (n <= 0) return std::nullopt;
    return target(around, parts->partAt(Part{}, step > 0 ? 0 : n - 1));
}

Accessibility::Found Accessibility::go(const AccessTarget& from, Way way) {
    if (from.isWindow()) {
        if (way != Way::First && way != Way::Last) return std::nullopt;   // (what is around it is Windows' to say)
        const std::vector<Widget*> all = toldIn(nullptr);
        if (all.empty()) return std::nullopt;
        return target(way == Way::First ? all.front() : all.back());
    }
    Widget* const w = find(from.widget);
    if (!w) return std::nullopt;
    switch (way) {
        case Way::First: return childOf(*w, from.part, false);
        case Way::Last: return childOf(*w, from.part, true);
        case Way::Parent:
            if (!from.part.whole()) return target(w, w->parts() ? w->parts()->partAround(from.part) : Part{});
            return target(toldAround(*w));   // (none: the window)
        case Way::Next:
        case Way::Previous: {
            const int step = way == Way::Next ? 1 : -1;
            return from.part.whole() ? besideWidget(*w, step) : beside(*w, from.part, step);
        }
    }
    return std::nullopt;
}

// The innermost thing at this point.
Accessibility::Found Accessibility::hit(Widget& w, Point p) {
    if (!w.visible || !w.bounds.contains(p)) return std::nullopt;
    const auto& children = w.children();
    for (auto at = children.rbegin(); at != children.rend(); ++at)
        if (Found inner = hit(**at, p)) return inner;
    if (w.role() == Role::None) return std::nullopt;
    return target(&w, w.parts() ? w.parts()->partUnder(p) : Part{});
}

Accessibility::Found Accessibility::under(double screenX, double screenY) {
    POINT pt{std::lround(screenX), std::lround(screenY)};
    Widget* const top = window_.topTarget();
    if (!top || !ScreenToClient(window_.hwnd(), &pt)) return std::nullopt;
    return hit(*top, Point{(float)pt.x / window_.scale(), (float)pt.y / window_.scale()});
}

// ================================================================ the keyboard
bool Accessibility::windowHasKeyboard() const {
    const HWND has = GetFocus();
    return has && (has == window_.hwnd() || (window_.focus_ && window_.focus_->nativeControl() == has));
}

Accessibility::Found Accessibility::keyboardAt() {
    Widget* w = window_.focus_;
    if (!w || !window_.inReach(w)) w = window_.topOverlay();
    if (!w) return std::nullopt;
    if (isTold(*w)) return target(w, w->parts() ? w->parts()->focusedPart() : Part{});
    Widget* const around = toldAround(*w);
    if (!around) return std::nullopt;
    return target(around);
}

Accessibility::Found Accessibility::standsFor(HWND control) {
    // (Only text boxes have controls of Windows, and each of them is a widget.)
    const Widget* const w = dynamic_cast<const Widget*>(window_.edits_.hostOf(control));
    if (!w || !isTold(*w)) return std::nullopt;
    return target(w);
}

// ================================================================ what there is to say about one of them
HRESULT Accessibility::state(const AccessTarget& t, AccessState& out) {
    if (t.isWindow()) {
        out.native = window_.hwnd();
        return S_OK;
    }
    Widget* const w = find(t.widget);
    if (!w) return (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
    PartInfo& info = out.info;
    info.role = w->role();
    if (t.part.whole()) {
        w->describe(info);
        out.native = w->nativeControl();
    } else if (!w->parts() || !w->parts()->describePart(t.part, info)) {
        return (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
    }
    // Under a dialog nothing can be done, as in a window of Windows that has a dialog in front of it.
    if (!w->isInside(window_.topTarget())) info.enabled = false;
    info.onScreen = info.onScreen && w->isVisibleInTree() && info.bounds.intersects(window_.clientRect());
    for (std::wstring* s : {&info.name, &info.id, &info.help, &info.value, &info.keys, &info.status})
        bound(*s);
    out.hasKeyboard = windowHasKeyboard() && keyboardAt() == t;

    POINT corner{0, 0};
    ClientToScreen(window_.hwnd(), &corner);
    const double scale = window_.scale();
    out.left = corner.x + info.bounds.x * scale;
    out.top = corner.y + info.bounds.y * scale;
    out.width = info.bounds.w * scale;
    out.height = info.bounds.h * scale;
    return S_OK;
}

Accessibility::Found Accessibility::cellAt(const AccessTarget& table, int row, int column) {
    Widget* const w = find(table.widget);
    const Part cell = w && w->parts() ? w->parts()->cellAt(row, column) : Part{};
    if (cell.whole()) return std::nullopt;
    return target(w, cell);
}

std::vector<AccessTarget> Accessibility::selected(const AccessTarget& of) {
    std::vector<AccessTarget> all;
    Widget* const w = find(of.widget);
    if (!w || !w->parts()) return all;
    for (const Part& part : w->parts()->selectedParts())
        all.push_back(target(w, part));
    return all;
}

std::vector<AccessTarget> Accessibility::headingsOf(const AccessTarget& t) {
    std::vector<AccessTarget> all;
    Widget* const w = find(t.widget);
    if (!w || !w->parts()) return all;
    for (const PartRef& r : w->parts()->headingsOf(t.part))
        all.push_back(target(r.widget, r.part));
    return all;
}

// ================================================================ doing something
HRESULT Accessibility::act(const AccessTarget& t, PartAction what) {
    AccessState now;
    if (const HRESULT hr = state(t, now); FAILED(hr)) return hr;
    if (!now.info.enabled) return (HRESULT)UIA_E_ELEMENTNOTENABLED;
    // A press can open a menu or a dialog of Windows, which returns when it is closed. Whoever pressed is
    // not to wait for that - it may be the one who is going to close it. So a press is made from the
    // message loop, a moment later. (A tick changes at once: whoever set it looks at it next.)
    const bool later = (what == PartAction::Press && now.info.role != Role::CheckBox) || what == PartAction::Close;
    if (later && Window::mainWindow() == &window_) {
        // (By number: what is pressed can have gone by then.)
        const bool posted = Window::postMain([link = link_, t, what] {
            if (Accessibility* a = link->owner()) a->perform(t, what);
        });
        if (posted) return S_OK;
    }
    perform(t, what);
    return S_OK;
}

void Accessibility::perform(const AccessTarget& t, PartAction what) {
    Widget* const w = find(t.widget);
    if (!w || !w->isEnabledInTree() || !w->isInside(window_.topTarget())) return;
    // (The last thing done here: it may be the end of the widget.)
    if (t.part.whole())
        w->act(what);
    else if (Parts* const parts = w->parts())
        parts->actOn(t.part, what);
}

HRESULT Accessibility::setValue(const AccessTarget& t, const std::wstring& text) {
    AccessState now;
    if (const HRESULT hr = state(t, now); FAILED(hr)) return hr;
    if (now.info.role != Role::Edit) return (HRESULT)UIA_E_NOTSUPPORTED;
    if (!now.info.enabled) return (HRESULT)UIA_E_ELEMENTNOTENABLED;
    find(t.widget)->setValue(text);
    return S_OK;
}

// ================================================================ telling
void Accessibility::changed(const Widget& w, const Part& part, AccessChange what) noexcept {
    if (gone_ || w.role() == Role::None || changes_.size() >= kMostChanges || !UiaClientsAreListening()) return;
    try {
        // (Of what has closed there will be nothing left to tell of: the window is what tells it.)
        const Change c{what == AccessChange::Closed ? AccessTarget{} : target(&w, part), what, w.role()};
        if (std::find(changes_.begin(), changes_.end(), c) == changes_.end()) changes_.push_back(c);
    } catch (const std::bad_alloc&) {
        // This one is not told. It has happened all the same, and whoever asks sees it.
    }
}

void Accessibility::announce(const std::wstring& text, bool error) noexcept {
    if (gone_ || text.empty() || notices_.size() >= kMostNotices || !UiaClientsAreListening()) return;
    try {
        notices_.push_back(Notice{text, error});
        bound(notices_.back().text);
    } catch (const std::bad_alloc&) {
        // (It is on the screen, and is not heard.)
    }
}

// Runs after every message, for as long as there has been anybody who asked. While something is told,
// UI Automation asks back, also by way of further messages: those are answered and tell nothing.
void Accessibility::tellChanges() noexcept {
    if (gone_ || telling_) return;
    telling_ = true;
    const tw::ScopeExit done{[this] {
        telling_ = false;
    }};
    try {
        disconnectGone();
        const std::vector<Change> changes = std::exchange(changes_, {});
        const std::vector<Notice> notices = std::exchange(notices_, {});
        for (const Change& c : changes)
            tellChange(c);
        tellKeyboard();
        for (const Notice& n : notices)
            tellNotice(n);
    } catch (const std::bad_alloc&) {
        // What was not told is lost, and what comes next is told again.
    }
}

void Accessibility::tellChange(const Change& c) {
    const ComPtr<AccessElement> e = AccessElement::make(link_, c.target);
    IRawElementProviderSimple* const it = e->simple();
    AccessState now;
    if (FAILED(state(c.target, now))) return;   // (it has gone since)
    switch (c.what) {
        case AccessChange::Selection: {
            const std::vector<AccessTarget> all =
                find(c.target.widget)->parts()->selectedCount() == 1 ? selected(c.target) : std::vector<AccessTarget>{};
            if (all.size() == 1)
                UiaRaiseAutomationEvent(AccessElement::make(link_, all[0])->simple(),
                                        UIA_SelectionItem_ElementSelectedEventId);
            else
                UiaRaiseAutomationEvent(it, UIA_Selection_InvalidatedEventId);
            break;
        }
        case AccessChange::Checked:
            if (now.info.checked)
                tellTurned(it, UIA_ToggleToggleStatePropertyId, *now.info.checked ? ToggleState_Off : ToggleState_On,
                           *now.info.checked ? ToggleState_On : ToggleState_Off);
            break;
        case AccessChange::Expanded:
            if (now.info.expanded)
                tellTurned(it, UIA_ExpandCollapseExpandCollapseStatePropertyId,
                           *now.info.expanded ? ExpandCollapseState_Collapsed : ExpandCollapseState_Expanded,
                           *now.info.expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed);
            break;
        case AccessChange::Rows:
            UiaRaiseStructureChangedEvent(it, StructureChangeType_ChildrenInvalidated, nullptr, 0);
            break;
        case AccessChange::Opened:
            UiaRaiseAutomationEvent(it, c.role == Role::Menu ? UIA_MenuOpenedEventId : UIA_Window_WindowOpenedEventId);
            break;
        case AccessChange::Closed:
            UiaRaiseAutomationEvent(it, c.role == Role::Menu ? UIA_MenuClosedEventId : UIA_Window_WindowClosedEventId);
            UiaRaiseStructureChangedEvent(it, StructureChangeType_ChildrenInvalidated, nullptr, 0);
            break;
    }
}

// The keyboard has gone somewhere else, in a list from row to row for example: this is what a screen
// reader reads from, and what a magnifier follows.
void Accessibility::tellKeyboard() {
    const Found now = windowHasKeyboard() ? keyboardAt() : std::nullopt;
    if (now == toldKeyboardAt_) return;
    toldKeyboardAt_ = now;
    if (!now || !UiaClientsAreListening()) return;
    // (Windows tells that of its own controls)
    if (const Widget* w = find(now->widget); w && w->nativeControl()) return;
    UiaRaiseAutomationEvent(AccessElement::make(link_, *now)->simple(), UIA_AutomationFocusChangedEventId);
}

void Accessibility::tellNotice(const Notice& n) {
    const BSTR text = SysAllocStringLen(n.text.data(), (UINT)n.text.size());
    const BSTR kind = SysAllocString(n.error ? L"" TW_PRODUCT_ID L".problem" : L"" TW_PRODUCT_ID L".message");
    const tw::ScopeExit release{[&] {
        SysFreeString(text);
        SysFreeString(kind);
    }};
    if (!text || !kind) return;
    // What went wrong is not to be drowned by what is being read out at the moment.
    UiaRaiseNotificationEvent(AccessElement::make(link_, AccessTarget{})->simple(),
                              n.error ? NotificationKind_ActionAborted : NotificationKind_ActionCompleted,
                              n.error ? NotificationProcessing_ImportantAll : NotificationProcessing_All, text, kind);
}

}   // namespace ui
