// Tests for what Task Warden tells a screen reader (src/ui/access*.cpp). A copy of the program is
// started and looked at through UI Automation, the way a screen reader or a tool for speech input
// looks at it: from outside, and with nothing but what the interface offers.
//
// The copy runs in a sandbox and under a name of the test's own, so it touches no settings and finds no
// other copy. It opens a window without taking the keyboard: nobody's typing goes there. The one
// process that anything is done to is one the test has started itself, a copy of this program under a
// name that nothing else has, which stands still from its first instruction on.
//
// What cannot be tried this way: where the keyboard is. Windows only gives it to the window in front,
// and that is not this one. (The program says so itself: no focus event while another window has it.)
#include "harness.h"

#include "core/hardening.h"
#include "core/machine_com.h"
#include "core/product_names.h"

#include <uiautomation.h>
#include <wrl/client.h>

using namespace tests;
using Microsoft::WRL::ComPtr;

#ifndef TW_TEST_GUI_PROGRAM
#define TW_TEST_GUI_PROGRAM ""   // (compiled by itself, to look for errors)
#endif

namespace {

using Element = ComPtr<IUIAutomationElement>;

constexpr wchar_t kWindowClass[] = L"" TW_PRODUCT_ID L"Window";
constexpr DWORD kConnectMs = 5000, kAnswerMs = 20000;   // of UI Automation, for one question
constexpr int kMostElements = 4000;                     // looked at in one search

// ---------------------------------------------------------------- the client
struct Text {   // a string that COM has allocated
    ~Text() { SysFreeString(s); }
    std::wstring str() const { return s ? std::wstring(s, SysStringLen(s)) : std::wstring(); }
    BSTR s = nullptr;
};

IUIAutomation& automation() {
    static ComPtr<IUIAutomation> client = [] {
        ComPtr<IUIAutomation2> made;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&made))) ||
            !made)
            abandon(L"UI Automation cannot be had here");
        made->put_ConnectionTimeout(kConnectMs);
        made->put_TransactionTimeout(kAnswerMs);
        ComPtr<IUIAutomation> as;
        made.As(&as);
        return as;
    }();
    return *client.Get();
}

std::wstring nameOf(const Element& e) {
    Text t;
    if (e) e->get_CurrentName(&t.s);
    return t.str();
}
std::wstring idOf(const Element& e) {
    Text t;
    if (e) e->get_CurrentAutomationId(&t.s);
    return t.str();
}
std::wstring frameworkOf(const Element& e) {
    Text t;
    if (e) e->get_CurrentFrameworkId(&t.s);
    return t.str();
}
CONTROLTYPEID typeOf(const Element& e) {
    CONTROLTYPEID type = 0;
    if (e) e->get_CurrentControlType(&type);
    return type;
}
long numberOf(const Element& e, PROPERTYID property) {
    VARIANT v;
    VariantInit(&v);
    const long n = e && SUCCEEDED(e->GetCurrentPropertyValue(property, &v)) && v.vt == VT_I4 ? v.lVal : 0;
    VariantClear(&v);
    return n;
}

template <class Pattern>
ComPtr<Pattern> patternOf(const Element& e, PATTERNID id) {
    ComPtr<Pattern> p;
    if (e) e->GetCurrentPatternAs(id, IID_PPV_ARGS(&p));
    return p;
}

// What is looked for: a kind of thing, and what it is called for people or for programs (empty: whatever).
struct Wanted {
    CONTROLTYPEID type = 0;
    std::wstring name, id;
};
Element find(const Element& in, const Wanted& w, TreeScope scope = TreeScope_Descendants) {
    if (!in) return nullptr;
    ComPtr<IUIAutomationCondition> all;
    automation().CreateTrueCondition(&all);
    const auto narrow = [&](PROPERTYID property, const std::wstring* text, long number) {
        VARIANT v;
        VariantInit(&v);
        if (text) {
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(text->c_str());
        } else {
            v.vt = VT_I4;
            v.lVal = number;
        }
        ComPtr<IUIAutomationCondition> one, both;
        automation().CreatePropertyCondition(property, v, &one);
        VariantClear(&v);
        automation().CreateAndCondition(all.Get(), one.Get(), &both);
        all = both;
    };
    if (w.type) narrow(UIA_ControlTypePropertyId, nullptr, w.type);
    if (!w.name.empty()) narrow(UIA_NamePropertyId, &w.name, 0);
    if (!w.id.empty()) narrow(UIA_AutomationIdPropertyId, &w.id, 0);
    Element found;
    in->FindFirst(scope, all.Get(), &found);
    return found;
}
std::vector<Element> findAll(const Element& in, CONTROLTYPEID type, TreeScope scope) {
    std::vector<Element> all;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = type;
    ComPtr<IUIAutomationCondition> condition;
    ComPtr<IUIAutomationElementArray> found;
    int n = 0;
    automation().CreatePropertyCondition(UIA_ControlTypePropertyId, v, &condition);
    if (!in || FAILED(in->FindAll(scope, condition.Get(), &found)) || !found) return all;
    found->get_Length(&n);
    for (int i = 0; i < std::min(n, kMostElements); ++i) {
        Element e;
        if (SUCCEEDED(found->GetElement(i, &e)) && e) all.push_back(e);
    }
    return all;
}
// How many things UI Automation finds under this one.
int countUnder(const Element& in) {
    ComPtr<IUIAutomationCondition> any;
    ComPtr<IUIAutomationElementArray> found;
    int n = 0;
    automation().CreateTrueCondition(&any);
    if (in && any && SUCCEEDED(in->FindAll(TreeScope_Descendants, any.Get(), &found)) && found) found->get_Length(&n);
    return n;
}
// Is there something under this one that the program itself tells of (and not Windows on its behalf)?
bool ownThingIn(const Element& in) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(L"" TW_PRODUCT_ID);   // (what its elements give as their framework)
    ComPtr<IUIAutomationCondition> ours;
    Element found;
    automation().CreatePropertyCondition(UIA_FrameworkIdPropertyId, v, &ours);
    VariantClear(&v);
    return in && ours && SUCCEEDED(in->FindFirst(TreeScope_Descendants, ours.Get(), &found)) && found;
}
// The same for something that is about to appear.
Element await(const Element& in, const Wanted& w, DWORD ms = 20000) {
    Element found;
    eventually([&] { return (found = find(in, w)) != nullptr; }, ms);
    return found;
}

// By the name that stays when the wording changes; where it has none yet, by its caption.
Element findControl(const Element& in, CONTROLTYPEID type, const std::wstring& id, const std::wstring& caption) {
    Element e = find(in, Wanted{type, L"", id});
    if (!e && !caption.empty()) {
        e = find(in, Wanted{type, caption, L""});
        if (e) note(L"\"%s\" has no AutomationId (%s expected): found by its caption", caption.c_str(), id.c_str());
    }
    return e;
}

bool press(const Element& e) {
    const auto invoke = patternOf<IUIAutomationInvokePattern>(e, UIA_InvokePatternId);
    return invoke && SUCCEEDED(invoke->Invoke());
}

// ---------------------------------------------------------------- what the program says by itself
// Hears events. They come in on threads of UI Automation.
class Listener final : public IUIAutomationEventHandler, public IUIAutomationNotificationEventHandler {
public:
    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IUIAutomationEventHandler))
            *out = static_cast<IUIAutomationEventHandler*>(this);
        else if (iid == __uuidof(IUIAutomationNotificationEventHandler))
            *out = static_cast<IUIAutomationNotificationEventHandler*>(this);
        else
            *out = nullptr;
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++holders_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG left = --holders_;
        if (!left) delete this;
        return left;
    }
    IFACEMETHODIMP HandleAutomationEvent(IUIAutomationElement* sender, EVENTID event) override {
        const std::wstring name = nameOf(Element(sender));
        std::lock_guard lk(mu_);
        heard_.push_back({event, name});
        return S_OK;
    }
    IFACEMETHODIMP HandleNotificationEvent(IUIAutomationElement*, NotificationKind, NotificationProcessing, BSTR text,
                                           BSTR) override {
        std::lock_guard lk(mu_);
        heard_.push_back({UIA_NotificationEventId, text ? std::wstring(text, SysStringLen(text)) : std::wstring()});
        return S_OK;
    }
    // Has there been one of this kind, from something with this in its name (or with this in its text)?
    bool heard(EVENTID event, const std::wstring& about) {
        std::lock_guard lk(mu_);
        return std::any_of(heard_.begin(), heard_.end(),
                           [&](const auto& h) { return h.first == event && containsI(h.second, about); });
    }

private:
    ~Listener() = default;
    std::atomic<ULONG> holders_{1};
    std::mutex mu_;
    std::vector<std::pair<EVENTID, std::wstring>> heard_;
};

// ---------------------------------------------------------------- the program, and a process to be found in it
class Program {
public:
    explicit Program(const std::wstring& more = {}) {
        const std::wstring path = fullPath(L"" TW_TEST_GUI_PROGRAM);
        if (!fileExists(path)) abandon(L"there is no " + path + L": this test is made together with the program");
        process_.start(path, L"--sandbox \"" + Sandbox::get().folder() +
                                 L"\" --new-instance --no-activate --no-recover --instance-name " + kPrefix +
                                 randomName() + L" --page Processes --mode list" + (more.empty() ? L"" : L" " + more));
        eventually([&] { return !process_.running() || (hwnd_ = windowOf(process_.pid())) != nullptr; }, 60000);
        if (!hwnd_) abandon(L"the program shows no window");
        // The window answers with its own tree as soon as its thread gets to the question. A program that
        // has only just been made can take seconds to get there the first time it runs (Windows looks the
        // new file over), and UI Automation then hands out a stand-in for a bare window and keeps to it
        // for that element. So the window is asked again until it speaks for itself, as a screen reader
        // asks again at the next thing that happens.
        const double asked = monotonicSeconds();
        // (The window itself always goes by Windows' name for a window; what is in it goes by the program's.)
        const auto own = [&] {
            return window_ && ownThingIn(window_);
        };
        eventually([&] {
            window_ = nullptr;
            return SUCCEEDED(automation().ElementFromHandle(hwnd_, &window_)) && own();
        });
        if (!window_) abandon(L"UI Automation says nothing about the window");
        if (!own())
            abandon(format(L"the window does not speak for itself to UI Automation: of the %d things in it, none is "
                           L"the program's own",
                           countUnder(window_)));
        if (const double took = monotonicSeconds() - asked; took > 2)
            note(L"the window took %.1f s to answer UI Automation with its own tree", took);
    }
    const Element& window() const { return window_; }

    // The list of processes, once there is something in it.
    Element table() const {
        Element list;
        eventually([&] {
            list = find(window_, Wanted{UIA_DataGridControlTypeId, L"", L"processes.table"});
            if (!list) list = find(window_, Wanted{UIA_DataGridControlTypeId});
            int rows = 0;
            const auto grid = patternOf<IUIAutomationGridPattern>(list, UIA_GridPatternId);
            return grid && SUCCEEDED(grid->get_CurrentRowCount(&rows)) && rows > 0;
        });
        if (!list) {
            // What was there instead, for whoever has to find out why.
            std::wstring seen = format(L"the window says framework '%s' and has %d things in it",
                                       frameworkOf(window_).c_str(), countUnder(window_));
            Element again;
            if (SUCCEEDED(automation().ElementFromHandle(hwnd_, &again)) && again)
                seen += format(L"; asked for again: framework '%s', a table %s", frameworkOf(again).c_str(),
                               find(again, Wanted{UIA_DataGridControlTypeId}) ? L"is there" : L"is not there");
            seen += format(L"; visible %d, minimized %d", IsWindowVisible(hwnd_) ? 1 : 0, IsIconic(hwnd_) ? 1 : 0);
            abandon(L"there is no table on the Processes page (" + seen + L")");
        }
        return list;
    }

private:
    static HWND windowOf(u32 pid) {
        for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, kWindowClass, nullptr)) != nullptr;) {
            DWORD owner = 0;
            GetWindowThreadProcessId(w, &owner);
            if (owner == pid && IsWindowVisible(w)) return w;
        }
        return nullptr;
    }

    Child process_;
    HWND hwnd_ = nullptr;
    Element window_;
};

// This program once more, under a name that no other process has, and never run: it is there, and does nothing.
class Victim {
public:
    Victim() : folder_(L"victim"), name_(kPrefix + randomName() + L".exe") {
        const std::wstring path = folder_.file(name_);
        if (!CopyFileW(exePath().c_str(), path.c_str(), TRUE))
            abandon(L"cannot make " + path + L": " + errorMessage(GetLastError()));
        ChildOptions options;
        options.suspended = true;
        process_.start(path, L"", options);
    }
    const std::wstring& name() const { return name_; }
    const Child& process() const { return process_; }

private:
    TempFolder folder_;
    const std::wstring name_;
    Child process_;   // (goes first: its file can be deleted then)
};

// Can the program be looked at from here at all? If not, that is said, and the case is skipped.
bool possible() {
    const wchar_t* const what = L"the window as a screen reader finds it";
    if (isElevated()) {
        skip(what, L"this test runs with administrator rights, and a copy that has them takes no test switches");
        return false;
    }
    if (!haveDll(L"uiautomationcore.dll")) {
        skip(what, L"uiautomationcore.dll cannot be loaded here");
        return false;
    }
    return true;
}

// ================================================================ the cases
// The window has something in it, and what is in it says what it is.
void testTree() {
    if (!possible()) return;
    const ComApartment com(COINIT_MULTITHREADED);
    const Program program;
    const Element window = program.window(), table = program.table();
    CHECK(typeOf(window) == UIA_WindowControlTypeId && !nameOf(window).empty());

    const auto grid = patternOf<IUIAutomationGridPattern>(table, UIA_GridPatternId);
    const auto headed = patternOf<IUIAutomationTablePattern>(table, UIA_TablePatternId);
    const auto selection = patternOf<IUIAutomationSelectionPattern>(table, UIA_SelectionPatternId);
    if (!CHECK(grid && headed && selection)) return;
    int rows = 0, columns = 0;
    CHECK(SUCCEEDED(grid->get_CurrentRowCount(&rows)) && SUCCEEDED(grid->get_CurrentColumnCount(&columns)) &&
          rows > 5 && columns > 2);
    BOOL several = FALSE;
    CHECK(SUCCEEDED(selection->get_CurrentCanSelectMultiple(&several)) && several);

    // The headings, one for each column, each with a name.
    ComPtr<IUIAutomationElementArray> headings;
    int n = 0;
    CHECK(SUCCEEDED(headed->GetCurrentColumnHeaders(&headings)) && headings && SUCCEEDED(headings->get_Length(&n)) &&
          n == columns);
    int unnamed = 0;
    for (int i = 0; i < n; ++i) {
        Element h;
        headings->GetElement(i, &h);
        unnamed += typeOf(h) != UIA_HeaderItemControlTypeId || nameOf(h).empty();
    }
    expect(unnamed == 0, L"every heading is one, and has a name", format(L"%d of %d are not", unnamed, n));

    // Every row, also those that are not on the screen: what is gone through is as long as what is
    // counted. (Processes come and go meanwhile.)
    const std::vector<Element> listed = findAll(table, UIA_DataItemControlTypeId, TreeScope_Children);
    expect(std::abs(static_cast<int>(listed.size()) - rows) <= 20, L"all rows are told of",
           format(L"%zu of %d", listed.size(), rows));
    int nameless = 0;
    for (const Element& row : listed)
        nameless += nameOf(row).empty();
    expect(nameless == 0, L"every row has a name", format(L"%d have none", nameless));
    Element last;
    CHECK(SUCCEEDED(grid->GetItem(rows - 3, 0, &last)) && last && !nameOf(last).empty());

    // The controls around it.
    int buttons = 0, silent = 0;
    for (const Element& b : findAll(window, UIA_ButtonControlTypeId, TreeScope_Descendants)) {
        ++buttons;
        const bool works = patternOf<IUIAutomationInvokePattern>(b, UIA_InvokePatternId) ||
                           patternOf<IUIAutomationTogglePattern>(b, UIA_TogglePatternId);
        if (nameOf(b).empty() || (!works && idOf(b) != L"Minimize" && idOf(b) != L"Maximize" && idOf(b) != L"Close")) {
            ++silent;
            note(L"a button without a name, or that cannot be pressed: \"%s\", id \"%s\"", nameOf(b).c_str(),
                 idOf(b).c_str());
        }
    }
    expect(buttons >= 5 && silent == 0, L"buttons have a name and can be pressed",
           format(L"%d of %d do not", silent, buttons));
    const std::vector<Element> choices = findAll(window, UIA_RadioButtonControlTypeId, TreeScope_Descendants);
    const auto chosen = std::count_if(choices.begin(), choices.end(), [](const Element& e) {
        const auto item = patternOf<IUIAutomationSelectionItemPattern>(e, UIA_SelectionItemPatternId);
        BOOL is = FALSE;
        return item && SUCCEEDED(item->get_CurrentIsSelected(&is)) && is;
    });
    expect(choices.size() >= 4 && chosen == 1, L"of the ways to list processes one is chosen",
           format(L"%lld of %zu", static_cast<long long>(chosen), choices.size()));

    // The text box for the filter: the control of Windows, with a name from us.
    const Element box = find(window, Wanted{UIA_EditControlTypeId});
    const auto value = patternOf<IUIAutomationValuePattern>(box, UIA_ValuePatternId);
    expect(box && !nameOf(box).empty() && value, L"the filter box has a name and a value",
           box ? L"named \"" + nameOf(box) + L"\"" : std::wstring(L"there is none"));
}

// A process is found by its name, with its cells, and selecting it is heard.
void testRow() {
    if (!possible()) return;
    const ComApartment com(COINIT_MULTITHREADED);
    const Victim victim;
    const Program program;
    const Element table = program.table();
    const Element row = await(table, Wanted{UIA_DataItemControlTypeId, victim.name(), L""});
    if (!expect(row != nullptr, L"the process is found by its name")) return;

    ComPtr<IUIAutomationElementArray> cells;
    ComPtr<IUIAutomationCondition> any;
    automation().CreateTrueCondition(&any);
    int n = 0, columns = 0;
    CHECK(SUCCEEDED(row->FindAll(TreeScope_Children, any.Get(), &cells)) && cells && SUCCEEDED(cells->get_Length(&n)));
    const auto grid = patternOf<IUIAutomationGridPattern>(table, UIA_GridPatternId);
    if (!CHECK(grid && SUCCEEDED(grid->get_CurrentColumnCount(&columns)))) return;
    expect(n == columns && n > 2, L"the row has a cell for every column", format(L"%d, %d columns", n, columns));
    bool pidShown = false, placed = true;
    for (int i = 0; i < n; ++i) {
        Element cell;
        cells->GetElement(i, &cell);
        pidShown = pidShown || nameOf(cell) == format(L"%u", victim.process().pid());
        const auto item = patternOf<IUIAutomationGridItemPattern>(cell, UIA_GridItemPatternId);
        int column = -1;
        placed = placed && item && SUCCEEDED(item->get_CurrentColumn(&column)) && column == i;
    }
    expect(pidShown, L"one of its cells says its process id");
    expect(placed, L"every cell knows its column");
    CHECK(numberOf(row, UIA_PositionInSetPropertyId) > 0 &&
          numberOf(row, UIA_SizeOfSetPropertyId) >= numberOf(row, UIA_PositionInSetPropertyId));

    // It is brought into view, wherever in the list it is.
    const auto scroll = patternOf<IUIAutomationScrollItemPattern>(row, UIA_ScrollItemPatternId);
    CHECK(scroll && SUCCEEDED(scroll->ScrollIntoView()));
    CHECK(eventually([&] {
        BOOL off = TRUE;
        return SUCCEEDED(row->get_CurrentIsOffscreen(&off)) && !off;
    }));

    // Selecting it: it is, nothing else is, and whoever listens is told.
    ComPtr<Listener> listener;
    listener.Attach(new Listener);
    CHECK(SUCCEEDED(automation().AddAutomationEventHandler(
        UIA_SelectionItem_ElementSelectedEventId, program.window().Get(), TreeScope_Subtree, nullptr, listener.Get())));
    const auto item = patternOf<IUIAutomationSelectionItemPattern>(row, UIA_SelectionItemPatternId);
    BOOL is = FALSE;
    CHECK(item && SUCCEEDED(item->Select()) && SUCCEEDED(item->get_CurrentIsSelected(&is)) && is);
    const auto selection = patternOf<IUIAutomationSelectionPattern>(table, UIA_SelectionPatternId);
    ComPtr<IUIAutomationElementArray> selected;
    Element first;
    int count = 0;
    CHECK(selection && SUCCEEDED(selection->GetCurrentSelection(&selected)) && selected &&
          SUCCEEDED(selected->get_Length(&count)) && count == 1 && SUCCEEDED(selected->GetElement(0, &first)) &&
          nameOf(first) == victim.name());
    expect(eventually([&] { return listener->heard(UIA_SelectionItem_ElementSelectedEventId, victim.name()); }),
           L"that it is selected is heard");
    automation().RemoveAutomationEventHandler(UIA_SelectionItem_ElementSelectedEventId, program.window().Get(),
                                              listener.Get());
}

// A dialog is a window with a name, a text and controls, and what is said for a moment is heard.
void testDialog() {
    if (!possible()) return;
    const ComApartment com(COINIT_MULTITHREADED);
    const Program program;
    const Element window = program.window();
    program.table();   // (from then on everything is in its place)

    CHECK(press(findControl(window, UIA_ButtonControlTypeId, L"run", L"Run new task")));
    const Element dialog = await(window, Wanted{UIA_WindowControlTypeId});
    if (!expect(dialog != nullptr, L"the dialog is a window in the window")) return;
    expect(!nameOf(dialog).empty(), L"with its title as its name", nameOf(dialog));
    const auto asWindow = patternOf<IUIAutomationWindowPattern>(dialog, UIA_WindowPatternId);
    BOOL modal = FALSE;
    CHECK(asWindow && SUCCEEDED(asWindow->get_CurrentIsModal(&modal)) && modal);
    CHECK(find(dialog, Wanted{UIA_TextControlTypeId}) != nullptr);

    const Element ok = find(dialog, Wanted{UIA_ButtonControlTypeId, L"", L"confirm"}),
                  cancel = find(dialog, Wanted{UIA_ButtonControlTypeId, L"", L"cancel"});
    if (!CHECK(ok && cancel)) return;
    // Text goes in, and is there to be read. (Nothing is run: the dialog is cancelled below.)
    const Element box = find(dialog, Wanted{UIA_EditControlTypeId});
    const auto value = patternOf<IUIAutomationValuePattern>(box, UIA_ValuePatternId);
    const std::wstring typed = kPrefix + std::wstring(L"is no program");
    const BSTR text = SysAllocString(typed.c_str());
    Text now;
    CHECK(value && SUCCEEDED(value->SetValue(text)) && SUCCEEDED(value->get_CurrentValue(&now.s)) &&
          now.str() == typed);
    SysFreeString(text);
    // The box to tick.
    const Element tick = find(dialog, Wanted{UIA_CheckBoxControlTypeId});
    const auto toggle = patternOf<IUIAutomationTogglePattern>(tick, UIA_TogglePatternId);
    ToggleState before = ToggleState_Indeterminate, after = ToggleState_Indeterminate;
    CHECK(toggle && !nameOf(tick).empty() && SUCCEEDED(toggle->get_CurrentToggleState(&before)) &&
          SUCCEEDED(toggle->Toggle()) && SUCCEEDED(toggle->get_CurrentToggleState(&after)) &&
          before == ToggleState_Off && after == ToggleState_On);
    // What lies under the dialog cannot be used meanwhile.
    BOOL enabled = TRUE;
    const Element under = findControl(window, UIA_ButtonControlTypeId, L"speed", L"");
    CHECK(under && SUCCEEDED(under->get_CurrentIsEnabled(&enabled)) && !enabled);

    CHECK(press(cancel));
    CHECK(eventually([&] { return find(window, Wanted{UIA_WindowControlTypeId}) == nullptr; }));
    CHECK(eventually([&] { return SUCCEEDED(under->get_CurrentIsEnabled(&enabled)) && enabled; }));
    UIA_HWND gone = nullptr;
    expect(FAILED(dialog->get_CurrentNativeWindowHandle(&gone)) || nameOf(dialog).empty(),
           L"what is held of it afterwards says that it has gone");

    // A message at the bottom of the window.
    ComPtr<IUIAutomation5> newer;
    if (FAILED(automation().QueryInterface(IID_PPV_ARGS(&newer))) || !newer)
        return skip(L"messages that are heard", L"this Windows cannot listen for them");
    ComPtr<Listener> listener;
    listener.Attach(new Listener);
    CHECK(SUCCEEDED(newer->AddNotificationEventHandler(window.Get(), TreeScope_Subtree, nullptr, listener.Get())));
    const Element pause = findControl(window, UIA_ButtonControlTypeId, L"pause", L"");
    const auto paused = patternOf<IUIAutomationTogglePattern>(pause, UIA_TogglePatternId);
    CHECK(paused && SUCCEEDED(paused->Toggle()));
    expect(eventually([&] { return listener->heard(UIA_NotificationEventId, L"paused"); }),
           L"the message \"Updates paused\" is heard");
    CHECK(eventually([&] {
        ToggleState is = ToggleState_Off;
        return paused && SUCCEEDED(paused->get_CurrentToggleState(&is)) && is == ToggleState_On;
    }));
    newer->RemoveNotificationEventHandler(window.Get(), listener.Get());
}

// The menus the program draws itself, which it does in safe graphics. Everything else is to be found
// there as well.
void testMenus() {
    if (!possible()) return;
    const ComApartment com(COINIT_MULTITHREADED);
    const Program program(L"--safe-mode");
    const Element window = program.window(), table = program.table();
    CHECK(patternOf<IUIAutomationGridPattern>(table, UIA_GridPatternId) != nullptr);

    CHECK(press(findControl(window, UIA_ButtonControlTypeId, L"speed", L"")));
    const Element menu = await(window, Wanted{UIA_MenuControlTypeId});
    if (!expect(menu != nullptr, L"an open menu is one")) return;
    const std::vector<Element> items = findAll(menu, UIA_MenuItemControlTypeId, TreeScope_Children);
    const auto poor = std::count_if(items.begin(), items.end(), [](const Element& e) {
        return nameOf(e).empty() || !patternOf<IUIAutomationInvokePattern>(e, UIA_InvokePatternId);
    });
    expect(items.size() >= 5 && poor == 0, L"its items have names and can be pressed",
           format(L"%lld of %zu do not", static_cast<long long>(poor), items.size()));
    const Element slower = find(menu, Wanted{UIA_MenuItemControlTypeId, L"", L"speed.5000"});
    CHECK(slower && press(slower));
    CHECK(eventually([&] { return find(window, Wanted{UIA_MenuControlTypeId}) == nullptr; }));
    // (it did what it says)
    CHECK(eventually(
        [&] { return containsI(nameOf(findControl(window, UIA_ButtonControlTypeId, L"speed", L"")), L"5 s"); }));

    // A menu in a menu: the columns by category, which the menu of the list's options leads to.
    const Element more = findControl(window, UIA_ButtonControlTypeId, L"processes.options", L"View options");
    if (!CHECK(press(more))) return;
    const Element options = await(window, Wanted{UIA_MenuControlTypeId});
    const Element columns = find(options, Wanted{UIA_MenuItemControlTypeId, L"Choose columns\u2026", L""});
    if (!CHECK(columns && press(columns))) return;
    Element opens;
    eventually([&] {
        for (const Element& e :
             findAll(find(window, Wanted{UIA_MenuControlTypeId}), UIA_MenuItemControlTypeId, TreeScope_Children))
            if (!opens && patternOf<IUIAutomationExpandCollapsePattern>(e, UIA_ExpandCollapsePatternId)) opens = e;
        return opens != nullptr;
    });
    const auto expand = patternOf<IUIAutomationExpandCollapsePattern>(opens, UIA_ExpandCollapsePatternId);
    ExpandCollapseState is = ExpandCollapseState_LeafNode;
    CHECK(expand && SUCCEEDED(expand->get_CurrentExpandCollapseState(&is)) && is == ExpandCollapseState_Collapsed);
    CHECK(expand && SUCCEEDED(expand->Expand()) && SUCCEEDED(expand->get_CurrentExpandCollapseState(&is)) &&
          is == ExpandCollapseState_Expanded);
    expect(find(opens, Wanted{UIA_MenuItemControlTypeId}) != nullptr, L"what it leads to is found in it");
    CHECK(expand && SUCCEEDED(expand->Collapse()) && SUCCEEDED(expand->get_CurrentExpandCollapseState(&is)) &&
          is == ExpandCollapseState_Collapsed);
}

// What the program is for, without seeing it and without a mouse: a process is found by its name,
// selected and ended. The process is the test's own.
void testEndTask() {
    if (!possible()) return;
    const ComApartment com(COINIT_MULTITHREADED);
    const Victim victim;
    const Program program;
    const Element table = program.table();
    const Element row = await(table, Wanted{UIA_DataItemControlTypeId, victim.name(), L""});
    if (!expect(row != nullptr, L"the process is found by its name")) return;
    const auto item = patternOf<IUIAutomationSelectionItemPattern>(row, UIA_SelectionItemPatternId);
    if (!CHECK(item && SUCCEEDED(item->Select()))) return;

    // "End task" goes for what is selected: that is made sure of, or the button is not touched.
    const auto selection = patternOf<IUIAutomationSelectionPattern>(table, UIA_SelectionPatternId);
    ComPtr<IUIAutomationElementArray> selected;
    Element only;
    int count = 0;
    const bool aimed = selection && SUCCEEDED(selection->GetCurrentSelection(&selected)) && selected &&
                       SUCCEEDED(selected->get_Length(&count)) && count == 1 &&
                       SUCCEEDED(selected->GetElement(0, &only)) && nameOf(only) == victim.name();
    if (!expect(aimed, L"that process is selected, and nothing else")) return;
    const Element end = findControl(program.window(), UIA_ButtonControlTypeId, L"processes.end", L"End task");
    BOOL enabled = FALSE;
    if (!CHECK(end && eventually([&] { return SUCCEEDED(end->get_CurrentIsEnabled(&enabled)) && enabled; }))) return;
    CHECK(victim.process().running() && press(end));
    expect(victim.process().waitForEnd(30000), L"the process has ended");
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"access_test",
                    {{L"tree", L"what is in the window: the list, its headings, the buttons, the filter box", testTree},
                     {L"row", L"a process found by its name, its cells, and being told that it is selected", testRow},
                     {L"dialog", L"a dialog as a window, text, a box to tick, and a message that is heard", testDialog},
                     {L"menus", L"menus the program draws itself (safe graphics)", testMenus},
                     {L"end-task", L"finds a process of the test's own by name and ends it", testEndTask}});
}
