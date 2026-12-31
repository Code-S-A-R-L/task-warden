#include "views/counters_dialog.h"

#include <cmath>

#include "core/counters.h"
#include "views/page_context.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr float kFilterWidth = 260, kFilterHeight = 30, kGap = 8;
constexpr float kListsTop = 40;   // from the top of the body: the filter and some room
constexpr float kExplainHeight = 50, kExplainGap = 12;
constexpr float kObjectsShare = 0.30f, kCountersShare = 0.38f;   // of the width; the instances get the rest
constexpr size_t kLongestExplanation = 1000;                     // the text comes from whoever installed the counter

std::vector<GridRow> rowsOf(const std::vector<std::wstring>& names) {
    std::vector<GridRow> rows;
    rows.reserve(names.size());
    for (const std::wstring& name : names) {
        GridRow r;
        r.key = textKey(name);
        r.cells = {name};
        rows.push_back(std::move(r));
    }
    return rows;
}

std::wstring firstCell(const GridRow* r) {
    return r && !r->cells.empty() ? r->cells[0] : std::wstring();
}

}   // namespace

CounterDialog::CounterDialog(const PageContext& cx, Host host) : work_(cx.work), host_(std::move(host)) {
    title = L"Add counters";
    width = 860;
    bodyHeight = 430;
    dismissOnScrim = false;
    filter_ = add<TextBox>();
    filter_->placeholder = L"Filter objects";
    filter_->leadingGlyph = icon::Search;
    filter_->onChange = [this](const std::wstring& text) {
        objects_->setFilter(text);
    };
    objects_ = add<Grid>(gridHost(cx));
    counters_ = add<Grid>(gridHost(cx));
    instances_ = add<Grid>(gridHost(cx));
    objects_->setColumns({gridColumn(0, L"Performance object", 230)});
    counters_->setColumns({gridColumn(0, L"Counter", 300)});
    instances_->setColumns({gridColumn(0, L"Instance", 240)});
    filter_->scriptId = L"counters.dialog.filter";
    objects_->nameList(L"counters.dialog.objects", L"Performance objects");
    counters_->nameList(L"counters.dialog.counters", L"Counters of the object");
    instances_->nameList(L"counters.dialog.instances", L"Instances of the object");
    for (Grid* g : {objects_, counters_, instances_}) {
        g->stretchColumn(0);
        g->initialSort(0);
    }
    objects_->table->multiSelect = false;
    objects_->setEmptyText(L"Loading\u2026", L"No objects match");
    counters_->setEmptyText(L"Select an object");
    objects_->onSelection = [this] {
        const std::wstring object = firstCell(objects_->focused());
        if (object.empty() || object == object_) return;
        object_ = object;
        counter_.clear();
        explained_.clear();
        counters_->setEmptyText(L"Loading\u2026");
        counters_->setRows({});
        instances_->setEmptyText(L"");
        instances_->setRows({});
        loadItems();
    };
    counters_->onSelection = [this] {
        const std::wstring counter = firstCell(counters_->focused());
        if (counter.empty() || counter == counter_) return;
        counter_ = counter;
        explained_.clear();
        invalidate();
        explain();
    };
    counters_->onActivate = [this](const GridRow&) {
        addSelected();
    };
    instances_->onActivate = [this](const GridRow&) {
        addSelected();
    };
    addButton(L"Close", Button::Style::Standard, nullptr)->scriptId = L"close";
    auto addAndStay = [this] {
        addSelected();
        return false;   // the dialog stays open, so that several counters can be added
    };
    addButton(L"Add", Button::Style::Accent, addAndStay)->scriptId = L"confirm";
    onEnter = addAndStay;
    loadObjects();
}

void CounterDialog::layoutBody(const Rect& body) {
    filter_->setBounds(Rect{body.x, body.y, kFilterWidth, kFilterHeight});
    const Rect lists{body.x, body.y + kListsTop, body.w, body.h - kListsTop - kExplainHeight - kExplainGap};
    const float w1 = std::floor(lists.w * kObjectsShare), w2 = std::floor(lists.w * kCountersShare);
    objects_->setBounds(Rect{lists.x, lists.y, w1 - kGap, lists.h});
    counters_->setBounds(Rect{lists.x + w1, lists.y, w2 - kGap, lists.h});
    instances_->setBounds(Rect{lists.x + w1 + w2, lists.y, lists.w - w1 - w2, lists.h});
    explainRect_ = Rect{body.x, lists.b() + kGap, body.w, kExplainHeight};
}

void CounterDialog::paintBody(Canvas& c, const Rect& body) {
    const Theme& t = c.theme();
    for (Grid* g : {objects_, counters_, instances_})
        c.stroke(g->bounds.inset(-1, -1), t.border, 1);
    c.textWrapped(explanation(), explainRect_, t.text2, Font::Small);
    const float left = kFilterWidth + 20;
    if (!status_.empty())
        c.text(status_, Rect{body.x + left, body.y, body.w - left, kFilterHeight}, statusBad_ ? t.critical : t.good,
               Font::Body, Align::Right);
}

std::wstring CounterDialog::explanation() const {
    if (loadingObjects_) return L"Loading the list of performance objects\u2026";
    return explained_.empty() ? counter_ : counter_ + L": " + explained_;
}

std::wstring CounterDialog::bodyText() const {
    std::wstring text = explanation();
    if (!status_.empty()) text += (text.empty() ? L"" : L"\n") + status_;
    return text;
}

void CounterDialog::say(std::wstring text, bool bad) {
    status_ = std::move(text);
    statusBad_ = bad;
    if (Window* w = window()) w->announce(status_, bad);
    invalidate();
}

// ================================================================ looking up
void CounterDialog::loadObjects() {
    struct Objects {
        std::vector<std::wstring> names;
        CounterStatus status;
    };
    work_.run(
        alive_,
        [] {
            Objects o;
            o.names = pdhEnumObjects(false, &o.status);
            return o;
        },
        [this](Objects* o) {
            loadingObjects_ = false;
            // (Every Windows has some: an empty list means that they could not be read.)
            const bool failed = !o || (o->names.empty() && !o->status.ok());
            objects_->setEmptyText(L"The list of performance objects could not be read", L"No objects match");
            if (failed) say(o ? o->status.text() : std::wstring(kNoMeans), true);
            if (o) objects_->setRows(rowsOf(o->names));
            invalidate();
        });
}

void CounterDialog::loadItems() {
    if (itemsBusy_) return;
    struct Items {
        bool ok = false;
        std::vector<std::wstring> counters, instances;
        CounterStatus status;
    };
    work_.run(
        alive_,
        [object = object_] {
            Items it;
            it.ok = pdhEnumObjectItems(object, it.counters, it.instances, &it.status);
            return it;
        },
        [this, object = object_](Items* it) {
            itemsBusy_ = false;
            if (object != object_) {
                loadItems();
                return;
            }
            if (!it || !it->ok) {
                counters_->setEmptyText(L"The counters could not be read");
                counters_->setRows({});
                say(it && !it->status.ok() ? it->status.text() : L"The counters of " + object + L" could not be read",
                    true);
                return;
            }
            counters_->setEmptyText(L"This object has no counters");
            instances_->setEmptyText(L"(single instance)");
            counters_->setRows(rowsOf(it->counters));
            instances_->setRows(rowsOf(it->instances));
            // Preselect the aggregate instance when there is one.
            const u64 total = textKey(L"_Total");
            if (instances_->rowOfKey(total) >= 0) instances_->table->selectKey(total, true);
            invalidate();
        });
    itemsBusy_ = true;
}

void CounterDialog::explain() {
    if (explainBusy_) return;
    std::wstring instance = firstCell(instances_->focused());
    if (instance.empty()) instance = firstCell(instances_->rowAt(0));   // (any will do: the text is about the counter)
    work_.run(
        alive_,
        [object = object_, instance, counter = counter_] {
            return pdhExplain(pdhMakePath(object, instance, counter)).substr(0, kLongestExplanation);
        },
        [this, object = object_, counter = counter_](std::wstring* text) {
            explainBusy_ = false;
            if (object != object_ || counter != counter_) {
                if (!counter_.empty()) explain();
                return;
            }
            explained_ = text ? *text : std::wstring();
            invalidate();
        });
    explainBusy_ = true;
}

// ================================================================ adding
// Every selected counter for every selected instance. The paths are put together on another thread,
// by the performance library - and only as many as can make a difference: with every counter and
// every instance of an object like Thread selected there would be tens of thousands.
void CounterDialog::addSelected() {
    if (adding_) return;
    std::vector<std::wstring> counters, instances;
    for (const GridRow* r : counters_->selected())
        counters.push_back(firstCell(r));
    for (const GridRow* r : instances_->selected())
        instances.push_back(firstCell(r));
    if (object_.empty() || counters.empty()) {
        say(L"Select a counter first", true);
        return;
    }
    if (instances_->total() == 0) instances = {L""};   // the object has only one, without a name
    if (instances.empty()) {
        say(L"Select one or more instances", true);
        return;
    }
    // Even if the page is full of counters that are among the selected ones, twice as many as it
    // takes are enough to fill it with others.
    const size_t most = 2 * host_.mostCounters;
    work_.run(
        alive_,
        [object = object_, counters = std::move(counters), instances = std::move(instances), most] {
            std::vector<CounterPath> paths;
            for (const std::wstring& counter : counters) {
                for (const std::wstring& instance : instances) {
                    if (paths.size() >= most) return paths;
                    CounterPath p{pdhMakePath(object, instance, counter), object, instance, counter};
                    if (!p.path.empty()) paths.push_back(std::move(p));
                }
            }
            return paths;
        },
        [this](std::vector<CounterPath>* paths) {
            adding_ = false;
            if (paths)
                takeAdded(*paths);
            else
                say(kNoMeans, true);
        });
    adding_ = true;
}

void CounterDialog::takeAdded(const std::vector<CounterPath>& paths) {
    int added = 0;
    bool full = false;
    for (const CounterPath& p : paths) {
        const Added result = host_.add(p);
        if (result == Added::Yes) ++added;
        if (result != Added::Full) continue;
        full = true;
        break;
    }
    if (added) host_.addedAll();
    const std::wstring count = format(L"Added %d counter%s", added, added == 1 ? L"" : L"s");
    if (full)
        say((added ? count + L"; the" : std::wstring(L"The")) +
                format(L" list is full (at most %zu counters)", host_.mostCounters),
            true);
    else if (added)
        say(count, false);
    else
        say(paths.empty() ? L"The counter has no path Windows accepts" : L"Already in the list", true);
}

}   // namespace app
