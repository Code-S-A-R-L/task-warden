// Page factory, and what the main window has to know about a page beyond that it is one. Together with what
// a page is (views/page.h) and what it is given (views/page_context.h) this is all the program sees of the
// pages.
#pragma once

#include "views/page.h"
#include "views/page_context.h"

namespace tw {
struct TraceEvent;   // core/etw.h
}

namespace app {

// The kinds of device the Performance page has a view of, in the order it lists them.
enum class DeviceType : int { Cpu, Memory, Disk, Network, Gpu, Battery };

// What the Performance page offers to those who send the user there.
class DeviceNavigator {
public:
    virtual ~DeviceNavigator() = default;
    // Shows the first device of that kind. Before the first sample has arrived: as soon as it has.
    virtual void selectDevice(DeviceType type) = 0;
};

// What the Processes page offers to them.
class ProcessNavigator {
public:
    virtual ~ProcessNavigator() = default;
    // Selects a process and brings it into view, opening or clearing what hides it. Says so when it
    // is not in the list. Before the first sample has arrived: as soon as it has.
    virtual void selectPid(tw::u32 pid) = 0;
    // The layout by the name the command line uses: "tree", "apps" or "groups", "users", "list". Any other
    // word changes nothing.
    virtual void showMode(std::wstring_view name) = 0;
    virtual void openDetails(std::wstring_view tab) = 0;   // shows the details pane, optionally on a named tab
};

// What the Events page offers to whoever has events from somewhere else than this program's own trace.
class EventReceiver {
public:
    virtual ~EventReceiver() = default;
    // Lists them after those that are there, like events that have just been captured. The program each
    // belongs to is found by its process id and its time.
    virtual void receive(const std::vector<tw::TraceEvent>& events) = 0;
};

// One maker per page, each defined next to its page.
// processes: the page made
std::unique_ptr<Page> makeProcessesPage(const PageContext& cx, ProcessNavigator*& processes);
// devices: the page made
std::unique_ptr<Page> makePerformancePage(const PageContext& cx, DeviceNavigator*& devices);
std::unique_ptr<Page> makeNetworkPage(const PageContext& cx);
std::unique_ptr<Page> makeServicesPage(const PageContext& cx);
std::unique_ptr<Page> makeStartupPage(const PageContext& cx);
std::unique_ptr<Page> makeHistoryPage(const PageContext& cx);
std::unique_ptr<Page> makeEventsPage(const PageContext& cx);
std::unique_ptr<Page> makeCountersPage(const PageContext& cx);
std::unique_ptr<Page> makeFindPage(const PageContext& cx);

// The pages, in the order of the navigation rail. A page that cannot be built (out of memory, a
// missing component) is left out and the program carries on without it; the startup timeline and a
// message in the window say which one and why.
struct PageSet {
    std::vector<std::unique_ptr<Page>> pages;
    std::vector<size_t> made;   // for each of them: which entry of the fixed list it is, for makePage()
    // The pages that others go to by more than their place in the rail. Null: that one was left out.
    ProcessNavigator* processes = nullptr;   // the Processes page
    DeviceNavigator* devices = nullptr;      // the Performance page
    Page* services = nullptr;
    Page* history = nullptr;
};
// `cx` has to last longer than the pages do.
PageSet makePages(const PageContext& cx);

// Builds one page anew, to take the place of one that has failed: a different object, which knows
// nothing of the old one and reads its settings like any page at start. If it is one of those that
// `set` names, it is the one named there from now on. Null: it could not be built either (said in
// the same way as at the start), and `set` is as it was.
//
// The old object is done with from the moment it threw: the window takes it out and destroys it, and
// asks nothing else of it. It lets go of what it holds outside itself in onRemoved() - what is still
// being worked on for it then finds nobody - and in its destructor.
std::unique_ptr<Page> makePage(const PageContext& cx, size_t entry, PageSet& set);

}   // namespace app
