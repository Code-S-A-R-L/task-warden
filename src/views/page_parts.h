// What the pages have in common beside their lists: the summary in the toolbar, typing that goes to
// the filter box, copying, the web search, the name of a file to save to, and reading something in the
// background one time after the other.
#pragma once

#include "ui/widget_menu.h"
#include "views/page.h"
#include "views/page_context.h"

namespace app {

// Draws a line of text between the last toolbar widget and the global controls, if there is room.
void paintToolbarSummary(ui::Canvas& c, const Page& page, float toolbarEnd, const std::wstring& text);

// A character typed on a page, outside any text box, starts filtering: it goes to the filter box.
// True: it was taken.
bool typeToFilter(const PageContext& cx, wchar_t ch);

// Copies text to the clipboard and says so ("Copied <what>"; `what` may be empty), or says that it
// did not work: another program may be holding the clipboard.
void copyText(const PageContext& cx, const std::wstring& text, const std::wstring& what);

// The web search behind "Search online", as it is set (setting::searchAddress): the address up to
// where the text goes, for tw::searchOnline(), and what to call the service in a menu
// ("google.com"). What is searched for - the names of processes and services, addresses - is sent
// there, so whoever offers the search says where to.
std::wstring searchAddress(const SettingsStore& settings);
std::wstring searchServiceName(const SettingsStore& settings);
// Adds a menu item that looks something up on the web: "<label> (google.com)".
ui::MenuItem& addWebSearch(const PageContext& cx, ui::Menu& m, const std::wstring& label, std::wstring query);

// "events_20261230_224105.csv": the name suggested for a file saved now.
std::wstring datedFileName(const wchar_t* what, const wchar_t* extension);

// One thing at a time: a page's list being read on another thread. A request made while a read is
// under way is remembered, so that whatever changed in the meantime is not missed.
//
// The read holds a ticket, and after it the result on its way to the UI thread does. However that
// ends - delivered, dropped because the program is short of memory, thrown away with the page - the
// ticket is gone and the next request can start a read. While a Windows component does not answer,
// the ticket stays, so that not one more thread is sent after the first.
class BackgroundRead {
public:
    // The ticket for a read to start now; null: one is under way already, and another is wanted
    // when it is done.
    std::shared_ptr<void> request();
    // To be called first when the result is here. True: something asked again meanwhile.
    bool arrived();
    bool busy() const { return !ticket_.expired(); }
    // The read has been going on for so long that the page should say so.
    bool overdue() const { return busy() && tw::monotonicSeconds() - startedAt_ > kPatienceSeconds; }

private:
    static constexpr double kPatienceSeconds = 10.0;
    std::weak_ptr<void> ticket_;
    double startedAt_ = 0;
    bool again_ = false;
};

}   // namespace app
