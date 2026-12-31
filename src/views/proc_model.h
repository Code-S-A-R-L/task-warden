// The rows of the process list: which processes are listed for a sample and a filter, how they are
// grouped and sorted, and which branches are open. Knows nothing of widgets, settings or the
// running program: it is given a sample and is asked for rows, so it can be tried out with samples
// made by hand.
//
// It is rebuilt from every sample, for thousands of processes, on the window's thread. What a
// comparison needs is therefore worked out once per process before sorting, and nothing that is
// only wanted for the rows on the screen is done here.
#pragma once

#include "views/proc_filter.h"
#include "views/proc_info.h"

namespace app {

class ProcListModel {
public:
    // How the list is to look.
    struct Layout {
        ListMode mode = ListMode::Tree;
        // a parent stands for everything below it: in sorting, and in what it shows when it is
        // collapsed
        bool subtreeTotals = true;
        bool pseudoProcesses = true;   // Idle and Interrupts
        int highlightSecs = 0;         // how long new and exited processes are marked; 0: not at all
        int sortColumn = -1;           // a ProcCol; < 0: in the order the processes were created
        bool descending = false;
    };

    struct Item : ListedProcess {
        bool match = true;     // passes the filter
        bool shown = true;     // ... or something it started does (tree)
        bool open = false;     // has children that are shown, and they are
        bool totals = false;   // shows the sum over its subtree: it is collapsed
        int shownChildren = 0;
        int parent = -1;
        std::vector<int> children;
        ProcAgg subtree;   // itself and everything below it (tree)
        double sortNumber = 0;
        // (never a null view: Windows would call it equal to anything)
        std::wstring_view sortText = L"", sortThen = L"";
    };
    // Several processes under one heading: those of one name, of one user, or of one kind.
    struct Group {
        std::wstring name;          // what they have in common
        std::wstring label;         // "chrome.exe (12)", "NT AUTHORITY\SYSTEM (40, 12 of them assumed)"
        std::vector<int> members;   // items; empty for the three kinds, whose members are groups
        ProcAgg total;
        tw::ProcKind kind = tw::ProcKind::Windows;
        bool self = false;   // of the user who runs this program
        int assumed = 0;     // members whose user Windows would not name (ProcIdentity::userInferred)
        u64 key = 0;
    };
    enum class RowKind : u8 { Process, NameGroup, Section };
    struct Row {
        RowKind kind = RowKind::Process;
        int item = -1;    // Process
        int group = -1;   // NameGroup, Section
        int depth = 0;
        bool hasChildren = false, expanded = false;
        bool context = false;   // does not match the filter itself: kept to show where a match belongs
        u64 key = 0;
    };

    // Takes a new sample. What ended since the last one is kept for `highlightSecs`, also when
    // samples in between were never seen here (the window was covered, or the list held still).
    void setSnapshot(std::shared_ptr<const tw::Snapshot> snap, int highlightSecs);
    const std::shared_ptr<const tw::Snapshot>& snapshot() const { return snap_; }
    void forgetExited();
    void setFilter(ProcFilter filter);
    const ProcFilter& filter() const { return filter_; }

    void rebuild(const Layout& how, FileFactsSource& files);
    void clearRows();   // until the next rebuild(): nothing here points into a sample

    const std::vector<Row>& rows() const { return rows_; }
    const Row* rowAt(int row) const { return row >= 0 && row < (int)rows_.size() ? &rows_[(size_t)row] : nullptr; }
    int rowOfKey(u64 key) const;
    const Item& item(int i) const { return items_[(size_t)i]; }
    const Group& group(const Row& r) const { return groups_[(size_t)r.group]; }
    // The item of a row for one process; null for groups and sections.
    const Item* process(const Row& r) const { return r.kind == RowKind::Process ? &items_[(size_t)r.item] : nullptr; }
    // The sum a row shows instead of figures of its own; null: it shows its own.
    const ProcAgg* totals(const Row& r) const;
    // The sum over an open branch of the tree: its parent shows its own figures, but is sorted by
    // this one. Null for every other row, and when the list is not to show totals.
    const ProcAgg* branchTotal(const Row& r) const;
    int listed() const { return listed_; }   // processes, whether they match or not
    int matching() const { return matching_; }

    // Opening and closing branches. The rows follow with the next rebuild().
    void toggle(const Row& r);
    void setAllOpen(bool open);
    // Opens whatever hides this process: what it was started from, or its section and group.
    void reveal(const tw::ProcRow& p);

private:
    struct Gone {
        tw::ProcRow row;
        double seen = 0;   // when it was found to have ended (tw::monotonicSeconds)
    };
    enum class SortBy : u8 { Created, Age, Number, Text };

    void buildTree();
    void emitTree(int root);
    void buildNameGroups();
    void buildUserGroups();
    void buildList();
    void addProcessRow(int item, int depth);
    void chooseSorting();
    void prepareForSorting(Item& it, FileFactsSource& files);
    int compareShown(const Item& a, const Item& b) const;
    void sortItems(std::vector<int>& items) const;
    std::unordered_set<u64>& closedBranches() { return filter_.empty() ? collapsed_ : collapsedWhileFiltering_; }
    void pruneOpenState();

    std::shared_ptr<const tw::Snapshot> snap_;
    std::vector<Gone> gone_;
    ProcFilter filter_;
    Layout how_;
    const ProcColumn* sortColumn_ = nullptr;
    SortBy sortBy_ = SortBy::Created;

    std::vector<Item> items_;   // (point into snap_ and gone_)
    std::vector<Group> groups_;
    std::vector<Row> rows_;
    std::unordered_map<u64, int> keyToRow_;
    int listed_ = 0, matching_ = 0;

    std::unordered_set<u64> collapsed_;   // branches of the tree the user closed
    // The same while a filter is on. A filter opens everything, so that no match is hidden; what is
    // closed then counts for that filter only.
    std::unordered_set<u64> collapsedWhileFiltering_;
    std::unordered_set<u64> expandedGroups_;      // name groups the user opened
    std::unordered_set<u64> collapsedSections_;   // sections the user closed
    u64 samples_ = 0;
};

}   // namespace app
