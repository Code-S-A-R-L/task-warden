// Every setting the program keeps: its key in the file, its type, its default and what it may be.
// SettingsStore::get() and set() take these; a key is spelled nowhere else. (Settings of other names that
// are found in the file, from a newer build say, are kept as they are.)
#pragma once

namespace app {

struct NumberKey {
    const wchar_t* name;
    int def, min, max;
};
struct FlagKey {
    const wchar_t* name;
    bool def;
};
struct TextKey {
    const wchar_t* name;
    const wchar_t* def;
};

namespace setting {
// ---- the window and general options (see views/options.h)
inline constexpr TextKey page{L"page", L"Processes"};   // the page that was open
inline constexpr TextKey window{L"window", L""};        // "left,top,right,bottom,maximized" in screen pixels
inline constexpr NumberKey refreshMs{L"refreshMs", 1000, 0, 60000};   // 0: updates are paused
inline constexpr NumberKey theme{L"theme", 0, 0, 2};
inline constexpr NumberKey zoom{L"zoom", 100, 50, 300};   // percent
inline constexpr FlagKey alwaysOnTop{L"alwaysOnTop", false};
inline constexpr FlagKey compactRows{L"compactRows", false};
inline constexpr FlagKey smoothScrolling{L"smoothScrolling", true};
inline constexpr FlagKey confirmEndTask{L"confirmEndTask", true};
inline constexpr NumberKey highlightSecs{L"highlightSecs", 4, 0, 60};
inline constexpr FlagKey showPseudoProcesses{L"showPseudo", true};
inline constexpr FlagKey verifySignatures{L"verifySignatures", false};
inline constexpr FlagKey minimizeToTray{L"minimizeToTray", false};
inline constexpr FlagKey closeToTray{L"closeToTray", false};
inline constexpr FlagKey historyOnDisk{L"historyOnDisk", true};
inline constexpr NumberKey historyDays{L"historyDays", 7, 1, 365};
inline constexpr FlagKey resolveAddresses{L"resolveAddresses", true};
inline constexpr FlagKey showTrayIcon{L"trayIcon", true};
// Of the web search, up to where the text goes, https only; empty: tw::kDefaultSearchAddress (see app::searchAddress).
inline constexpr TextKey searchAddress{L"search.address", L""};

// ---- the taskbar readout and the overlay (see ReadoutOptions in app/readout.h)
inline constexpr FlagKey readoutShow{L"readout.show", true};
inline constexpr TextKey readoutItems{L"readout.items", L""};
inline constexpr FlagKey overlayEnabled{L"overlay.enabled", false};
inline constexpr TextKey overlayItems{L"overlay.items", L""};
inline constexpr NumberKey overlayCorner{L"overlay.corner", 0, 0, 3};
inline constexpr TextKey overlayHotkey{L"overlay.hotkey", L"Ctrl+Shift+F10"};
inline constexpr TextKey pingHost{L"readout.pingHost", L"google.com"};
inline constexpr FlagKey bytesPerSecond{L"readout.bytesPerSecond", false};

// ---- the pages (column layouts are texts made by ui::Table::saveLayout)
inline constexpr NumberKey processesMode{L"proc.mode", 0, 0, 3};
inline constexpr FlagKey processesDetails{L"proc.details", false};
inline constexpr NumberKey processesDetailHeight{L"proc.detailHeight", 300, 140, 1200};
inline constexpr FlagKey processesSubtreeTotals{L"proc.subtreeTotals", true};
inline constexpr TextKey processesColumns{L"proc.columns", L""};
inline constexpr TextKey detailTab{L"detail.tab", L""};   // the tab's name; empty: the first one
inline constexpr NumberKey performanceRange{L"perf.range", 0, 0, 3};
inline constexpr FlagKey performancePerCore{L"perf.perCore", false};
inline constexpr FlagKey performanceKernel{L"perf.kernel", true};
inline constexpr NumberKey networkScope{L"net.scope", 0, 0, 2};
// tw::EventTracer class bits; -1: never chosen
inline constexpr NumberKey eventsClasses{L"events.classes", -1, -1, 0x7FFFFFFF};
inline constexpr FlagKey eventsAutoScroll{L"events.autoScroll", true};
inline constexpr TextKey eventsColumns{L"events.columns", L""};
inline constexpr NumberKey countersRange{L"counters.range", 0, 0, 3};
inline constexpr FlagKey countersNormalized{L"counters.normalized", true};
// tab-separated counter paths; a line break, which no saved text can hold: never chosen
inline constexpr TextKey countersList{L"counters.list", L"\n"};
inline constexpr NumberKey findMode{L"find.mode", 0, 0, 2};
inline constexpr NumberKey historyPaneHeight{L"history.paneHeight", 220, 110, 2000};
inline constexpr TextKey historyColumns{L"history.columns", L""};
inline constexpr TextKey historyMothersColumns{L"history.mothers.columns", L""};
inline constexpr TextKey countersColumns{L"counters.columns", L""};
inline constexpr TextKey findColumns{L"find.columns", L""};
inline constexpr TextKey networkColumns{L"net.columns", L""};
inline constexpr TextKey servicesColumns{L"services.columns", L""};
inline constexpr TextKey startupColumns{L"startup.columns", L""};
// (and "detail.cols.<name>", the column layout of the details pane's tab of that name: "detail.cols.threads")
}   // namespace setting

}   // namespace app
