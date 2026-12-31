// Find page: "what has this open?" Searches every process for handles (files, registry keys,
// mutexes ...) or loaded modules by name, and asks the Restart Manager who is locking a file.
#include "core/procdetail.h"
#include "views/list_page.h"
#include "views/pages.h"
#include "views/proc_actions.h"
#include "views/proc_info.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

// The settings file keeps the column layout under these numbers: a new column gets the next free
// one, and none is ever given to another column.
enum class FindCol : int { Process = 0, Pid = 1, Type = 2, Name = 3, Handle = 4, User = 5 };
constexpr int columnId(FindCol c) {
    return static_cast<int>(c);
}

// Kept in the settings file as a number, too.
enum class FindMode : int { Handles = 0, Modules = 1, Locks = 2, Count = 3 };
FindMode modeFrom(int number) {
    return number >= 0 && number < static_cast<int>(FindMode::Count) ? static_cast<FindMode>(number)
                                                                     : FindMode::Handles;
}

// A search such as ":\" finds nearly every open file on the computer. Nobody reads that many
// lines: the list ends here and says so.
constexpr size_t kMostHits = 5000;
constexpr size_t kShortestText = 2;

enum class HitKind : u8 { Handle, Module, FileLock };
struct Hit {
    HitKind kind = HitKind::Handle;
    std::wstring name;   // what was found: the object, the module's file, the locked file
    HandleInfo handle;   // Handle: as it was listed, which is what "Close handle" must still find
    // Whose it is. The creation time is there when the search saw it, or when the process was running
    // before the search began. Without it the id may have changed hands during the search.
    ActionTarget owner;
    bool identified() const { return owner.ref.created != 0; }
};

struct Query {
    FindMode mode = FindMode::Handles;
    std::wstring text;
    bool elevated = false;   // it is asked with administrator rights: there are none left to try
};

struct Progress {
    std::atomic<size_t> done{0}, total{0};
};

struct Findings {
    std::vector<Hit> hits;
    std::vector<GridRow> rows;   // one per hit; GridRow::data is the index of the hit
    bool cut = false;            // there was more
    std::wstring error;          // why nothing was found, when that is not the answer
    std::wstring incomplete;     // what could not be looked at
};

// ================================================================ searching (on a worker)
// `who`: whose it is, with the creation time if the search has seen it. The sample is from before the
// search: when the id has gone to another program since, it knows only the one that had it then.
void addHit(Findings& out, const Snapshot& s, Hit hit, const ProcRef& who, const std::wstring& type,
            const std::wstring& number) {
    const ProcRow* p = who.created ? findProcess(s, who) : s.find(who.pid);
    if (p)
        hit.owner = targetOf(*p);
    else
        hit.owner.ref = who;
    GridRow& r = out.rows.emplace_back();
    r.key = out.rows.size();
    r.data = out.hits.size();
    r.cells = {p ? p->id->name : format(L"(PID %u)", who.pid),
               format(L"%u", who.pid),
               type,
               hit.name,
               number,
               p ? p->id->user : std::wstring()};
    r.num(columnId(FindCol::Pid), who.pid);
    out.hits.push_back(std::move(hit));
}

// Takes over how a search went.
void note(Findings& out, InspectResult how) {
    out.error = std::move(how.message);
    out.incomplete = std::move(how.incomplete);
}

void findHandles(const Query& query, const Snapshot& s, Progress& progress, const std::function<bool()>& stop,
                 Findings& out) {
    HandleQuery q;
    q.nameContains = query.text;
    q.namedOnly = true;
    q.cancelled = stop;
    q.progress = [&progress](size_t done, size_t total) {
        progress.done.store(done);
        progress.total.store(total);
    };
    std::vector<HandleInfo> handles;
    note(out, enumHandles(q, handles));
    out.cut = handles.size() > kMostHits;
    if (out.cut) handles.resize(kMostHits);
    for (HandleInfo& h : handles) {
        Hit hit;
        hit.name = std::move(h.name);
        hit.handle = std::move(h);
        const ProcRef owner = hit.handle.owner();
        const u64 value = hit.handle.handle;
        const std::wstring type = hit.handle.type;
        addHit(out, s, std::move(hit), owner, type, format(L"0x%llX", value));
        out.rows.back().num(columnId(FindCol::Handle), (double)value);
    }
}

void findModules(const Query& query, const Snapshot& s, Progress& progress, const std::function<bool()>& stop,
                 Findings& out) {
    progress.total.store(s.procs.size());
    size_t closed = 0;   // processes that may not be read
    for (const ProcRow& p : s.procs) {
        if (stop() || out.cut) break;
        progress.done.fetch_add(1);
        if (p.flags & PF_Pseudo) continue;
        std::vector<ModuleInfo> modules;
        if (enumModules(p.ref(), modules).failure == InspectFailure::AccessDenied) ++closed;
        for (const ModuleInfo& m : modules) {
            if (!containsI(m.path, query.text)) continue;
            if (out.hits.size() >= kMostHits) {
                out.cut = true;
                break;
            }
            Hit hit;
            hit.kind = HitKind::Module;
            hit.name = m.path;
            addHit(out, s, std::move(hit), p.ref(), m.wow64 ? L"Module (32-bit)" : L"Module",
                   format(L"0x%llX", m.base));
            out.rows.back().num(columnId(FindCol::Handle), (double)m.base);
        }
    }
    if (closed)
        out.incomplete = (closed == 1 ? std::wstring(L"One process") : format(L"%zu processes", closed)) +
                         L" could not be read." + (query.elevated ? L"" : L" Administrator rights open most of them.");
}

void findLocks(const Query& query, const Snapshot& s, Findings& out) {
    std::vector<LockingProcess> lockers;
    note(out, findLockingProcesses(query.text, lockers));
    for (const LockingProcess& l : lockers) {
        Hit hit;
        hit.kind = HitKind::FileLock;
        hit.name = query.text;
        addHit(out, s, std::move(hit), l.ref(),
               l.serviceName.empty() ? L"File lock" : L"File lock (service " + l.serviceName + L")", L"");
    }
}

Findings search(const Query& query, const Snapshot& s, Progress& progress, const std::function<bool()>& stop) {
    Findings out;
    switch (query.mode) {
        case FindMode::Modules: findModules(query, s, progress, stop, out); break;
        case FindMode::Locks: findLocks(query, s, out); break;
        default: findHandles(query, s, progress, stop, out); break;
    }
    return out;
}

// ================================================================ the page
class FindPage : public ListPage {
public:
    explicit FindPage(const PageContext& context) : ListPage(context) {
        mode_ = tool<Segmented>();
        mode_->scriptId = L"find.mode";
        mode_->accessName = L"Search for";
        mode_->options = {{L"Handles", icon::Handles,
                           L"Open files, registry keys, mutexes, sections and other named objects", L"find.handles"},
                          {L"Modules", icon::Module, L"DLLs and other images loaded into processes", L"find.modules"},
                          {L"File locks", icon::Lock,
                           L"Which processes prevent a file from being deleted, moved or written", L"find.locks"}};
        mode_->select(static_cast<int>(modeFrom(cx_.settings.get(setting::findMode))));
        mode_->onChange = [this](int i) {
            cx_.settings.set(setting::findMode, i);
            showPlaceholder();
        };
        box_ = tool<TextBox>();
        box_->desiredWidth = 340;
        box_->leadingGlyph = icon::Search;
        box_->onSubmit = [this] {
            submit();
        };
        goBtn_ = tool<Button>(L"Search", (wchar_t)0, Button::Style::Accent);
        goBtn_->onClick = [this] {
            if (search_.busy())
                cancel();
            else
                submit();
        };
        box_->scriptId = L"find.text";
        goBtn_->scriptId = L"find.search";

        grid_->nameList(L"find.table", L"Results");
        grid_->setColumns({gridColumn(columnId(FindCol::Process), L"Process", 200),
                           gridColumn(columnId(FindCol::Pid), L"PID", 66, Align::Right),
                           gridColumn(columnId(FindCol::Type), L"Type", 120),
                           gridColumn(columnId(FindCol::Name), L"Name", 620),
                           gridColumn(columnId(FindCol::Handle), kHandleTitle, 100, Align::Right),
                           gridColumn(columnId(FindCol::User), L"User", 130)});
        grid_->stretchColumn(columnId(FindCol::Name));
        grid_->initialSort(columnId(FindCol::Process));
        grid_->keepLayout(setting::findColumns.name);
        grid_->setEmptyText(L"Type what to look for and press Enter", kNoneMatch);
        grid_->onContext = [this](const GridRow* row, int, Point pos) {
            if (row) menu(*row, pos);
        };
        grid_->onActivate = [this](const GridRow& row) {
            if (row.data < hits_.size()) goTo(hits_[(size_t)row.data]);
        };
        showPlaceholder();
    }

    const wchar_t* name() const override { return L"Find"; }
    wchar_t glyph() const override { return icon::Search; }
    std::wstring filterPlaceholder() const override { return L"Filter results"; }
    Widget* defaultFocus() override { return box_; }

    void onTick() override {
        if (search_.busy()) invalidate();   // progress text
    }
    void onRemoved() override {
        ListPage::onRemoved();
        search_.cancel();
    }

protected:
    std::wstring summary() const override {
        if (search_.busy()) {
            const size_t total = progress_->total.load(), done = progress_->done.load();
            return total ? format(L"Searching\u2026  %zu of %zu", done, total) : L"Searching\u2026";
        }
        if (!searched_) return L"";
        std::wstring s = grid_->shown() != grid_->total() ? format(L"%d of %d results", grid_->shown(), grid_->total())
                                                          : format(L"%d results", grid_->total());
        if (cut_) s += L" (there are more: only the first ones are listed)";
        if (!incomplete_.empty()) s += L"   \u2022   " + incomplete_;
        return s;
    }

private:
    static constexpr const wchar_t* kHandleTitle = L"Handle";
    static constexpr const wchar_t* kNoneMatch = L"No results match the filter";

    void showPlaceholder() {
        switch (modeFrom(mode_->selected)) {
            case FindMode::Modules: box_->placeholder = L"Part of a DLL or image name or path"; break;
            case FindMode::Locks: box_->placeholder = L"Full path of the locked file"; break;
            default: box_->placeholder = L"Part of a handle name: file path, registry key, mutex \u2026"; break;
        }
        invalidate();
    }

    // The button says what it does now, and the empty list why it is empty.
    void showState(const wchar_t* emptyText) {
        const bool busy = search_.busy();
        goBtn_->setText(busy ? L"Cancel" : L"Search");
        goBtn_->setStyle(busy ? Button::Style::Standard : Button::Style::Accent);
        grid_->setEmptyText(emptyText, kNoneMatch);
        layout();   // (the button's width follows its text)
        invalidate();
    }

    void cancel() {
        search_.cancel();
        searched_ = false;   // there is no result to count
        showState(L"The search was cancelled");
    }

    // Searches for what is in the box.
    void submit() {
        Window* w = window();
        if (!w) return;
        Query q;
        q.mode = modeFrom(mode_->selected);
        q.elevated = cx_.run.elevated;
        q.text = trim(box_->text());
        if (q.text.size() >= 2 && q.text.front() == L'"' && q.text.back() == L'"')
            q.text = q.text.substr(1, q.text.size() - 2);
        if (q.text.empty()) return;
        if (q.mode != FindMode::Locks && q.text.size() < kShortestText) {
            w->toast(L"Type at least two characters", true);
            return;
        }
        start(std::move(q));
    }

    void start(Query query) {
        // What was running when the search began: names and identities are taken from here, on the
        // worker, whatever happens to those ids until it is over.
        const auto snap = cx_.samples.latest();
        if (!snap) return;
        last_ = query;
        hits_.clear();
        grid_->setRows({});
        cut_ = false;
        incomplete_.clear();
        searched_ = true;
        if (TableColumn* c = grid_->table->column(columnId(FindCol::Handle)))
            c->title = query.mode == FindMode::Modules ? L"Base address" : kHandleTitle;
        progress_ = std::make_shared<Progress>();
        search_.start(
            cx_.work, 0,
            [query = std::move(query), snap, progress = progress_](const LatestTask::Stop& stop) {
                return search(query, *snap, *progress, stop);
            },
            [this](Findings* f) {
                if (f) take(*f);
                const std::wstring error = !f ? std::wstring(kNoMeans) : hits_.empty() ? f->error : std::wstring();
                if (Window* w = window(); w && !error.empty()) w->toast(error, true);
                showState(!error.empty()        ? L"The search did not work"
                          : incomplete_.empty() ? L"Nothing found"
                                                : L"Nothing found, but not everything could be looked at");
            });
        showState(L"Searching\u2026");
    }

    void take(Findings& f) {
        // An id that has gone to another process since: the name of the old one would be wrong now
        // and the name of the new one wrong for what was found.
        const auto& snap = cx_.samples.latest();
        std::unordered_map<std::wstring, int> icons;
        for (size_t i = 0; i < f.rows.size() && i < f.hits.size(); ++i) {
            const ProcRow* p = snap && f.hits[i].identified() ? findProcess(*snap, f.hits[i].owner.ref) : nullptr;
            if (!p) continue;
            if (f.hits[i].owner.name.empty()) {   // it started after the sample the search went by
                f.hits[i].owner = targetOf(*p);
                f.rows[i].cells[columnId(FindCol::Process)] = p->id->name;
                f.rows[i].cells[columnId(FindCol::User)] = p->id->user;
            }
            const auto [icon, added] = icons.try_emplace(p->id->path, 0);
            if (added) icon->second = cx_.files.icon(p->id->path, p->id->packageFullName);
            f.rows[i].image = icon->second;
        }
        hits_ = std::move(f.hits);
        cut_ = f.cut;
        incomplete_ = std::move(f.incomplete);
        grid_->setRows(std::move(f.rows));
    }

    // The list is as old as the search. Is the process still the one that was found?
    bool stillThere(const Hit& hit) const {
        const auto& snap = cx_.samples.latest();
        return hit.identified() && snap && findProcess(*snap, hit.owner.ref);
    }

    void goTo(const Hit& hit) {
        if (stillThere(hit))
            cx_.host.goToProcess(hit.owner.ref.pid);
        else if (Window* w = window())
            w->toast(L"That process has exited", true);
    }

    void menu(const GridRow& row, Point pos) {
        Window* w = window();
        if (!w || row.data >= hits_.size()) return;
        const Hit hit = hits_[(size_t)row.data];
        // (Checked here for the menu, and again by each action when it is carried out.)
        const bool still = stillThere(hit);
        Menu m;
        m.add(L"Go to process", [this, hit] { goTo(hit); }).makeDefault().enable(still);
        if (hit.kind == HitKind::Handle) {
            m.add(L"Close handle\u2026", [this, hit] {
                 // the same search again, whatever is in the box by now
                 requestCloseHandle(cx_, hit.owner, hit.handle, hit.name, whileAlive(alive_, [this] { start(last_); }));
             }).enable(still);
        }
        m.add(L"End process\u2026", [this, hit] {
             EndRequest request;
             request.chosen = {hit.owner.ref};
             request.alwaysAsk = true;
             requestEnd(cx_, std::move(request));
         }).enable(still);
        if (!still)
            m.add(hit.identified() ? L"(that process has exited)"
                                   : L"(the process could not be identified for certain)")
                .enable(false);
        m.sep();
        if (hit.name.size() > 2 && hit.name[1] == L':')
            m.add(L"Open file location",
                  [this, path = hit.name] { cx_.host.shellAction([path] { return openFileLocation(path); }); });
        m.add(L"Copy name", [this, name = hit.name] { copyText(cx_, name, L"name"); });
        m.add(L"Copy row\tCtrl+C", [this] { grid_->table->copySelection(); });
        popupWhileAlive(alive_, m, *w, pos);
    }

    Segmented* mode_ = nullptr;
    TextBox* box_ = nullptr;
    Button* goBtn_ = nullptr;
    LatestTask search_;
    std::shared_ptr<Progress> progress_ = std::make_shared<Progress>();
    Query last_;   // what was searched for last
    std::vector<Hit> hits_;
    bool searched_ = false;   // the list holds the result of a search
    bool cut_ = false;
    std::wstring incomplete_;   // what the search could not look at; empty: it looked everywhere it may
};

}   // namespace

std::unique_ptr<Page> makeFindPage(const PageContext& cx) {
    return std::make_unique<FindPage>(cx);
}

}   // namespace app
