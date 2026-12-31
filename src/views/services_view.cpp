// Services page: every Windows service (optionally drivers) with start/stop/restart and startup-type control.
#include "core/services.h"
#include "views/list_page.h"
#include "views/pages.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum SvcCol {
    SC_Name,
    SC_Display,
    SC_Status,
    SC_Startup,
    SC_Pid,
    SC_Account,
    SC_Group,
    SC_Description,
    SC_Path,
    SC_Type
};

// What a command is called while it is under way and when it is done.
struct CommandWords {
    const wchar_t *underWay, *done;
};
CommandWords wordsFor(ServiceCommand command) {
    switch (command) {
        case ServiceCommand::Start: return {L"Starting", L"Started"};
        case ServiceCommand::Stop: return {L"Stopping", L"Stopped"};
        case ServiceCommand::Restart: return {L"Restarting", L"Restarted"};
        case ServiceCommand::Pause: return {L"Pausing", L"Paused"};
        case ServiceCommand::Continue: return {L"Resuming", L"Resumed"};
    }
    return {L"", L""};
}

// A driver that is loaded while Windows starts, or one of which that is not known: with another
// start type Windows may not start again, and then nothing is left to change it back with.
bool startsWindows(const ServiceInfo& s) {
    return s.isDriver &&
           (s.startType == SERVICE_BOOT_START || s.startType == SERVICE_SYSTEM_START || !s.startTypeKnown());
}

// "Print Spooler (Spooler)", of a bounded length: a program chooses these names for its service.
std::wstring fullName(const ServiceInfo& s) {
    constexpr size_t kLongest = 120;
    std::wstring text =
        s.displayName.empty() || equalsI(s.displayName, s.name) ? s.name : s.displayName + L" (" + s.name + L")";
    if (text.size() > kLongest) text = text.substr(0, kLongest) + L"\u2026";
    return text;
}

// Windows' own console, by full path: a file called services.msc beside this program or in the
// current folder must not be the one that is opened, least of all with administrator rights. The
// program mmc.exe is named, and not just the document: a program can also be started from the rescue
// screen and while Explorer is not running, a document cannot.
void openServicesConsole(PageHost& host) {
    host.shellAction([] {
        const std::wstring system = windowsDir() + L"\\System32";
        return runCommand(L"\"" + system + L"\\mmc.exe\" \"" + system + L"\\services.msc\"", false, system);
    });
}

class ServicesPage : public ListPage {
public:
    explicit ServicesPage(const PageContext& context) : ListPage(context) {
        kind_ = tool<Segmented>();
        kind_->scriptId = L"services.kind";
        kind_->accessName = L"Show";
        kind_->options = {{L"Services", icon::Services, L"", L"services.services"},
                          {L"Drivers", icon::Module, L"Kernel and file-system drivers", L"services.drivers"}};
        kind_->onChange = [this](int i) {
            drivers_ = i == 1;
            grid_->table->accessName = kind_->options[(size_t)i].text;
            services_.clear();
            setEmptyText(L"Loading\u2026");
            grid_->setRows({});
            reload();
        };
        startBtn_ = tool<Button>(L"Start", icon::Play, Button::Style::Standard);
        startBtn_->onClick = [this] {
            commandSelected(ServiceCommand::Start);
        };
        startBtn_->scriptId = L"services.start";
        stopBtn_ = tool<Button>(L"Stop", icon::Stop, Button::Style::Standard);
        stopBtn_->onClick = [this] {
            commandSelected(ServiceCommand::Stop);
        };
        stopBtn_->scriptId = L"services.stop";
        restartBtn_ = tool<Button>(L"Restart", icon::Refresh, Button::Style::Standard);
        restartBtn_->onClick = [this] {
            commandSelected(ServiceCommand::Restart);
        };
        restartBtn_->scriptId = L"services.restart";
        consoleBtn_ = tool<Button>(L"", icon::OpenExternal, Button::Style::Subtle);
        consoleBtn_->tip = L"Open the Services management console";
        consoleBtn_->onClick = [this] {
            openServicesConsole(cx_.host);
        };
        consoleBtn_->scriptId = L"services.console";

        grid_->nameList(L"services.table", L"Services");
        grid_->setColumns({gridColumn(SC_Name, L"Name", 210), gridColumn(SC_Display, L"Display name", 260),
                           gridColumn(SC_Status, L"Status", 96), gridColumn(SC_Startup, L"Startup type", 170),
                           gridColumn(SC_Pid, L"PID", 66, Align::Right, true),
                           gridColumn(SC_Account, L"Log on as", 170), gridColumn(SC_Group, L"Group", 150),
                           gridColumn(SC_Description, L"Description", 420),
                           gridColumn(SC_Path, L"Binary path", 420, Align::Left, false, false),
                           gridColumn(SC_Type, L"Type", 130, Align::Left, false, false)});
        grid_->initialSort(SC_Name);
        grid_->keepLayout(setting::servicesColumns.name);
        setEmptyText(L"Loading\u2026");
        grid_->onSelection = [this] {
            syncButtons();
        };
        grid_->onContext = [this](const GridRow* row, int, Point pos) {
            menu(row, pos);
        };
        grid_->onActivate = [this](const GridRow& row) {
            const ServiceInfo* s = service(row);
            if (s && s->pid) cx_.host.goToProcess(s->pid);
        };
        grid_->onTooltip = [this](const GridRow& row, int col) -> std::wstring {
            const ServiceInfo* s = service(row);
            if (!s) return {};
            if (col == SC_Name || col == SC_Display)
                return s->description.empty() ? s->binaryPath : s->description + L"\n" + s->binaryPath;
            return {};
        };
        syncButtons();
    }

    const wchar_t* name() const override { return L"Services"; }
    wchar_t glyph() const override { return icon::Services; }
    std::wstring filterPlaceholder() const override { return L"Filter services   (name, description, account \u2026)"; }

    void onShown() override { reload(); }

    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        // Services start and stop behind our back (other tools, triggers), which is cheap to look
        // up; how they are configured hardly ever changes and is read again only now and then.
        if (!visible || read_.busy()) return;
        const double now = monotonicSeconds();
        if (now - lookedAt_ > kStatusEvery)
            read(now - fullAt_ > kFullEvery ? ServiceDetail::Full : ServiceDetail::Basic);
    }

    bool onCommand(const KeyEvent& e) override {
        if (e.vk == VK_F5) reload();
        return false;
    }

protected:
    std::wstring summary() const override {
        const wchar_t* noun = drivers_ ? L"drivers" : L"services";
        if (read_.overdue()) return format(L"Windows is not answering with the list of %s", noun);
        if (services_.empty()) return read_.busy() ? L"Loading\u2026" : L"";
        if (grid_->shown() != grid_->total()) return format(L"%d of %d %s", grid_->shown(), grid_->total(), noun);
        return format(L"%d %s, %d running", grid_->total(), noun, running_);
    }

private:
    static constexpr double kStatusEvery = 4.0, kFullEvery = 60.0;   // seconds between looks while the page is on show
    // What a command is for: one service, as it was listed when the command was chosen. It is found
    // again by its name, whatever is selected by the time the command runs.
    using Target = std::shared_ptr<const ServiceInfo>;

    const ServiceInfo* service(const GridRow& row) const {
        return row.data < services_.size() ? &services_[(size_t)row.data] : nullptr;
    }

    const ServiceInfo* selected() const {   // null also when several are: the commands are for one
        const GridRow* r = grid_->single();
        return r ? service(*r) : nullptr;
    }

    // ---------------------------------------------------------------- reading the list
    void setEmptyText(std::wstring noRows) {
        grid_->setEmptyText(std::move(noRows),
                            drivers_ ? L"No drivers match the filter" : L"No services match the filter");
    }

    void reload() { read(ServiceDetail::Full); }

    // Basic: only what changes while Windows runs, taken over into the list that is there.
    void read(ServiceDetail detail) {
        std::shared_ptr<void> ticket = read_.request();
        if (!ticket) return;
        cx_.work.run(
            alive_,
            [kinds = drivers_ ? ServiceKinds::Drivers : ServiceKinds::Services, detail] {
                return listServices(kinds, detail);
            },
            [this, ticket, detail, drivers = drivers_](ServiceList* list) {
                bool again = read_.arrived();
                lookedAt_ = monotonicSeconds();
                if (drivers != drivers_) {   // the view switched while this was being read
                    again = true;
                } else if (!list) {   // (said in the list only: a message every few seconds would be in the way)
                    setEmptyText(std::wstring(L"The list could not be read: ") + kNoMeans);
                    again = false;   // (the next look is only a few seconds away)
                } else if (detail == ServiceDetail::Full) {
                    fullAt_ = lookedAt_;
                    apply(*list);
                } else if (list->error == 0 && !applyStatus(list->items)) {   // services have come or gone
                    again = true;
                }
                if (again) reload();
            });
    }

    void apply(ServiceList& list) {
        setEmptyText(!list.message.empty() ? L"Windows gave no list: " + list.message
                                           : std::wstring(drivers_ ? L"No drivers" : L"No services"));
        services_ = std::move(list.items);
        rebuildRows();
    }

    // Takes over what can change by itself. False: these are not the services that are listed.
    bool applyStatus(const std::vector<ServiceInfo>& now) {
        if (now.size() != services_.size()) return false;
        std::unordered_map<std::wstring_view, const ServiceInfo*> byName;
        byName.reserve(now.size());
        for (const ServiceInfo& s : now)
            byName.emplace(s.name, &s);
        bool changed = false;
        for (ServiceInfo& s : services_) {
            const auto it = byName.find(s.name);
            if (it == byName.end()) return false;
            const ServiceInfo& is = *it->second;
            if (s.state == is.state && s.pid == is.pid && s.controlsAccepted == is.controlsAccepted &&
                s.type == is.type)
                continue;
            s.state = is.state;
            s.pid = is.pid;
            s.controlsAccepted = is.controlsAccepted;
            s.type = is.type;
            changed = true;
        }
        if (changed) rebuildRows();
        return true;
    }

    void rebuildRows() {
        std::vector<GridRow> rows;
        rows.reserve(services_.size());
        running_ = 0;
        for (size_t i = 0; i < services_.size(); ++i) {
            const ServiceInfo& s = services_[i];
            const bool running = s.state == SERVICE_RUNNING, stopped = s.state == SERVICE_STOPPED;
            if (running) ++running_;
            GridRow r;
            r.key = textKey(s.name);
            r.data = i;
            r.cells = {s.name,
                       s.displayName,
                       serviceStateName(s.state),
                       serviceStartTypeName(s.startType, s.delayedStart, s.triggerStart),
                       s.pid ? format(L"%u", s.pid) : L"",
                       s.account,
                       s.group,
                       s.description,
                       s.binaryPath,
                       serviceTypeName(s.type)};
            r.num(SC_Pid, s.pid ? (double)s.pid : -1.0);
            const Ink ink = running ? Ink::Good : stopped ? Ink::Faint : Ink::Warning;
            r.style(SC_Status).ink = ink;
            r.glyph = icon::Dot;
            r.glyphInk = ink;
            r.dim = stopped;
            rows.push_back(std::move(r));
        }
        grid_->setRows(std::move(rows));
        syncButtons();
        invalidate();
    }

    // ---------------------------------------------------------------- commands
    static bool accepts(const ServiceInfo& s, ServiceCommand command) {
        switch (command) {
            case ServiceCommand::Start: return s.state == SERVICE_STOPPED && s.startType != SERVICE_DISABLED;
            case ServiceCommand::Stop:
            case ServiceCommand::Restart:
                return s.state == SERVICE_RUNNING && (s.controlsAccepted & SERVICE_ACCEPT_STOP);
            case ServiceCommand::Pause:
                return s.state == SERVICE_RUNNING && (s.controlsAccepted & SERVICE_ACCEPT_PAUSE_CONTINUE);
            case ServiceCommand::Continue:
                return s.state == SERVICE_PAUSED && (s.controlsAccepted & SERVICE_ACCEPT_PAUSE_CONTINUE);
        }
        return false;
    }

    void syncButtons() {
        const ServiceInfo* s = selected();
        startBtn_->setEnabled(s && accepts(*s, ServiceCommand::Start));
        stopBtn_->setEnabled(s && accepts(*s, ServiceCommand::Stop));
        restartBtn_->setEnabled(s && accepts(*s, ServiceCommand::Restart));
    }

    // The same for a service of which only the key name is known; just that when it is not listed here.
    std::wstring fullNameOf(const std::wstring& name) const {
        const auto it = std::find_if(services_.begin(), services_.end(),
                                     [&](const ServiceInfo& s) { return equalsI(s.name, name); });
        return it == services_.end() ? name : fullName(*it);
    }

    void commandSelected(ServiceCommand command) {
        if (const ServiceInfo* s = selected()) request(std::make_shared<const ServiceInfo>(*s), command);
    }

    // Carries a command out, after asking when it stops more than the one service it is for: other
    // services that depend on it, or whatever a driver serves.
    void request(const Target& target, ServiceCommand command) {
        if (command != ServiceCommand::Stop && command != ServiceCommand::Restart) {
            run(target, command);
            return;
        }
        struct Inquiry {
            std::wstring refusal;
            std::vector<std::wstring> dependents;
            u32 error = 0;
        };
        cx_.work.run(
            alive_,
            [target] {
                Inquiry q;
                q.refusal = serviceRefusal(target->name);
                if (q.refusal.empty()) q.dependents = serviceActiveDependents(target->name, &q.error);
                return q;
            },
            [this, target, command](Inquiry* inquiry) {
                Window* w = window();
                if (!w) return;
                if (!inquiry) {
                    w->toast(target->name + L": " + kNoMeans, true);
                    return;
                }
                const Inquiry& q = *inquiry;
                if (!q.refusal.empty()) {
                    w->toast(q.refusal, true);
                    return;
                }
                if (q.dependents.empty() && !q.error && !target->isDriver) {
                    run(target, command);
                    return;
                }
                const bool stop = command == ServiceCommand::Stop;
                std::wstring text;
                if (!q.dependents.empty()) {
                    text =
                        stop ? L"These services depend on it and are stopped with it:\n"
                             : L"These services depend on it. They are stopped with it and started again afterwards:\n";
                    constexpr size_t kNamed = 12;
                    for (size_t i = 0; i < q.dependents.size() && i < kNamed; ++i)
                        text += L"\n    " + fullNameOf(q.dependents[i]);
                    if (q.dependents.size() > kNamed)
                        text += format(L"\n    \u2026 and %zu more", q.dependents.size() - kNamed);
                }
                if (q.error)
                    text +=
                        std::wstring(text.empty() ? L"" : L"\n\n") +
                        L"Windows did not name all the services that depend on it. Those that do are stopped with it.";
                if (target->isDriver)
                    text += std::wstring(text.empty() ? L"" : L"\n\n") +
                            L"This is a driver. The devices and programs that use it stop working while it is stopped.";
                showConfirm(*w, (stop ? L"Stop " : L"Restart ") + fullName(*target) + L"?", text,
                            stop ? L"Stop" : L"Restart", true,
                            whileAlive(alive_, [this, target, command] { run(target, command); }));
            });
    }

    void run(const Target& target, ServiceCommand command) {
        if (Window* w = window()) w->toast(format(L"%s %s\u2026", wordsFor(command).underWay, target->name.c_str()));
        cx_.work.run(
            alive_, [target, command] { return serviceControl(target->name, command); },
            [this, target, command](ServiceResult* result) {
                std::wstring done = format(L"%s %s", wordsFor(command).done, target->name.c_str());
                if (result && command == ServiceCommand::Stop && !result->stopped.empty())
                    done += format(L" and %zu service%s that depended on it", result->stopped.size(),
                                   result->stopped.size() == 1 ? L"" : L"s");
                report(*target, result, done);
                cx_.samples.refreshNow();
            });
    }

    // `result`: null when nobody can tell what has come of it.
    void report(const ServiceInfo& target, const ServiceResult* result, const std::wstring& done) {
        if (Window* w = window()) {
            if (!result)
                w->toast(target.name + L": " + kNoMeans, true);
            else if (result->ok())
                w->toast(done);
            else
                w->toast(target.name + L": " + result->message +
                             (result->accessDenied() && !cx_.run.elevated
                                  ? L"  Restart as administrator to change services."
                                  : L""),
                         true);
        }
        reload();
    }

    // Always asks first: the change outlives this session, and what it does shows at the next start.
    void requestStartType(const Target& target, u32 type, bool delayed) {
        if (startsWindows(*target) || (target->startType == type && target->delayedStart == delayed)) return;
        // Whether Windows needs the service only matters for a change that keeps it from starting:
        // the way back to Automatic stays open.
        const bool startsLess =
            type == SERVICE_DISABLED || (type == SERVICE_DEMAND_START && target->startType == SERVICE_AUTO_START);
        cx_.work.run(
            alive_, [target, startsLess] { return startsLess ? serviceRefusal(target->name) : std::wstring(); },
            [this, target, type, delayed](std::wstring* refusal) {
                Window* w = window();
                if (!w) return;
                if (!refusal)
                    w->toast(target->name + L": " + kNoMeans, true);
                else if (refusal->empty())
                    confirmStartType(*w, target, type, delayed);
                else
                    w->toast(*refusal, true);
            });
    }

    void confirmStartType(Window& w, const Target& target, u32 type, bool delayed) {
        const std::wstring from = target->startTypeKnown()
                                      ? serviceStartTypeName(target->startType, target->delayedStart, false)
                                      : std::wstring(L"unknown");
        const std::wstring to = serviceStartTypeName(type, delayed, false);
        const bool disables = type == SERVICE_DISABLED;
        std::wstring text = L"The startup type changes from " + from + L" to " + to + L".";
        if (disables)
            text += L" It can no longer be started, and neither can services that depend on it. It is not stopped now.";
        else if (type == SERVICE_DEMAND_START)
            text += L" It starts only on demand.";
        else
            text +=
                delayed ? L" It starts with Windows, a while after the other services." : L" It starts with Windows.";
        if (target->isDriver)
            text +=
                L"\n\nThis is a driver: with the wrong startup type, devices that use it may not work after a restart.";
        showConfirm(w, (disables ? L"Disable " : L"Change ") + fullName(*target) + L"?", text,
                    disables ? L"Disable" : L"Change", disables || target->isDriver,
                    whileAlive(alive_, [this, target, type, delayed, to] {
                        cx_.work.run(
                            alive_,
                            [target, type, delayed] { return serviceChangeStartType(target->name, type, delayed); },
                            [this, target, to](ServiceResult* result) {
                                report(*target, result, L"Startup type of " + target->name + L" changed to " + to);
                            });
                    }));
    }

    void addStartTypes(Menu& m, const Target& target) {
        if (startsWindows(*target)) {
            const std::wstring type = serviceStartTypeName(target->startType, false, false);
            m.add(L"Startup type: " + (type.empty() ? std::wstring(L"unknown") : type) + L" (not changed here)")
                .enable(false);
            return;
        }
        MenuItem& types = m.add(L"Startup type");
        const auto add = [&](const wchar_t* text, u32 type, bool delayed) {
            types.add(text, [this, target, type, delayed] { requestStartType(target, type, delayed); })
                .radioCheck(target->startType == type && target->delayedStart == delayed);
        };
        add(L"Automatic", SERVICE_AUTO_START, false);
        if (!target->isDriver) add(L"Automatic (delayed start)", SERVICE_AUTO_START, true);
        add(L"Manual", SERVICE_DEMAND_START, false);
        add(L"Disabled", SERVICE_DISABLED, false);
    }

    // The commands are for the row the menu was opened on, and hold a copy of what they need: the
    // list may be read again while the menu is open.
    void menu(const GridRow* row, Point pos) {
        Window* w = window();
        if (!w) return;
        Menu m;
        if (const ServiceInfo* s = row ? service(*row) : nullptr) {
            const Target target = std::make_shared<const ServiceInfo>(*s);
            if (grid_->selected().size() > 1) {   // several rows are marked: say which one this is about
                m.add(fullName(*target)).enable(false);
                m.sep();
            }
            const auto add = [&](const wchar_t* text, ServiceCommand command) {
                m.add(text, [this, target, command] { request(target, command); }).enable(accepts(*target, command));
            };
            add(L"Start", ServiceCommand::Start);
            add(L"Stop", ServiceCommand::Stop);
            add(L"Restart", ServiceCommand::Restart);
            if (target->controlsAccepted & SERVICE_ACCEPT_PAUSE_CONTINUE) {
                if (target->state == SERVICE_PAUSED)
                    add(L"Resume", ServiceCommand::Continue);
                else
                    add(L"Pause", ServiceCommand::Pause);
            }
            addStartTypes(m, target);
            m.sep();
            m.add(L"Go to process", [this, target] { cx_.host.goToProcess(target->pid); }).enable(target->pid != 0);
            addWebSearch(cx_, m, L"Search online", target->name + L" " + target->displayName + L" service");
            m.sep();
            m.add(L"Copy name", [this, target] { copyText(cx_, target->name, L"name"); });
            m.add(L"Copy binary path", [this, target] {
                 copyText(cx_, target->binaryPath, L"binary path");
             }).enable(!target->binaryPath.empty());
            m.add(L"Copy row\tCtrl+C", [this] { grid_->copySelection(); });
            m.sep();
        }
        m.add(L"Refresh\tF5", [this] { reload(); });
        m.add(L"Open Services console", [this] { openServicesConsole(cx_.host); });
        popupWhileAlive(alive_, m, *w, pos);
    }

    Segmented* kind_ = nullptr;
    Button *startBtn_ = nullptr, *stopBtn_ = nullptr, *restartBtn_ = nullptr, *consoleBtn_ = nullptr;
    std::vector<ServiceInfo> services_;
    int running_ = 0;
    bool drivers_ = false;
    BackgroundRead read_;
    double lookedAt_ = 0, fullAt_ = 0;   // when the list was last read or tried to be, and when in full
};

}   // namespace

std::unique_ptr<Page> makeServicesPage(const PageContext& cx) {
    return std::make_unique<ServicesPage>(cx);
}

}   // namespace app
