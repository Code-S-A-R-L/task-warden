#include "views/proc_model.h"

#include <cmath>
#include <limits>

#include "views/grid_util.h"
#include "views/program_files.h"

namespace app {

using namespace tw;

namespace {

// Row keys. A process has ProcRow::key(), which ends in its process id; process ids are multiples
// of four, so the two lowest bits of such a key are always zero. The other rows carry what they are
// in those two bits: no key of one kind can ever be a key of another.
enum class KeyKind : u64 { NameGroup = 1, KindSection = 2, UserSection = 3 };
u64 groupKey(KeyKind kind, u64 identity) {
    return (identity << 2) | (u64)kind;
}

// Program names without regard to upper and lower case, looked up without making a lower-case copy
// of each. Characters beyond ASCII all count as one for the hash; equalsI() tells them apart.
struct NameHash {
    size_t operator()(std::wstring_view name) const {
        u64 h = 14695981039346656037ull;   // FNV-1a
        for (wchar_t ch : name) {
            const u32 c = ch >= 128 ? 128u : ch >= L'A' && ch <= L'Z' ? (u32)ch + 32u : (u32)ch;
            h = (h ^ c) * 1099511628211ull;
        }
        return (size_t)h;
    }
};
struct NameEqual {
    bool operator()(std::wstring_view a, std::wstring_view b) const { return equalsI(a, b); }
};

template <class T>
int order(T a, T b) {
    return a < b ? -1 : b < a ? 1 : 0;
}

// A figure as sorting wants it: "not a number" is not smaller, larger or equal to anything, and
// sorting by such a rule may read outside the list. It goes below everything.
double sortable(double v) {
    return std::isnan(v) ? -std::numeric_limits<double>::infinity() : v;
}

constexpr u64 kPruneEvery = 256;   // samples

}   // namespace

// ================================================================ what goes in
void ProcListModel::setSnapshot(std::shared_ptr<const Snapshot> snap, int highlightSecs) {
    if (snap && !snap->valid && snap_) return;   // no list of processes came this time: the last one still holds
    clearRows();                                 // first: the rows point into the sample that is about to be let go
    const double now = monotonicSeconds();
    if (snap && highlightSecs > 0 && !(snap_ && snap_->seq == snap->seq)) {
        // The sampler says what ended since its own last sample. When samples were left out in
        // between, the rest is found by comparing with the last one seen here - unless that is so
        // long ago that the marks would be over by now.
        const bool skipped = snap_ && snap->seq > snap_->seq + 1 && snap->monotonic - snap_->monotonic <= highlightSecs;
        if (skipped) {
            for (ProcRow& r : exitedBetween(*snap_, *snap))
                gone_.push_back(Gone{std::move(r), now});
        } else {
            for (const ProcRow& r : snap->exited)
                if (r.id && !(r.flags & PF_Pseudo)) gone_.push_back(Gone{r, now});
        }
    }
    std::erase_if(gone_, [&](const Gone& g) { return now - g.seen > highlightSecs; });
    snap_ = std::move(snap);
    if (++samples_ % kPruneEvery == 0) pruneOpenState();
}

void ProcListModel::forgetExited() {
    clearRows();
    gone_.clear();
}

void ProcListModel::setFilter(ProcFilter filter) {
    filter_ = std::move(filter);
    collapsedWhileFiltering_.clear();
}

void ProcListModel::clearRows() {
    rows_.clear();
    keyToRow_.clear();
    groups_.clear();
    items_.clear();
    listed_ = matching_ = 0;
}

// What the user opened and closed is remembered by key. Processes and programs that are not running
// any more would otherwise stay in these lists for as long as the program runs.
void ProcListModel::pruneOpenState() {
    if (!snap_ || (collapsed_.empty() && expandedGroups_.empty() && collapsedSections_.empty())) return;
    std::unordered_set<u64> live;
    for (int kind = 0; kind <= (int)ProcKind::Windows; ++kind)
        live.insert(groupKey(KeyKind::KindSection, (u64)kind));
    for (const ProcRow& p : snap_->procs) {
        live.insert(p.key());
        if (!expandedGroups_.empty()) live.insert(groupKey(KeyKind::NameGroup, textKey(p.id->name)));
        if (!collapsedSections_.empty()) live.insert(groupKey(KeyKind::UserSection, textKey(userLabel(*p.id))));
    }
    const auto dead = [&](u64 key) {
        return !live.count(key);
    };
    std::erase_if(collapsed_, dead);
    std::erase_if(expandedGroups_, dead);
    std::erase_if(collapsedSections_, dead);
}

// ================================================================ rows
void ProcListModel::rebuild(const Layout& how, FileFactsSource& files) {
    clearRows();
    how_ = how;
    if (!snap_) return;
    chooseSorting();
    const double now = monotonicSeconds();
    items_.reserve(snap_->procs.size() + gone_.size());
    for (const ProcRow& r : snap_->procs) {
        if ((r.flags & PF_Pseudo) && !how.pseudoProcesses) continue;
        Item& it = items_.emplace_back();
        it.row = &r;
        if (how.highlightSecs > 0 && r.id->firstSeen > 0 && now - r.id->firstSeen < how.highlightSecs)
            it.state = ItemState::New;
    }
    listed_ = (int)items_.size();
    for (const Gone& g : gone_) {
        Item& it = items_.emplace_back();
        it.row = &g.row;
        it.state = ItemState::Exited;
    }
    const bool everything = filter_.empty();
    for (Item& it : items_) {
        it.match = it.shown = everything || filter_.matches(it, snap_->time, files);
        if (it.match && !it.gone()) ++matching_;
    }
    if (how.mode == ListMode::Tree) buildTree();   // (adds up the branches, which sorting goes by)
    for (Item& it : items_)
        if (it.shown) prepareForSorting(it, files);
    switch (how.mode) {
        case ListMode::Groups: buildNameGroups(); break;
        case ListMode::Users: buildUserGroups(); break;
        case ListMode::List: buildList(); break;
        default: {
            std::vector<int> roots;
            for (int i = 0; i < (int)items_.size(); ++i)
                if (items_[(size_t)i].parent < 0 && items_[(size_t)i].shown) roots.push_back(i);
            sortItems(roots);
            for (int r : roots)
                emitTree(r);
            break;
        }
    }
    keyToRow_.reserve(rows_.size());
    for (int i = 0; i < (int)rows_.size(); ++i)
        keyToRow_[rows_[(size_t)i].key] = i;
}

int ProcListModel::rowOfKey(u64 key) const {
    const auto it = keyToRow_.find(key);
    return it == keyToRow_.end() ? -1 : it->second;
}

const ProcAgg* ProcListModel::totals(const Row& r) const {
    if (r.kind != RowKind::Process) return &group(r).total;
    const Item& it = items_[(size_t)r.item];
    return it.totals ? &it.subtree : nullptr;
}

const ProcAgg* ProcListModel::branchTotal(const Row& r) const {
    const Item* it = process(r);
    return it && it->open && how_.subtreeTotals ? &it->subtree : nullptr;
}

void ProcListModel::addProcessRow(int item, int depth) {
    Row& r = rows_.emplace_back();
    r.item = item;
    r.depth = depth;
    r.key = items_[(size_t)item].row->key();
}

// ---------------------------------------------------------------- tree
void ProcListModel::buildTree() {
    std::unordered_map<u32, int> byPid;
    byPid.reserve(items_.size());
    for (int i = 0; i < (int)items_.size(); ++i)
        if (!items_[(size_t)i].gone()) byPid[items_[(size_t)i].row->pid()] = i;
    for (int i = 0; i < (int)items_.size(); ++i) {
        const ProcIdentity& id = *items_[(size_t)i].row->id;
        const auto parent = byPid.find(id.ppid);
        if (parent == byPid.end() || !startedBy(id, *items_[(size_t)parent->second].row->id)) continue;   // a root
        items_[(size_t)i].parent = parent->second;
        items_[(size_t)parent->second].children.push_back(i);
    }
    // Parents before children; gone through backwards, each subtree is complete before its parent is.
    std::vector<int> downwards;
    downwards.reserve(items_.size());
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[(size_t)i].parent < 0) downwards.push_back(i);
    for (size_t at = 0; at < downwards.size(); ++at)   // (grows while it is gone through)
        for (int child : items_[(size_t)downwards[at]].children)
            downwards.push_back(child);
    for (Item& it : items_)
        it.subtree.add(*it.row);
    for (auto at = downwards.rbegin(); at != downwards.rend(); ++at) {
        const Item& it = items_[(size_t)*at];
        if (it.parent < 0) continue;
        Item& parent = items_[(size_t)it.parent];
        parent.subtree.add(it.subtree);
        if (!it.shown) continue;
        parent.shown = true;
        ++parent.shownChildren;
    }
    const std::unordered_set<u64>& closed = closedBranches();
    for (Item& it : items_) {
        if (!it.shownChildren) continue;
        it.open = !closed.count(it.row->key());
        it.totals = !it.open && how_.subtreeTotals;
    }
}

// The rows of one tree, parents before children. Done with a list of its own rather than by
// calling itself: a chain of processes that each started the next can be thousands long (a script
// that keeps re-running itself), and every one of them must be listed - those are the ones wanted.
void ProcListModel::emitTree(int root) {
    std::vector<std::pair<int, int>> pending{{root, 0}};   // item, depth
    std::vector<int> children;
    while (!pending.empty()) {
        const auto [item, depth] = pending.back();
        pending.pop_back();
        const Item& it = items_[(size_t)item];
        addProcessRow(item, depth);
        Row& r = rows_.back();
        r.hasChildren = it.shownChildren > 0;
        r.expanded = it.open;
        r.context = !it.match;
        if (!it.open) continue;
        children.clear();
        for (int c : it.children)
            if (items_[(size_t)c].shown) children.push_back(c);
        sortItems(children);
        // (the first child is taken next)
        for (auto c = children.rbegin(); c != children.rend(); ++c)
            pending.emplace_back(*c, depth + 1);
    }
}

// ---------------------------------------------------------------- by name, by user, flat
void ProcListModel::buildNameGroups() {
    std::unordered_map<std::wstring_view, int, NameHash, NameEqual> byName;
    for (int i = 0; i < (int)items_.size(); ++i) {
        if (!items_[(size_t)i].match) continue;
        const ProcRow& p = *items_[(size_t)i].row;
        const auto [at, added] = byName.try_emplace(p.id->name, (int)groups_.size());
        if (added) groups_.emplace_back().name = p.id->name;
        Group& g = groups_[(size_t)at->second];
        g.members.push_back(i);
        g.total.add(p);
        // A group is an app if any member has a window; it belongs to Windows only if every member does.
        if (p.kind == ProcKind::App)
            g.kind = ProcKind::App;
        else if (p.kind == ProcKind::Background && g.kind == ProcKind::Windows)
            g.kind = ProcKind::Background;
    }
    const auto sum = sortColumn_ ? sortColumn_->sum : nullptr;
    const int named = (int)groups_.size();
    groups_.reserve(groups_.size() + 3);
    for (ProcKind kind : {ProcKind::App, ProcKind::Background, ProcKind::Windows}) {
        std::vector<std::pair<double, int>> inSection;   // what the group is sorted by, and which it is
        ProcAgg total;
        for (int g = 0; g < named; ++g) {
            Group& group = groups_[(size_t)g];
            if (group.kind != kind) continue;
            sortItems(group.members);
            total.add(group.total);
            inSection.emplace_back(sum ? sortable(sum(group.total)) : 0.0, g);
        }
        if (inSection.empty()) continue;
        std::sort(inSection.begin(), inSection.end(), [&](const auto& a, const auto& b) {
            const Group &x = groups_[(size_t)a.second], &y = groups_[(size_t)b.second];
            int r = 0;
            if (sum)
                r = how_.descending ? order(b.first, a.first) : order(a.first, b.first);
            else if (sortColumn_)
                r = compareShown(items_[(size_t)x.members[0]], items_[(size_t)y.members[0]]);
            if (r == 0) r = compareI(x.name, y.name);
            return r < 0;
        });
        Group& section = groups_.emplace_back();
        section.kind = kind;
        section.total = total;
        section.label = format(L"%s (%d)", kindSectionName(kind), (int)inSection.size());
        section.key = groupKey(KeyKind::KindSection, (u64)kind);
        Row& head = rows_.emplace_back();
        head.kind = RowKind::Section;
        head.group = (int)groups_.size() - 1;
        head.key = section.key;
        head.hasChildren = true;
        head.expanded = !collapsedSections_.count(section.key);
        const bool open = head.expanded;
        for (const auto& entry : inSection) {
            Group& group = groups_[(size_t)entry.second];
            if (group.members.size() > 1) group.key = groupKey(KeyKind::NameGroup, textKey(group.name));
            if (!open) continue;
            if (group.members.size() == 1) {
                addProcessRow(group.members[0], 1);
                continue;
            }
            group.label = format(L"%s (%d)", group.name.c_str(), (int)group.members.size());
            Row& r = rows_.emplace_back();
            r.kind = RowKind::NameGroup;
            r.group = entry.second;
            r.depth = 1;
            r.key = group.key;
            r.hasChildren = true;
            r.expanded = expandedGroups_.count(group.key) != 0;
            if (r.expanded)
                for (int m : group.members)
                    addProcessRow(m, 2);
        }
    }
}

void ProcListModel::buildUserGroups() {
    std::unordered_map<std::wstring, int> byUser;
    std::wstring user;   // (one piece of memory for all the names that are looked up)
    for (int i = 0; i < (int)items_.size(); ++i) {
        if (!items_[(size_t)i].match) continue;
        const ProcRow& p = *items_[(size_t)i].row;
        // (A user that is only assumed from the program file is not a fact to sort processes by:
        // those go with the unknown.)
        if (p.id->userInferred)
            user.clear();
        else
            putUserLabel(*p.id, user);
        const auto [at, added] = byUser.try_emplace(user, (int)groups_.size());
        if (added) groups_.emplace_back().name = at->first;
        Group& g = groups_[(size_t)at->second];
        g.members.push_back(i);
        g.total.add(p);
        if (p.flags & PF_SameUser) g.self = true;
        if (p.id->userInferred) ++g.assumed;
    }
    std::sort(groups_.begin(), groups_.end(), [](const Group& a, const Group& b) {
        if (a.self != b.self) return a.self;
        return compareI(a.name, b.name) < 0;
    });
    for (size_t i = 0; i < groups_.size(); ++i) {
        Group& g = groups_[i];
        const int members = (int)g.members.size();
        const std::wstring count = !g.assumed             ? format(L"%d", members)
                                   : g.assumed == members ? format(L"%d, assumed", members)
                                                          : format(L"%d, %d of them assumed", members, g.assumed);
        g.label = format(L"%s (%s)", g.name.empty() ? L"Unknown (access denied)" : g.name.c_str(), count.c_str());
        g.key = groupKey(KeyKind::UserSection, textKey(g.name));
        Row& head = rows_.emplace_back();
        head.kind = RowKind::Section;
        head.group = (int)i;
        head.key = g.key;
        head.hasChildren = true;
        head.expanded = !collapsedSections_.count(g.key);
        if (!head.expanded) continue;
        sortItems(g.members);
        for (int m : g.members)
            addProcessRow(m, 1);
    }
}

void ProcListModel::buildList() {
    std::vector<int> all;
    all.reserve(items_.size());
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[(size_t)i].match) all.push_back(i);
    sortItems(all);
    rows_.reserve(all.size());
    for (int i : all)
        addProcessRow(i, 0);
}

// ================================================================ sorting
void ProcListModel::chooseSorting() {
    sortColumn_ = procColumn(how_.sortColumn);
    if (!sortColumn_ || sortColumn_->id == ProcCol::StartTime)
        sortBy_ = SortBy::Created;
    else if (sortColumn_->id == ProcCol::RunTime)
        sortBy_ = SortBy::Age;
    else
        sortBy_ = sortColumn_->number ? SortBy::Number : SortBy::Text;
}

// Works out what this item is sorted by: the figure or the text its row shows. For a parent in the
// tree that is the sum over its subtree, whether the branch is open or not: a quiet parent stays
// where its busy child belongs, and opening a branch does not move it. (An open parent shows that
// sum beside its own figure: see branchTotal.)
void ProcListModel::prepareForSorting(Item& it, FileFactsSource& files) {
    if (sortBy_ == SortBy::Number) {
        const bool branch = it.shownChildren > 0 && how_.subtreeTotals && sortColumn_->sum;
        it.sortNumber = sortable(branch ? sortColumn_->sum(it.subtree) : sortColumn_->number(it));
    } else if (sortBy_ == SortBy::Text) {
        static const FileFacts none;
        const ProcIdentity& id = *it.row->id;
        const FileFacts& file = sortColumn_->fromFile ? files.facts(id) : none;
        it.sortText = sortColumn_->text(*it.row, file);
        // "Invalid: " and whose signature it claims to be
        if (sortColumn_->id == ProcCol::Signer) it.sortThen = file.signer;
        // the same name in another domain is somebody else
        else if (sortColumn_->id == ProcCol::User)
            it.sortThen = id.domain;
    }
}

// By what the column shows alone: 0 when both show the same.
int ProcListModel::compareShown(const Item& a, const Item& b) const {
    int r = 0;
    switch (sortBy_) {
        case SortBy::Created: r = order(a.row->id->createTime, b.row->id->createTime); break;
        case SortBy::Age: r = order(b.row->id->createTime, a.row->id->createTime); break;
        case SortBy::Number: r = order(a.sortNumber, b.sortNumber); break;
        case SortBy::Text:
            r = compareI(a.sortText, b.sortText);
            if (r == 0) r = compareI(a.sortThen, b.sortThen);
            break;
    }
    return sortColumn_ && how_.descending ? -r : r;
}

void ProcListModel::sortItems(std::vector<int>& items) const {
    std::sort(items.begin(), items.end(), [this](int ia, int ib) {
        const Item &a = items_[(size_t)ia], &b = items_[(size_t)ib];
        const int r = compareShown(a, b);
        // (a fixed order, so that equal rows do not change places)
        return r != 0 ? r < 0 : a.row->pid() < b.row->pid();
    });
}

// ================================================================ opening and closing
void ProcListModel::toggle(const Row& r) {
    if (!r.hasChildren) return;
    // A name group is closed until it is opened; everything else is open until it is closed.
    std::unordered_set<u64>& marked = r.kind == RowKind::NameGroup ? expandedGroups_
                                      : r.kind == RowKind::Section ? collapsedSections_
                                                                   : closedBranches();
    if (!marked.erase(r.key)) marked.insert(r.key);
}

void ProcListModel::setAllOpen(bool open) {
    if (how_.mode == ListMode::Tree) {
        std::unordered_set<u64>& closed = closedBranches();
        closed.clear();
        if (!open)
            for (const Item& it : items_)
                if (it.shownChildren) closed.insert(it.row->key());
        return;
    }
    // From the groups and not from the rows: a group in a section that is closed has no row.
    for (const Group& g : groups_) {
        if (!g.key) continue;   // (a program that runs only once: no group row)
        const bool nameGroup = how_.mode == ListMode::Groups && !g.members.empty();
        std::unordered_set<u64>& marked = nameGroup ? expandedGroups_ : collapsedSections_;
        if (nameGroup == open)
            marked.insert(g.key);
        else
            marked.erase(g.key);
    }
}

void ProcListModel::reveal(const ProcRow& p) {
    const u64 key = p.key();
    if (how_.mode == ListMode::Tree) {
        const auto it = std::find_if(items_.begin(), items_.end(), [&](const Item& i) { return i.row->key() == key; });
        for (int up = it == items_.end() ? -1 : it->parent; up >= 0; up = items_[(size_t)up].parent)
            closedBranches().erase(items_[(size_t)up].row->key());
        return;
    }
    for (const Group& g : groups_) {
        if (std::none_of(g.members.begin(), g.members.end(),
                         [&](int m) { return items_[(size_t)m].row->key() == key; }))
            continue;
        if (how_.mode == ListMode::Groups) {
            if (g.key) expandedGroups_.insert(g.key);
            collapsedSections_.erase(groupKey(KeyKind::KindSection, (u64)g.kind));
        } else {
            collapsedSections_.erase(g.key);
        }
    }
}

}   // namespace app
