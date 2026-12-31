// Startup page: everything that launches at sign-in (Run keys, Startup folders, packaged apps,
// scheduled tasks), with enable/disable that Windows and Task Manager both honour.
#include "core/startup.h"
#include "views/list_page.h"
#include "views/pages.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum StartCol { ST_Name, ST_Status, ST_Publisher, ST_Kind, ST_Command, ST_Location, ST_Scope };

class StartupPage : public ListPage {
public:
    explicit StartupPage(const PageContext& context) : ListPage(context) {
        enableBtn_ = tool<Button>(L"Enable", icon::Accept, Button::Style::Standard);
        enableBtn_->onClick = [this] {
            toggleSelected(true);
        };
        disableBtn_ = tool<Button>(L"Disable", icon::Cancel, Button::Style::Standard);
        disableBtn_->onClick = [this] {
            toggleSelected(false);
        };
        windowsBtn_ = tool<Button>(L"Windows' own tasks", icon::Clock, Button::Style::Standard);
        windowsBtn_->tip = L"Also show the scheduled tasks that belong to Windows";
        windowsBtn_->onClick = [this] {
            showWindowsTasks(!windowsTasks_);
        };
        refreshBtn_ = tool<Button>(L"", icon::Refresh, Button::Style::Subtle);
        refreshBtn_->tip = L"Reload  (F5)";
        refreshBtn_->onClick = [this] {
            reload();
        };
        enableBtn_->scriptId = L"startup.enable";
        disableBtn_->scriptId = L"startup.disable";
        windowsBtn_->scriptId = L"startup.windows";
        refreshBtn_->scriptId = L"startup.refresh";

        grid_->nameList(L"startup.table", L"Startup entries");
        grid_->setColumns({gridColumn(ST_Name, L"Name", 250), gridColumn(ST_Status, L"Status", 96),
                           gridColumn(ST_Publisher, L"Publisher", 200), gridColumn(ST_Kind, L"Source", 120),
                           gridColumn(ST_Command, L"Command", 420), gridColumn(ST_Location, L"Location", 340),
                           gridColumn(ST_Scope, L"Applies to", 100)});
        grid_->stretchColumn(ST_Command);
        grid_->initialSort(ST_Name);
        grid_->keepLayout(setting::startupColumns.name);
        grid_->setEmptyText(L"Loading\u2026", kNoneMatch);
        grid_->onSelection = [this] {
            syncButtons();
        };
        grid_->onContext = [this](const GridRow* row, int, Point pos) {
            menu(row, pos);
        };
        grid_->onActivate = [this](const GridRow& row) {
            if (const StartupItem* it = item(row))
                cx_.host.shellAction([path = it->imagePath] { return openFileLocation(path); });
        };
        syncButtons();
    }

    const wchar_t* name() const override { return L"Startup"; }
    wchar_t glyph() const override { return icon::Startup; }
    std::wstring filterPlaceholder() const override { return L"Filter startup entries"; }

    void onShown() override { reload(); }

    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        // Publisher names and icons arrive one by one (and icons once more on a display with another
        // scale); the rows are only built again when there is something else to show.
        if (!visible) return;
        const auto changed = [&files = cx_.files](const ShownFile& f) {
            return files.facts(f.path).loaded != f.loaded || files.icon(f.path) != f.icon;
        };
        if (std::any_of(shownFiles_.begin(), shownFiles_.end(), changed)) rebuildRows();
    }

    bool onCommand(const KeyEvent& e) override {
        if (e.vk == VK_F5) reload();
        return false;
    }

protected:
    std::wstring summary() const override {
        if (read_.overdue()) return L"Windows is not answering with the list of startup entries";
        if (list_.items.empty()) return read_.busy() ? L"Loading\u2026" : L"";
        const auto on = std::count_if(list_.items.begin(), list_.items.end(),
                                      [this](const StartupItem& i) { return listed(i) && i.enabled; });
        const auto leftOut =
            std::count_if(list_.items.begin(), list_.items.end(), [this](const StartupItem& i) { return !listed(i); });
        std::wstring s = format(L"%d entries, %d enabled", (int)(list_.items.size() - (size_t)leftOut), (int)on);
        if (leftOut) s += format(L"   (%d of Windows' own tasks not shown)", (int)leftOut);
        if (list_.biosMs) s += L"      Last BIOS time: " + fmtNumber(list_.biosMs / 1000.0, 1) + L" s";
        return s;
    }

private:
    static constexpr wchar_t kNoneMatch[] = L"No startup entries match the filter";

    struct Listing {
        std::vector<StartupItem> items;
        u32 biosMs = 0;
    };
    struct ShownFile {   // what was known about a program file when the rows were built
        std::wstring path;
        int icon = 0;
        bool loaded = false;
    };
    // What a command is for: one entry, as it was listed when the command was chosen, whatever is
    // selected by the time the command runs.
    using Target = std::shared_ptr<const StartupItem>;

    const StartupItem* item(const GridRow& row) const {
        return row.data < list_.items.size() ? &list_.items[(size_t)row.data] : nullptr;
    }

    void reload() {
        std::shared_ptr<void> ticket = read_.request();
        if (!ticket) return;
        cx_.work.run(
            alive_, [] { return Listing{enumStartupItemsAndWindowsTasks(), lastBiosTimeMs()}; },
            [this, ticket](Listing* list) {
                const bool again = read_.arrived();
                if (!list) {
                    grid_->setEmptyText(std::wstring(L"The list could not be read: ") + kNoMeans, kNoneMatch);
                    if (Window* w = window()) w->toast(kNoMeans, true);
                    return;
                }
                list_ = std::move(*list);
                grid_->setEmptyText(L"No startup entries", kNoneMatch);
                rebuildRows();
                if (again) reload();
            });
    }

    // The tasks that are a part of Windows are dozens, and none of them is a program somebody has
    // installed: they are listed on request, and counted otherwise.
    bool listed(const StartupItem& it) const { return windowsTasks_ || !it.partOfWindows; }

    void showWindowsTasks(bool on) {
        windowsTasks_ = on;
        windowsBtn_->setChecked(on);
        rebuildRows();
    }

    static const wchar_t* sourceName(StartupItem::Source s) {
        switch (s) {
            case StartupItem::Source::RegistryRun: return L"Registry";
            case StartupItem::Source::RegistryRunOnce: return L"Registry (once)";
            case StartupItem::Source::StartupFolder: return L"Startup folder";
            case StartupItem::Source::ScheduledTask: return L"Scheduled task";
            case StartupItem::Source::PackagedApp: return L"Packaged app";
        }
        return L"";
    }

    void rebuildRows() {
        std::vector<GridRow> rows;
        rows.reserve(list_.items.size());
        shownFiles_.clear();
        for (size_t i = 0; i < list_.items.size(); ++i) {
            const StartupItem& it = list_.items[i];
            if (!listed(it)) continue;
            GridRow r;
            r.key = textKey(it.location + L"|" + it.name);
            r.data = i;
            std::wstring publisher;
            if (!it.imagePath.empty()) {
                const FileFacts& ff = cx_.files.facts(it.imagePath);
                publisher = ff.company;
                r.image = cx_.files.icon(it.imagePath);
                shownFiles_.push_back({it.imagePath, r.image, ff.loaded});
            }
            r.cells = {it.name,
                       it.enabled ? L"Enabled" : L"Disabled",
                       publisher,
                       sourceName(it.source),
                       it.command,
                       it.location,
                       it.allUsers          ? std::wstring(L"All users")
                       : it.account.empty() ? std::wstring(L"This user")
                                            : it.account};
            r.style(ST_Status).ink = it.enabled ? Ink::Good : Ink::Faint;
            r.dim = !it.enabled;
            rows.push_back(std::move(r));
        }
        grid_->setRows(std::move(rows));
        syncButtons();
        invalidate();
    }

    // ---------------------------------------------------------------- enabling and disabling
    // One change at a time: two for the same entry could overtake each other.
    bool canToggle(const StartupItem& it, bool enable) const {
        return it.canToggle && it.enabled != enable && !change_.busy();
    }

    const StartupItem* selected() const {   // null also when several are: the commands are for one
        const GridRow* r = grid_->single();
        return r ? item(*r) : nullptr;
    }

    void syncButtons() {
        const StartupItem* it = selected();
        enableBtn_->setEnabled(it && canToggle(*it, true));
        disableBtn_->setEnabled(it && canToggle(*it, false));
    }

    void toggleSelected(bool enable) {
        if (const StartupItem* it = selected()) toggle(std::make_shared<const StartupItem>(*it), enable);
    }

    void toggle(const Target& target, bool enable) {
        std::shared_ptr<void> ticket = change_.request();
        if (!ticket) return;
        cx_.work.run(
            alive_, [target, enable] { return setStartupEnabled(*target, enable); },
            [this, ticket, target, enable](std::wstring* error) {
                change_.arrived();
                if (Window* w = window()) {
                    if (!error)
                        w->toast(target->name + L": " + kNoMeans, true);
                    else if (error->empty())
                        w->toast((enable ? L"Enabled " : L"Disabled ") + target->name);
                    else
                        w->toast(
                            target->name + L": " + *error +
                                (target->needsElevation ? L"  Switching this entry needs administrator rights." : L""),
                            true);
                }
                syncButtons();
                reload();
            });
        syncButtons();   // (off while the change is under way)
    }

    // The commands are for the row the menu was opened on, and hold a copy of what they need: the
    // list may be read again while the menu is open.
    void menu(const GridRow* row, Point pos) {
        Window* w = window();
        if (!w) return;
        Menu m;
        if (const StartupItem* it = row ? item(*row) : nullptr) {
            const Target target = std::make_shared<const StartupItem>(*it);
            if (grid_->selected().size() > 1) {   // several rows are marked: say which one this is about
                m.add(target->name).enable(false);
                m.sep();
            }
            m.add(L"Enable", [this, target] { toggle(target, true); }).enable(canToggle(*target, true));
            m.add(L"Disable", [this, target] { toggle(target, false); }).enable(canToggle(*target, false));
            m.sep();
            const bool hasFile = !target->imagePath.empty();
            m.add(L"Open file location", [this, target] {
                 cx_.host.shellAction([target] { return openFileLocation(target->imagePath); });
             }).enable(hasFile);
            m.add(L"File properties", [this, target, hw = w->hwnd()] {
                 cx_.host.shellAction([target, hw] { return openFileProperties(target->imagePath, hw); });
             }).enable(hasFile);
            addWebSearch(cx_, m, L"Search online", target->name + L" startup");
            m.sep();
            m.add(L"Copy command", [this, target] { copyText(cx_, target->command, L"command"); });
            m.add(L"Copy row\tCtrl+C", [this] { grid_->copySelection(); });
            m.sep();
        }
        m.add(L"Refresh\tF5", [this] { reload(); });
        m.add(L"Show Windows' own tasks", [this] { showWindowsTasks(!windowsTasks_); }).check(windowsTasks_);
        popupWhileAlive(alive_, m, *w, pos);
    }

    Button *enableBtn_ = nullptr, *disableBtn_ = nullptr, *windowsBtn_ = nullptr, *refreshBtn_ = nullptr;
    Listing list_;
    bool windowsTasks_ = false;   // the tasks that are a part of Windows are listed as well
    BackgroundRead read_, change_;
    std::vector<ShownFile> shownFiles_;
};

}   // namespace

std::unique_ptr<Page> makeStartupPage(const PageContext& cx) {
    return std::make_unique<StartupPage>(cx);
}

}   // namespace app
