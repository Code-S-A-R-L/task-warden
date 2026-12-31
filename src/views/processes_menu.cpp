// Processes page: its keys and menus, and the actions behind them.
//
// A menu stays open for as long as the user likes, while new samples arrive and rows move, appear
// and go. So every item takes along what it is for - processes by reference, rows by key - and
// nothing looks a row number or a pointer into a sample up again later.
#include "core/process_launch.h"
#include "views/page_parts.h"
#include "views/proc_model.h"
#include "views/process_dialogs.h"
#include "views/processes_view.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr size_t kLongestQuoted = 400;   // of a command line, in a question

// Why a process cannot be restarted by ending it and starting its program again; null when it can.
const wchar_t* whyNotRestartable(const ProcRow& p) {
    if (p.pid() == GetCurrentProcessId()) return L"that is Task Warden itself";
    if (p.flags & PF_Critical) return L"Windows cannot run without it";
    if (p.flags & PF_Protected) return L"Windows protects it";
    if (p.flags & PF_ServiceHost) return L"it runs services, which the Services page restarts properly";
    if (p.flags & PF_Packaged) return L"it is a packaged app, which Windows starts in a way of its own";
    if (p.flags & PF_Pseudo) return L"it is not a program";
    if (p.id->path.empty()) return L"its program file is not known";
    return nullptr;
}

void closeWindowsOf(const PageContext& cx, const std::vector<ActionTarget>& targets) {
    struct Outcome {
        int asked = 0;
        std::wstring error;   // the first one, with the name of the process
    };
    cx.work.run(
        [targets] {
            Outcome o;
            for (const ActionTarget& t : targets) {
                const action::CloseRequest request = action::closeWindows(t.ref);
                o.asked += request.asked;
                if (o.error.empty() && !request.result.ok()) o.error = t.name + L": " + request.result.text;
            }
            return o;
        },
        [&host = cx.host](Outcome* o) {
            if (!o)
                host.say(std::wstring(L"Could not ask any window to close: ") + kNoMeans, true);
            else if (!o->error.empty())
                host.say(L"Could not ask every window to close. " + o->error, true);
            else if (o->asked)
                host.say(format(L"Asked %d window%s to close", o->asked, o->asked == 1 ? L"" : L"s"));
            else
                host.say(L"No windows to close; use End task instead", true);
        });
}

void bringToFront(const PageContext& cx, const ActionTarget& target) {
    cx.work.run([ref = target.ref] { return bringProcessToFront(ref); },
                [&host = cx.host, name = target.name](bool* ok) {
                    if (!ok || !*ok) host.say(L"Could not bring " + name + L" to the front", true);
                });
}

void saveDump(const PageContext& cx, const ActionTarget& target, bool full) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    std::wstring base = target.name;
    if (const size_t dot = base.rfind(L'.'); dot != std::wstring::npos) base.resize(dot);
    const std::wstring name = format(L"%s_%u_%04d%02d%02d_%02d%02d%02d.dmp", base.c_str(), target.ref.pid, now.wYear,
                                     now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    cx.host.pickSaveFile(SaveAs{L"Save process dump", name, L"Dump files", L"dmp"}, [&cx, ref = target.ref,
                                                                                     full](const std::wstring& file) {
        cx.host.say(L"Writing dump\u2026");
        struct Outcome {
            std::wstring error, note;
        };
        cx.work.run(
            [ref, file, full] {
                Outcome o;
                o.error = action::writeDump(ref, file, full, &o.note).text;
                return o;
            },
            [&host = cx.host, file](Outcome* o) {
                if (o && o->error.empty())
                    host.say(L"Dump written to " + file + (o->note.empty() ? L"" : L". " + o->note));
                else
                    host.say(L"Dump failed: " + (o ? o->error : std::wstring(kNoMeans)), true);
            });
    });
}

// Asked by the hashing of a large file after every piece of it: says how far it has got now and then,
// and gives up when the program is ending.
class HashingWatch {
public:
    HashingWatch(std::shared_ptr<Executor> executor, PageHost& host, std::wstring file)
        : executor_(std::move(executor)), host_(host), file_(std::move(file)), saidAt_(monotonicSeconds()) {}
    bool operator()(u64 done, u64 size) {
        if (executor_->ending()) return false;
        constexpr double kEvery = 2.0;   // seconds
        const double now = monotonicSeconds();
        if (!size || now - saidAt_ < kEvery) return true;
        saidAt_ = now;
        try {
            executor_->onWindowThread(
                [&host = host_, text = L"Hashing " + file_ + L"\u2026  " +
                                       fmtPercent(100.0 * (double)done / (double)size, 0)] { host.say(text); });
        } catch (const std::bad_alloc&) {   // (then it is not said)
        }
        return true;
    }

private:
    std::shared_ptr<Executor> executor_;
    PageHost& host_;   // used on the window's thread only
    std::wstring file_;
    double saidAt_;
};

void lookUpOnVirusTotal(const PageContext& cx, const std::wstring& path) {
    cx.host.say(L"Hashing " + baseName(path) + L"\u2026");
    struct Hash {
        bool ok = false;
        std::wstring hex;
    };
    cx.work.run(
        [path, watch = HashingWatch(cx.work.executor(), cx.host, baseName(path))] {
            Hash h;
            h.ok = sha256File(path, h.hex, watch);
            return h;
        },
        [&host = cx.host](Hash* h) {
            if (!h || !h->ok) {
                host.say(L"Could not hash the file", true);
                return;
            }
            host.shellAction(
                [hex = h->hex] { return launch::openAddress(L"https://www.virustotal.com/gui/file/" + hex).text; });
        });
}

}   // namespace

// ================================================================ keys
bool ProcessesPage::charTyped(wchar_t ch) {
    return typeToFilter(cx_, ch);
}

bool ProcessesPage::keyDown(const KeyEvent& e) {
    switch (e.vk) {
        case VK_DELETE: endSelected(e.mods.shift); return true;
        case VK_RIGHT:   // with Ctrl: every row, not only the one the keyboard is on
        case VK_LEFT:
            if (e.mods.ctrl && !e.mods.alt && !e.mods.shift && mode_ != Mode::List) {
                openAll(e.vk == VK_RIGHT);
                return true;
            }
            break;
        case 'C':
            if (e.mods.ctrl && e.mods.shift) {
                copyImagePath();
                return true;
            }
            break;
    }
    return false;
}

// Is the keyboard in the process list (and not, say, in the details pane, whose own lists have
// their own meaning for a key)?
bool ProcessesPage::focusInList() const {
    const Window* w = window();
    const Widget* focus = w ? w->focus() : nullptr;
    return !focus || focus == table_;
}

bool ProcessesPage::onCommand(const KeyEvent& e) {
    // Delete ends what is selected in the process list - only while the list is where the keyboard
    // is. Pressed in the details pane it must not end the process whose details are being read.
    if (e.vk == VK_DELETE && focusInList()) {
        endSelected(e.mods.shift);
        return true;
    }
    return false;
}

void ProcessesPage::copyImagePath() {
    const auto selected = selectedProcesses();
    if (selected.size() == 1)
        copyText(cx_, selected[0]->id->path, L"image path");
    else
        cx_.host.say(L"Select one process to copy its image path", true);
}

// ================================================================ ending
void ProcessesPage::endSelected(bool wholeTree) {
    std::vector<ProcRef> chosen;
    for (const ProcRow* p : selectedProcesses())
        if (!ending_.count(p->key())) chosen.push_back(p->ref());
    if (!chosen.empty()) end(std::move(chosen), wholeTree);
}

void ProcessesPage::end(std::vector<ProcRef> chosen, bool wholeTree) {
    EndRequest request;
    request.chosen = std::move(chosen);
    request.wholeTree = wholeTree;
    // Ending programs that resist takes seconds. Meanwhile "End task" is off for them, and on for
    // everything else.
    request.started = [this, token = std::weak_ptr<bool>(alive_)](const std::vector<ActionTarget>& targets) {
        const auto live = token.lock();
        if (!live || !*live) return;
        for (const ActionTarget& t : targets)
            ending_.insert(t.key);
        updateToolbar();
    };
    request.finished = [this, token = std::weak_ptr<bool>(alive_)](const std::vector<ActionTarget>& targets) {
        const auto live = token.lock();
        if (!live || !*live) return;
        for (const ActionTarget& t : targets)
            ending_.erase(t.key);
        updateToolbar();
    };
    requestEnd(cx_, std::move(request));
}

// ================================================================ other actions
void ProcessesPage::askForRestart(const ProcRow& p) {
    Window* w = window();
    if (!w) return;
    if (const wchar_t* why = whyNotRestartable(p)) {
        w->toast(format(L"%s cannot be restarted: %s", p.id->name.c_str(), why), true);
        return;
    }
    const ProcRef ref = p.ref();
    const std::wstring name = p.id->name, path = p.id->path, command = p.id->commandLine;
    showConfirm(*w, format(L"Restart %s?", name.c_str()),
                format(L"%s (PID %u) will be ended and started again, as the same user and with the same rights. "
                       L"Unsaved data in it will be lost.\n\n",
                       name.c_str(), ref.pid) +
                    shortened(path, kLongestQuoted) + L"\n\n" +
                    (command.empty() ? std::wstring(L"(no arguments)") : shortened(command, kLongestQuoted)),
                L"Restart", true, [&cx = cx_, ref, name, path, command] {
                    // The question may have been open for a while.
                    const auto& snap = cx.samples.latest();
                    const ProcRow* now = snap ? findProcess(*snap, ref) : nullptr;
                    const wchar_t* why = now ? whyNotRestartable(*now) : L"it has already exited";
                    if (why) {
                        cx.host.say(format(L"%s cannot be restarted: %s", name.c_str(), why), true);
                        return;
                    }
                    cx.work.run([ref, path, command] { return restartProcess(ref, path, command); },
                                [&cx, name](std::wstring* error) {
                                    cx.samples.refreshNow();
                                    if (error && error->empty())
                                        cx.host.say(L"Restarted " + name);
                                    else
                                        cx.host.say(L"Restart of " + name + L" failed: " +
                                                        (error ? *error : std::wstring(kNoMeans)),
                                                    true);
                                });
                });
}

void ProcessesPage::setPriority(std::vector<ActionTarget> targets, u32 priorityClass) {
    Window* w = window();
    if (!w || targets.empty()) return;
    const std::wstring list = listedTargets(targets);
    auto run = [&cx = cx_, targets = std::move(targets), priorityClass] {
        actOnEach(
            cx, targets, [priorityClass](const ProcRef& ref) { return setProcessPriority(ref, priorityClass); },
            [priorityClass](int) { return format(L"Priority set to %s", priorityClassName(priorityClass)); },
            L"Could not change priority of ");
    };
    if (priorityClass != REALTIME_PRIORITY_CLASS) {
        run();
        return;
    }
    showConfirm(*w, L"Set realtime priority?",
                L"A busy program with realtime priority can make the computer stop responding." + list, L"Set realtime",
                true, run);
}

// ================================================================ menus
void ProcessesPage::showOptionsMenu() {
    Window* w = window();
    if (!w) return;
    const Point below{moreBtn_->bounds.x, moreBtn_->bounds.b() + 2};
    Menu m;
    m.add(L"Expand all\tCtrl+Right", [this] { openAll(true); }).enable(mode_ != Mode::List);
    m.add(L"Collapse all\tCtrl+Left", [this] { openAll(false); }).enable(mode_ != Mode::List);
    m.sep();
    m.add(L"Subtree totals: on collapsed rows, and for sorting",
          [this] {
              subtreeTotals_ = !subtreeTotals_;
              rebuild();
          })
        .check(subtreeTotals_)
        .enable(mode_ == Mode::Tree);
    m.add(L"Clear sorting (creation order)", [this] {
         table_->sortColumn = -1;
         cx_.settings.set(setting::processesColumns, table_->saveLayout());
         rebuild();
     }).enable(table_->sortColumn >= 0);
    m.sep();
    m.add(L"Choose columns\u2026", [this, below] { table_->showColumnMenu(below); });
    m.add(L"Auto-fit columns", [this] { table_->autoFitAll(); });
    m.add(L"Reset columns to default", [this] {
        if (table_->onResetColumns) table_->onResetColumns();
    });
    m.sep();
    m.add(L"What the filter understands\u2026", [w] { showMessage(*w, L"Filtering processes", ProcFilter::help()); });
    popupWhileAlive(alive_, m, *w, below);
}

// What can be done to the selected processes, one or many.
void ProcessesPage::addActions(Menu& m, const std::vector<const ProcRow*>& selected) {
    const size_t n = selected.size();
    const ProcRow* one = n == 1 ? selected[0] : nullptr;
    const std::vector<ActionTarget> targets = targetsOf(selected);
    const std::vector<ProcRef> refs = refsOf(targets);
    auto all = [&](u32 flag) {
        return std::all_of(selected.begin(), selected.end(), [&](const ProcRow* p) { return (p->flags & flag) != 0; });
    };
    auto any = [&](u32 flag) {
        return std::any_of(selected.begin(), selected.end(), [&](const ProcRow* p) { return (p->flags & flag) != 0; });
    };

    m.add(n > 1 ? format(L"End %zu processes\tDel", n) : L"End task\tDel", [this, refs] {
         end(refs, false);
     }).named(L"process.end");
    m.add(L"End process tree\tShift+Del", [this, refs] { end(refs, true); }).named(L"process.endtree");
    m.add(L"Close gracefully", [this, targets] { closeWindowsOf(cx_, targets); }).enable(any(PF_HasWindow));
    m.add(L"Restart", [this, refs] {
         const auto& snap = list_->snapshot();
         if (const ProcRow* p = snap ? findProcess(*snap, refs[0]) : nullptr)
             askForRestart(*p);
         else
             cx_.host.say(L"That has already exited", true);
     }).enable(one != nullptr);
    m.sep();
    if (!all(PF_Suspended)) m.add(L"Suspend", [this, refs] { requestSuspend(cx_, refs); });
    if (any(PF_Suspended)) {
        m.add(L"Resume", [this, targets] {
            actOnEach(
                cx_, targets, resumeProcess,
                [](int count) { return format(L"Resumed %d process%s", count, count == 1 ? L"" : L"es"); },
                L"Could not resume ");
        });
    }
    // Checked when it is on for all of them: the check mark says what a click will undo.
    const bool efficient = all(PF_Efficiency);
    m.add(L"Efficiency mode", [this, targets, on = !efficient] {
         actOnEach(
             cx_, targets, [on](const ProcRef& ref) { return setEfficiencyMode(ref, on); },
             [on](int) { return std::wstring(on ? L"Efficiency mode on" : L"Efficiency mode off"); },
             L"Could not change efficiency mode of ");
     }).check(efficient);
    MenuItem& priority = m.add(L"Set priority");
    for (u32 cls : {REALTIME_PRIORITY_CLASS, HIGH_PRIORITY_CLASS, ABOVE_NORMAL_PRIORITY_CLASS, NORMAL_PRIORITY_CLASS,
                    BELOW_NORMAL_PRIORITY_CLASS, IDLE_PRIORITY_CLASS})
        priority.add(priorityClassName(cls), [this, targets, cls] { setPriority(targets, cls); })
            .radioCheck(one && one->priorityClass == cls);
    m.add(L"Set affinity\u2026", [this, target = targets[0]] {
         requestAffinityDialog(cx_, target);
     }).enable(one != nullptr);
    m.add(L"Trim working set", [this, targets] {
        actOnEach(
            cx_, targets, trimWorkingSet,
            [](int count) {
                return format(L"Trimmed the working set of %d process%s", count, count == 1 ? L"" : L"es");
            },
            L"Could not trim ");
    });
    MenuItem& dump = m.add(L"Create dump file");
    dump.enabled = one != nullptr;
    dump.add(L"Minidump\u2026", [this, target = targets[0]] { saveDump(cx_, target, false); });
    dump.add(L"Full dump\u2026", [this, target = targets[0]] { saveDump(cx_, target, true); });
}

// Where to go from one process: its windows, services, parent and program file.
void ProcessesPage::addProgramActions(Menu& m, const ProcRow& p) {
    const std::wstring path = p.id->path, name = p.id->name;
    m.add(L"Bring to front", [this, target = targetOf(p)] {
         bringToFront(cx_, target);
     }).enable((p.flags & PF_HasWindow) != 0);
    if (p.services && !p.services->empty()) {
        MenuItem& services = m.add(L"Go to service");
        for (const std::wstring& s : *p.services)
            services.add(s, [this, s] { cx_.host.goToService(s); });
    }
    const auto& snap = list_->snapshot();
    if (const ProcRow* parent = snap ? snap->parentOf(p) : nullptr) {
        m.add(format(L"Go to parent  (PID %u)", parent->pid()), [this, ref = parent->ref()] {
            const auto& now = list_->snapshot();
            if (now && findProcess(*now, ref))
                selectPid(ref.pid);
            else
                cx_.host.say(L"The parent has already exited", true);
        });
    }
    HWND owner = window() ? window()->hwnd() : nullptr;
    m.add(L"Open file location", [this, path] {
         cx_.host.shellAction([path] { return openFileLocation(path); });
     }).enable(!path.empty());
    m.add(L"File properties", [this, path, owner] {
         cx_.host.shellAction([path, owner] { return openFileProperties(path, owner); });
     }).enable(!path.empty());
    addWebSearch(cx_, m, L"Search online", name);
    m.add(L"Look up on VirusTotal (by hash)", [this, path] { lookUpOnVirusTotal(cx_, path); }).enable(!path.empty());
}

void ProcessesPage::addCopyMenu(Menu& m, const std::vector<const ProcRow*>& selected) {
    MenuItem& copy = m.add(L"Copy");
    if (selected.size() == 1) {
        const ProcIdentity& id = *selected[0]->id;
        auto put = [this, &copy](const wchar_t* label, const std::wstring& text, const wchar_t* what) {
            copy.add(label, [this, text, what] { copyText(cx_, text, what); }).enable(!text.empty());
        };
        put(L"Name", id.name, L"name");
        put(L"PID", format(L"%u", id.pid), L"PID");
        put(L"Image path\tCtrl+Shift+C", id.path, L"image path");
        put(L"Command line", id.commandLine, L"command line");
        copy.sep();
    }
    copy.add(selected.size() > 1 ? L"Selected rows\tCtrl+C" : L"Row\tCtrl+C", [this] { table_->copySelection(); });
}

void ProcessesPage::contextMenu(int row, int, Point pos) {
    Window* w = window();
    if (!w) return;
    Menu m;
    const ProcListModel::Row* r = list_->rowAt(row);
    const auto selected = selectedProcesses();
    if (r && r->kind == ProcListModel::RowKind::Section) {
        m.add(r->expanded ? L"Collapse" : L"Expand", [this, key = r->key] { toggleExpand(rowOfKey(key)); });
        m.add(L"Expand all", [this] { openAll(true); });
        m.add(L"Collapse all", [this] { openAll(false); });
    } else if (r && !selected.empty()) {
        addActions(m, selected);
        m.sep();
        if (selected.size() == 1) {
            addProgramActions(m, *selected[0]);
            m.sep();
        }
        addCopyMenu(m, selected);
        if (!detailsVisible_ && focusedProcess()) {
            m.sep();
            m.add(L"Show details\tEnter", [this] { setDetailsVisible(true); }).makeDefault();
        }
    } else {
        m.add(L"Run new task\u2026\tCtrl+N", [this] { cx_.host.runNewTask(); });
        m.add(L"Refresh now\tF5", [this] { cx_.samples.refreshNow(); });
        m.sep();
        m.add(L"Expand all", [this] { openAll(true); }).enable(mode_ != Mode::List);
        m.add(L"Collapse all", [this] { openAll(false); }).enable(mode_ != Mode::List);
    }
    popupWhileAlive(alive_, m, *w, pos);
}

}   // namespace app
