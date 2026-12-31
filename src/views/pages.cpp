#include "views/pages.h"

#include <exception>

#include "views/view_tasks.h"

namespace app {

using namespace tw;

namespace {

struct Entry {
    const wchar_t* name;
    // names the page in `set` if it is one of those that are named there
    std::unique_ptr<Page> (*make)(const PageContext& cx, PageSet& set);
};
// In the order of the navigation rail.
constexpr Entry kEntries[] = {
    {L"Processes",
     [](const PageContext& cx, PageSet& set) {
         ProcessNavigator* processes = nullptr;
         auto page = makeProcessesPage(cx, processes);
         set.processes = processes;
         return page;
     }},
    {L"Performance",
     [](const PageContext& cx, PageSet& set) {
         DeviceNavigator* devices = nullptr;
         auto page = makePerformancePage(cx, devices);
         set.devices = devices;
         return page;
     }},
    {L"Network",
     [](const PageContext& cx, PageSet&) {
         return makeNetworkPage(cx);
     }},
    {L"Services",
     [](const PageContext& cx, PageSet& set) {
         auto page = makeServicesPage(cx);
         set.services = page.get();
         return page;
     }},
    {L"Startup",
     [](const PageContext& cx, PageSet&) {
         return makeStartupPage(cx);
     }},
    {L"History",
     [](const PageContext& cx, PageSet& set) {
         auto page = makeHistoryPage(cx);
         set.history = page.get();
         return page;
     }},
    {L"Events",
     [](const PageContext& cx, PageSet&) {
         return makeEventsPage(cx);
     }},
    {L"Counters",
     [](const PageContext& cx, PageSet&) {
         return makeCountersPage(cx);
     }},
    {L"Find",
     [](const PageContext& cx, PageSet&) {
         return makeFindPage(cx);
     }},
};

// Writes down that a page was left out, and has the window say so - from its message loop, so nothing is
// shown before there is something to show it in.
void reportMissingPage(const PageContext& cx, const wchar_t* name, const std::string& reason) {
    try {
        const std::wstring text = format(L"The %s page could not be opened and is left out", name) +
                                  (reason.empty() ? L"" : L": " + widen(reason));
        startupMark(text);
        cx.work.executor()->onWindowThread([&cx, text] { cx.host.say(text, true); });
    } catch (const std::bad_alloc&) {
        // No memory even for the message. The page is missing from the rail, which is all that can be said.
    }
}

}   // namespace

std::unique_ptr<Page> makePage(const PageContext& cx, size_t entry, PageSet& set) {
    if (entry >= std::size(kEntries)) return nullptr;
    std::string reason;
    try {
        return kEntries[entry].make(cx, set);   // (it names the page last, when nothing can fail any more)
    } catch (const std::bad_alloc&) {
        // (reported without a reason, which would need memory of its own)
    } catch (const std::exception& e) {
        reason = e.what();
    } catch (...) {
        reason = "unknown error";
    }
    reportMissingPage(cx, kEntries[entry].name, reason);
    return nullptr;
}

PageSet makePages(const PageContext& cx) {
    PageSet set;
    set.pages.reserve(std::size(kEntries));
    set.made.reserve(std::size(kEntries));
    for (size_t entry = 0; entry < std::size(kEntries); ++entry) {
        std::unique_ptr<Page> page = makePage(cx, entry, set);
        if (!page) continue;
        set.pages.push_back(std::move(page));
        set.made.push_back(entry);
    }
    return set;
}

}   // namespace app
