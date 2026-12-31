#include "hooks/test_only.h"

#include "hooks/app_script.h"

#include <psapi.h>

#include <stdexcept>

#include "app/rescue.h"
#include "app/summon.h"
#include "hooks/app_samples.h"
#include "ui/table.h"

namespace app::hooks {

using namespace tw;
using ui::Button;
using ui::KeyEvent;
using ui::Mods;
using ui::MouseButton;
using ui::MouseEvent;
using ui::Point;
using ui::Segmented;
using ui::TabBar;
using ui::Table;
using ui::TextBox;
using ui::Widget;

namespace {

enum : UINT_PTR { kScriptTimer = kFirstAttendantTimer, kScreenshotTimer, kHangTimer, kCrashTimer, kRescueTimer };
constexpr UINT kScriptTickMs = 30, kScreenshotTickMs = 100;

void writeText(const std::wstring& path, const std::wstring& text, bool append) {
    const DWORD access = append ? FILE_APPEND_DATA : GENERIC_WRITE, sharing = append ? FILE_SHARE_READ : 0;
    const Handle f(CreateFileW(path.c_str(), access, sharing, nullptr, append ? OPEN_ALWAYS : CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return;
    const std::string utf8 = narrow(text);
    DWORD written = 0;
    WriteFile(f.get(), utf8.data(), (DWORD)utf8.size(), &written, nullptr);
}

TextBox* findTextBox(Widget* root) {
    return findShown<TextBox>(root, [](const TextBox&) { return true; });
}

// The first row that has this text in one of its columns. A number is a process id: it is looked for
// in the column of that name only, where it cannot be some other figure. -1: there is none.
int findRow(const Table& table, const std::wstring& what) {
    const ui::TableData* rows = table.model();
    if (!rows || what.empty()) return -1;
    const bool number = pidTyped(what).has_value();
    ui::TableCell cell;
    for (int row = 0; row < rows->rowCount(); ++row) {
        for (const ui::TableColumn& column : table.columns) {
            if (!column.visible || (number && !equalsI(column.title, L"PID"))) continue;
            cell.reset();
            rows->cell(row, column.id, cell);
            if (equalsI(cell.text, what)) return row;
        }
    }
    return -1;
}

// Does a script mean the control with this identifier (see ui::Widget::scriptId) and this caption?
// "#confirm" is the identifier, anything else the caption.
bool isCalled(const std::wstring& wanted, const std::wstring& id, const std::wstring& caption) {
    if (wanted.starts_with(L'#')) return !id.empty() && id == std::wstring_view(wanted).substr(1);
    return equalsI(caption, wanted);
}

// Which switch or tab it is; -1: none.
int indexOf(const Segmented& s, const std::wstring& wanted) {
    for (size_t i = 0; i < s.options.size(); ++i)
        if (isCalled(wanted, s.options[i].id, s.options[i].text)) return (int)i;
    return -1;
}
int indexOf(const TabBar& t, const std::wstring& wanted) {
    for (size_t i = 0; i < t.tabs.size(); ++i)
        if (isCalled(wanted, i < t.ids.size() ? t.ids[i] : std::wstring(), t.tabs[i])) return (int)i;
    return -1;
}

// Chooses it, as a click does. False: there is none.
template <class Kind>
bool choose(Widget* root, const std::wstring& wanted) {
    Kind* k = findShown<Kind>(root, [&](const Kind& it) { return it.enabled && indexOf(it, wanted) >= 0; });
    if (!k) return false;
    const int index = indexOf(*k, wanted);
    if (index == k->selected) return true;
    k->select(index);
    ui::fire(k->onChange, index);
    return true;
}

UINT keyCode(const std::wstring& name) {
    static const std::pair<const wchar_t*, UINT> keys[] = {
        {L"enter", VK_RETURN}, {L"esc", VK_ESCAPE},  {L"del", VK_DELETE},
        {L"tab", VK_TAB},      {L"space", VK_SPACE}, {L"up", VK_UP},
        {L"down", VK_DOWN},    {L"left", VK_LEFT},   {L"right", VK_RIGHT},
        {L"home", VK_HOME},    {L"end", VK_END},     {L"pgup", VK_PRIOR},
        {L"pgdn", VK_NEXT},    {L"apps", VK_APPS},   {L"pause", VK_PAUSE},
        {L"add", VK_ADD},      {L"back", VK_BACK},   {L"subtract", VK_SUBTRACT}};
    for (auto& [n, vk] : keys)
        if (equalsI(name, n)) return vk;
    if (name.size() >= 2 && (name[0] == L'f' || name[0] == L'F')) {
        const int n = _wtoi(name.c_str() + 1);
        if (n >= 1 && n <= 24) return (UINT)(VK_F1 + n - 1);
    }
    if (name.size() == 1) return (UINT)towupper(name[0]);
    return 0;
}

KeyEvent keyFromText(const std::wstring& text) {   // "ctrl+shift+f5"
    KeyEvent e;
    for (auto& part : split(text, L'+')) {
        if (equalsI(part, L"ctrl"))
            e.mods.ctrl = true;
        else if (equalsI(part, L"shift"))
            e.mods.shift = true;
        else if (equalsI(part, L"alt"))
            e.mods.alt = true;
        else
            e.vk = keyCode(part);
    }
    return e;
}

}   // namespace

// ================================================================ requests
void ScriptDriver::run(const std::wstring& script, const std::wstring& logPath, bool append) {
    steps_ = split(script, L';');
    next_ = 0;
    logPath_ = logPath;
    drawing_.scriptMenus([this](const std::wstring& line) { log(line); });
    if (!logPath.empty() && !append) DeleteFileW(logPath.c_str());
    if (append) log(format(L"process %u takes over and goes on in this log", GetCurrentProcessId()));
    access_.startTimer(kScriptTimer, kScriptTickMs);
}

void ScriptDriver::scheduleScreenshot(const std::wstring& path, int delayMs, int minSamples) {
    shotPath_ = path;
    shotMinSamples_ = (u64)std::max(0, minSamples);
    shotNotBefore_ = monotonicSeconds() + delayMs / 1000.0;
    access_.startTimer(kScreenshotTimer, kScreenshotTickMs);
}

void ScriptDriver::hangAfter(int ms) {
    access_.startTimer(kHangTimer, (UINT)std::max(1, ms));
}

void ScriptDriver::crashAfter(int ms, Crash how) {
    crash_ = how;
    access_.startTimer(kCrashTimer, (UINT)std::max(1, ms));
}

void ScriptDriver::reportRescueAfter(int ms, const std::wstring& file) {
    rescueFile_ = file;
    access_.startTimer(kRescueTimer, (UINT)std::max(1, ms));
}

// ================================================================ the end
int ScriptDriver::end() noexcept {
    try {
        if (!steps_.empty() && !std::exchange(ended_, true)) {
            // (An item chosen for "the next menu" when no menu came any more.)
            if (const std::wstring& left = drawing_.nextChoice(); !left.empty())
                report(L"menu choice NOT FOUND, no menu was opened: " + left, false);
            log(format(L"clip faults: %u", clipFaults()));
        }
    } catch (const std::bad_alloc&) {   // (the codes say the same)
    }
    return endCode();
}

int ScriptDriver::endCode() const {
    if (missed_) return kStepMissed;
    return clipFaults() ? kClipFaults : 0;
}

u32 ScriptDriver::clipFaults() const {
    return win_.canvas().clipFaults() + picture_.clipFaults() + drawing_.clipFaults();
}

bool ScriptDriver::finished() const {
    return next_ >= steps_.size() && monotonicSeconds() >= waitUntil_;
}

// ================================================================ what goes on in the window
void ScriptDriver::onSample(int page) {
    if (page != failNext_) return;
    failNext_ = -1;
    throw std::runtime_error("made to fail by the test");
}

void ScriptDriver::onToast(const std::wstring& text, bool error) {
    if (!steps_.empty()) log((error ? L"toast (error): " : L"toast: ") + text);
}

bool ScriptDriver::onTimer(UINT_PTR id) {
    switch (id) {
        case kScriptTimer:
            while (next_ < steps_.size() && monotonicSeconds() >= waitUntil_)
                step(steps_[next_++]);
            if (next_ >= steps_.size()) KillTimer(win_.hwnd(), kScriptTimer);
            return true;
        case kScreenshotTimer: takeScreenshot(); return true;
        case kRescueTimer:
            KillTimer(win_.hwnd(), kRescueTimer);
            reportRescue();
            return true;
        case kCrashTimer: KillTimer(win_.hwnd(), kCrashTimer); crashNow(crash_);
        case kHangTimer:
            for (;;)
                Sleep(1000);   // behave like a hung program
    }
    return false;
}

// ================================================================ what steps have in common
void ScriptDriver::log(const std::wstring& line) const {
    if (!logPath_.empty()) writeText(logPath_, line + L"\n", true);
}

void ScriptDriver::report(const std::wstring& line, bool found) {
    log(found || !mayMiss_ ? line : line + L" (and need not be there)");
    if (!found) missed();
}

void ScriptDriver::missed() {
    if (mayMiss_) return;
    missed_ = true;
    drop();
}

void ScriptDriver::drop() {
    if (next_ < steps_.size()) log(format(L"the rest of the script is dropped: %zu steps", steps_.size() - next_));
    next_ = steps_.size();
    waitUntil_ = 0;
    if (!ended_ && !win_.app().run.offScreen) win_.exitApp();   // (a run off screen ends with its picture)
}

u32 ScriptDriver::processFromText(const std::wstring& text) const {
    const auto& snap = win_.app().snap;
    if (!snap) return 0;
    const std::vector<const ProcRow*> found = resolveTargets(*snap, text);
    return found.empty() ? 0 : found.front()->pid();
}

int ScriptDriver::pageFromText(const std::wstring& text) const {
    if (!text.starts_with(L'#')) return win_.pageIndex(text);
    for (int i = 0; i < win_.pageCount(); ++i)
        if (text.substr(1) == L"page." + toLower(win_.pageName(i))) return i;   // (as the rail names its entries)
    return -1;
}

Widget* ScriptDriver::inFront() {
    return win_.topOverlay() ? win_.topOverlay() : win_.currentPage();
}

Button* ScriptDriver::findButton(const std::wstring& wanted) {
    Widget* const where = win_.topOverlay() ? win_.topOverlay() : win_.root();
    return findShown<Button>(where, [&](const Button& it) { return isCalled(wanted, it.scriptId, it.text); });
}

bool ScriptDriver::placeFromText(const std::wstring& text, Point& at, float* more) {
    if (!text.starts_with(L'#')) {
        float last = 0;
        const int numbers = swscanf_s(text.c_str(), L"%f,%f,%f", &at.x, &at.y, &last);
        if (more) *more = last;
        return numbers >= (more ? 3 : 2);
    }
    const std::vector<std::wstring> parts = split(text.substr(1), L',');
    if (parts.size() != (more ? 3u : 2u)) return false;
    const auto isMeant = [&](const Widget& it) {
        return it.scriptId == parts[0];
    };
    const Widget* const control = findShown<Widget>(inFront(), isMeant);
    if (!control) return false;
    const ui::Rect& area = control->bounds;
    at = Point{area.cx(), std::clamp(area.y + (float)_wtof(parts[1].c_str()), area.y, area.b() - 1)};
    if (more) *more = (float)_wtof(parts[2].c_str());
    return true;
}

void ScriptDriver::clickAt(Point at, MouseButton::Id button, int clicks, Mods mods) {
    MouseEvent e;
    e.pos = at;
    e.button = button;
    e.mods = mods;
    win_.handleMouseMove(at, mods);
    // (A real double click is down, up, then a second down flagged as double.)
    for (int i = 1; i <= clicks; ++i) {
        e.clicks = i;
        win_.handleMouseDown(e);
        e.clicks = 0;
        win_.handleMouseUp(e, at, true);
    }
}

bool ScriptDriver::clickText(const std::wstring& at, MouseButton::Id button, int clicks, Mods mods) {
    Point p;
    if (!placeFromText(at, p)) return false;
    clickAt(p, button, clicks, mods);
    return true;
}

// ================================================================ steps
void ScriptDriver::selectRow(const std::wstring& what) {
    int row = -1;
    Table* table = findShown<Table>(inFront(), [&](const Table& t) { return (row = findRow(t, what)) >= 0; });
    report(format(L"row %s -> %s", what.c_str(), table ? L"selected" : L"NOT FOUND"), table != nullptr);
    if (!table) return;
    win_.setFocus(table);
    table->selectRow(row);
}

void ScriptDriver::selectTab(const std::wstring& wanted) {
    Widget* const where = inFront();
    const bool chosen = choose<Segmented>(where, wanted) || choose<TabBar>(where, wanted);
    report(format(L"tab %s -> %s", wanted.c_str(), chosen ? L"chosen" : L"NOT FOUND"), chosen);
}

// Before a script does something to a process for real: is it aimed at that one, and at nothing else?
void ScriptDriver::expectSelected(u32 pid) {
    // (The list of processes is what the keyboard goes to on that page.)
    Page* const list = win_.processesPage();
    const Table* table = nullptr;
    if (list && win_.currentPage() == list)
        table = findShown<Table>(list, [&](const Table& t) { return &t == list->defaultFocus(); });
    const auto& snap = win_.app().snap;
    const ProcRow* wanted = pid && snap ? snap->find(pid) : nullptr;
    const bool aimed = table && wanted && table->selection().size() == 1 && table->isSelected(wanted->key());
    report(format(L"expect-selected %u -> %s", pid, aimed ? L"ok" : L"FAILED"), aimed);
}

// Before a script says yes: is this the question it means? For the few tests that go by what a button says.
void ScriptDriver::expectSays(const std::wstring& arg) {
    const size_t comma = arg.find(L',');
    const std::wstring wanted = arg.substr(0, comma);
    const std::wstring text = comma == std::wstring::npos ? std::wstring() : arg.substr(comma + 1);
    const Button* const b = findButton(wanted);
    const bool same = b && !text.empty() && b->text == text;
    const std::wstring became = same ? L"ok" : b ? L"FAILED, it says: " + b->text : L"NOT FOUND";
    report(L"expect-says " + arg + L" -> " + became, same);
}

void ScriptDriver::logState() {
    Page* const p = win_.currentPage();
    // covered: behind another program's window. built: how often the page at this place has been made. back: the
    // process has stepped back to normal priority.
    std::wstring line =
        format(L"state: page=%s overlay=%d covered=%d built=%d back=%d", p ? p->name() : L"", win_.hasOverlay() ? 1 : 0,
               access_.covered() ? 1 : 0, access_.timesBuilt(win_.currentIndex()), steppedBack() ? 1 : 0);
    const std::wstring processes = describeProcesses(win_.processesPage());
    const std::wstring history = describeHistory(p, win_.app().procHistory);
    if (!processes.empty()) line += L" " + processes;
    if (!history.empty()) line += L" " + history;
    log(line);
}

// Where the first list of the page has its heading and its columns: "columns: header=48,78; Name=184,742; ..."
void ScriptDriver::logColumns() {
    Table* table = findShown<Table>(inFront(), [](const Table&) { return true; });
    if (!table) return report(L"columns -> NOT FOUND: no list here", false);
    float top = 0, bottom = 0;
    std::wstring line = L"columns:";
    const std::vector<Table::ColumnPlace> places = table->columnPlaces(top, bottom);
    line += format(L" header=%.0f,%.0f", top, bottom);
    for (const Table::ColumnPlace& c : places) {
        std::wstring title = c.title.empty() ? std::wstring(L"(untitled)") : c.title;
        std::replace_if(title.begin(), title.end(), [](wchar_t ch) { return ch == L';' || ch == L'='; }, L' ');
        line += format(L"; %s=%.1f,%.1f", title.c_str(), c.left, c.right);
    }
    log(line);
}

// A background thread that does not come back from its work for so many milliseconds (see tw::steppedBack).
void ScriptDriver::spin(int ms) {
    const double seconds = std::clamp(ms, 0, 60'000) / 1000.0;
    const std::shared_ptr<Workers>& workers = win_.app().workers;
    const bool started = workers->run([seconds, workers] {
        heartbeat();   // (it has reported once, and then no more: that is what a loop looks like)
        const double until = monotonicSeconds() + seconds;
        while (monotonicSeconds() < until && !workers->ending())
            YieldProcessor();
    });
    if (!started) report(L"spin -> FAILED", false);
}

// Carries out one step, "name:argument" or "?name:argument".
void ScriptDriver::step(const std::wstring& raw) {
    std::wstring text = trim(raw);
    if (text.empty()) return;
    mayMiss_ = text.starts_with(L'?');
    if (mayMiss_) text.erase(0, 1);
    carryOut(text);
    // (An item of a menu that the step has opened. What became of it has been logged.)
    if (drawing_.choicesMissed() > choicesSeen_) {
        choicesSeen_ = drawing_.choicesMissed();
        missed();
    }
    mayMiss_ = false;
    win_.relayout();
}

void ScriptDriver::carryOut(const std::wstring& text) {
    // Each says whether it could make something of its argument (or has said itself what is wrong with it).
    using Driver = ScriptDriver;
    using Text = std::wstring;
    using Action = bool (*)(Driver& d, const Text& arg);
    struct Step {
        const wchar_t* name;
        Action run;
    };
    static const Step kSteps[] = {
        {L"wait",   // so many milliseconds
         [](Driver& d, const Text& arg) {
             d.waitUntil_ = monotonicSeconds() + _wtoi(arg.c_str()) / 1000.0;
             return true;
         }},
        {L"log",
         [](Driver& d, const Text& arg) {
             d.log(arg);
             return true;
         }},
        // ---- navigation
        {L"page",
         [](Driver& d, const Text& arg) {
             const int page = d.pageFromText(arg);
             if (page >= 0)
                 d.win_.showPage(page);
             else
                 d.report(format(L"page %s -> NOT FOUND", arg.c_str()), false);
             return true;
         }},
        {L"filter",
         [](Driver& d, const Text& arg) {
             d.win_.applyFilter(arg);
             return true;
         }},
        {L"select",
         [](Driver& d, const Text& arg) {
             const u32 pid = d.processFromText(arg);
             d.report(format(L"select %s -> pid %u", arg.c_str(), pid), pid != 0);
             if (pid) d.win_.goToProcess(pid);
             return true;
         }},
        {L"expect-selected",   // a process id
         [](Driver& d, const Text& arg) {
             d.expectSelected(pidTyped(arg).value_or(0));
             return true;
         }},
        {L"expect-says",
         [](Driver& d, const Text& arg) {
             d.expectSays(arg);
             return true;
         }},
        // (Of a list: a process id, or what one of the columns says.)
        {L"row",
         [](Driver& d, const Text& arg) {
             d.selectRow(arg);
             return true;
         }},
        {L"tab",
         [](Driver& d, const Text& arg) {
             d.selectTab(arg);
             return true;
         }},   // of a tab bar or a switch
        {L"details",
         [](Driver& d, const Text& arg) {
             if (ProcessNavigator* page = d.win_.processes()) page->openDetails(arg);
             return true;
         }},
        // ---- mouse and keyboard. (Places: see placeFromText.)
        {L"move",
         [](Driver& d, const Text& arg) {
             Point p;
             if (!d.placeFromText(arg, p)) return false;
             d.win_.handleMouseMove(p, Mods{});
             return true;
         }},
        // (A drag is press, move, release: the button stays down in between, as a hand holds it.)
        {L"press",
         [](Driver& d, const Text& arg) {
             MouseEvent e;
             if (!d.placeFromText(arg, e.pos)) return false;
             e.button = MouseButton::Left;
             e.clicks = 1;
             d.win_.handleMouseMove(e.pos, Mods{});
             d.win_.handleMouseDown(e);
             return true;
         }},
        {L"release",
         [](Driver& d, const Text& arg) {
             MouseEvent e;
             if (!d.placeFromText(arg, e.pos)) return false;
             e.button = MouseButton::Left;
             d.win_.handleMouseUp(e, e.pos, true);
             return true;
         }},
        {L"click",
         [](Driver& d, const Text& arg) {
             return d.clickText(arg, MouseButton::Left, 1, Mods{});
         }},
        {L"rclick",
         [](Driver& d, const Text& arg) {
             return d.clickText(arg, MouseButton::Right, 1, Mods{});
         }},
        {L"dblclick",
         [](Driver& d, const Text& arg) {
             return d.clickText(arg, MouseButton::Left, 2, Mods{});
         }},
        {L"ctrlclick",
         [](Driver& d, const Text& arg) {
             return d.clickText(arg, MouseButton::Left, 1, Mods{.ctrl = true});
         }},
        {L"shiftclick",
         [](Driver& d, const Text& arg) {
             return d.clickText(arg, MouseButton::Left, 1, Mods{.shift = true});
         }},
        {L"wheel",   // a place, and how many notches: positive ones up
         [](Driver& d, const Text& arg) {
             MouseEvent e;
             float lines = 0;
             if (!d.placeFromText(arg, e.pos, &lines)) return false;
             d.win_.handleWheel(e, 0, lines);
             return true;
         }},
        {L"key",
         [](Driver& d, const Text& arg) {
             const KeyEvent e = keyFromText(arg);
             const bool handled = e.vk && d.win_.dispatchKey(e);
             d.log(format(L"key %s -> %s", arg.c_str(), handled ? L"handled" : L"unhandled"));
             return true;
         }},
        {L"char",
         [](Driver& d, const Text& arg) {
             for (wchar_t ch : arg)
                 d.win_.handleChar(ch);
             return true;
         }},
        // ---- controls, by the identifier that stays when the wording changes ("button:#confirm"), or by what they say
        // (Chosen in the next menu that opens.)
        {L"menu",
         [](Driver& d, const Text& arg) {
             d.drawing_.chooseNext(arg);
             return true;
         }},
        {L"button",
         [](Driver& d, const Text& arg) {
             const Button* const b = d.findButton(arg);
             const bool usable = b && b->enabled;
             const wchar_t* const became = usable ? L"clicked" : b ? L"DISABLED" : L"NOT FOUND";
             d.report(format(L"button %s -> %s", arg.c_str(), became), usable);
             if (usable) d.clickAt(Point{b->bounds.cx(), b->bounds.cy()}, MouseButton::Left, 1, Mods{});
             return true;
         }},
        {L"typebox",   // the first text box inside the current page (not the global filter box)
         [](Driver& d, const Text& arg) {
             TextBox* box = findTextBox(d.inFront());
             d.report(format(L"typebox -> %s", box ? L"ok" : L"NOT FOUND"), box != nullptr);
             if (!box) return true;
             box->setText(arg, true);
             if (box->onSubmit && !arg.empty() && arg.back() == L'\n') box->onSubmit();
             return true;
         }},
        {L"submit",
         [](Driver& d, const Text&) {
             TextBox* box = findTextBox(d.inFront());
             if (box && box->onSubmit)
                 box->onSubmit();
             else
                 d.report(L"submit -> NOT FOUND", false);
             return true;
         }},
        {L"settings",
         [](Driver& d, const Text&) {
             d.win_.showSettingsMenu(Point{120, 120});
             return true;
         }},
        // (What the close button and Alt+F4 send.)
        {L"close",
         [](Driver& d, const Text&) {
             PostMessageW(d.win_.hwnd(), WM_CLOSE, 0, 0);
             return true;
         }},
        // ---- the readout on the taskbar and the overlay
        {L"readout",
         [](Driver& d, const Text&) {
             d.log(d.access_.describeReadouts());
             return true;
         }},
        {L"readoutshot",
         [](Driver& d, const Text& arg) {
             const ui::Canvas* const picture = d.access_.readoutPicture();
             const bool saved = picture && savePicture(*picture, arg.c_str());
             d.report(format(L"readoutshot %s -> %s", arg.c_str(), saved ? L"ok" : L"FAILED"), saved);
             return true;
         }},
        {L"overlayshot",
         [](Driver& d, const Text& arg) {
             const ui::Canvas* const picture = d.access_.overlayPicture();
             const bool saved = picture && savePicture(*picture, arg.c_str());
             d.report(format(L"overlayshot %s -> %s", arg.c_str(), saved ? L"ok" : L"FAILED"), saved);
             return true;
         }},
        {L"readoutmenu",
         [](Driver& d, const Text&) {
             d.access_.openReadoutMenu();
             return true;
         }},
        {L"traymenu",
         [](Driver& d, const Text&) {
             d.log(d.access_.walkTrayMenu());
             return true;
         }},
        {L"readoutroom",
         [](Driver& d, const Text& arg) {
             d.access_.setReadoutRoom(_wtoi(arg.c_str()));
             return true;
         }},
        {L"overlaykey",
         [](Driver& d, const Text&) {
             d.access_.pressOverlayHotkey();
             return true;
         }},
        // ---- what there is to see
        {L"shot",
         [](Driver& d, const Text& arg) {
             d.picture_.take(d.win_, nullptr);   // (a first pass, so that icons and the like are asked for)
             const bool saved = d.picture_.take(d.win_, arg.c_str());
             const Text became = saved ? Text(L"ok") : Text(L"FAILED: ") + d.picture_.problem();
             d.report(format(L"shot %s -> ", arg.c_str()) + became, saved);
             return true;
         }},
        {L"state",
         [](Driver& d, const Text&) {
             d.logState();
             return true;
         }},
        {L"columns",
         [](Driver& d, const Text&) {
             d.logColumns();
             return true;
         }},
        {L"options",
         [](Driver& d, const Text&) {
             d.log(d.access_.describeOptions());
             return true;
         }},
        // ---- making something fail
        {L"failpage",   // that page throws when it gets its next sample
         [](Driver& d, const Text& arg) {
             d.failNext_ = d.pageFromText(arg);
             if (d.failNext_ < 0) d.report(format(L"failpage %s -> NOT FOUND", arg.c_str()), false);
             return true;
         }},
        {L"spin",
         [](Driver& d, const Text& arg) {
             d.spin(_wtoi(arg.c_str()));
             return true;
         }},
    };

    const size_t colon = text.find(L':');
    const Text name = toLower(text.substr(0, colon)), arg = colon == Text::npos ? Text() : text.substr(colon + 1);
    const auto isNamed = [&](const Step& s) {
        return name == s.name;
    };
    const Step* const found = std::find_if(std::begin(kSteps), std::end(kSteps), isNamed);
    if (found == std::end(kSteps))
        report(L"UNKNOWN STEP: " + text, false);
    else if (!found->run(*this, arg))
        report(name + L" " + arg + L" -> NOT FOUND, or not understood", false);
}

// ================================================================ pictures and reports
// Something for the Events page to show, in a run that only takes a picture of it.
void ScriptDriver::showSamples() {
    const auto& snap = win_.app().snap;
    if (!snap || std::exchange(samplesShown_, true)) return;
    if (auto* const events = dynamic_cast<EventReceiver*>(win_.currentPage())) events->receive(sampleEvents(*snap));
}

void ScriptDriver::takeScreenshot() {
    if (steps_.empty() && !samplesShown_) showSamples();
    // (A hidden window is never asked to paint: this is what has icons and the like loaded.)
    picture_.take(win_, nullptr);
    if (!finished() || access_.samplesShown() < shotMinSamples_ || monotonicSeconds() < shotNotBefore_) return;
    KillTimer(win_.hwnd(), kScreenshotTimer);
    // The timer is gone, and nothing else ends this run: so it ends here whatever happens from now on, also
    // when there is no memory for the picture or for the words about it. (A run that stayed open would
    // look like a program that hangs.)
    int code = kNoPicture;
    try {
        const bool saved = picture_.take(win_, shotPath_.c_str());
        if (!saved) {
            PROCESS_MEMORY_COUNTERS_EX mem{};
            mem.cb = sizeof(mem);
            K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem));
            const double megabytes = mem.PrivateUsage / 1048576.0;
            log(format(L"NO PICTURE: %s (this process has %.1f MB of its own)", picture_.problem(), megabytes));
        }
        const int ended = end();
        if (saved) code = ended;
    } catch (const std::exception&) {
        // (out of memory: the picture is not there, and the exit code says so)
    }
    PostQuitMessage(code);
}

void ScriptDriver::reportRescue() {
    const App& a = win_.app();
    if (!rescueFile_.empty()) {
        const bool drawn = picture_.take(win_, (rescueFile_ + L".png").c_str());
        size_t processes = 0, withWindows = 0;
        if (a.snap) {
            processes = a.snap->procs.size();
            for (auto& p : a.snap->procs)
                if (p.windowTitle) ++withWindows;
        }
        const HWND w = win_.hwnd();
        std::wstring text = L"inputDesktop=" + rescue::inputDesktopName() + L"\r\n";
        text += format(L"foreground=%d\r\nvisible=%d\r\nprocesses=%zu\r\n", GetForegroundWindow() == w ? 1 : 0,
                       IsWindowVisible(w) ? 1 : 0, processes);
        text += format(L"frames=%u\r\nscreenshot=%d\r\n", win_.frameStats().frames, drawn ? 1 : 0);
        text += L"windowDesktop=" + windowDesktop() + L"\r\n";
        text += format(L"processesWithWindows=%zu\r\n", withWindows);
        // Does the display really show this window? (-1: that cannot be told.)
        const OnScreen shown = win_.onScreenProbe();
        text += format(L"onScreen=%d\r\n", shown == OnScreen::Yes ? 1 : shown == OnScreen::No ? 0 : -1);
        if (Page* const p = win_.currentPage())
            text += L"page=" + std::wstring(p->name()) + L" " + describeProcesses(win_.processesPage()) + L"\r\n";
        writeText(rescueFile_, text, false);
    }
    win_.exitApp();
}

}   // namespace app::hooks
