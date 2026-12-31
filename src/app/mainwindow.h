// The main window: holds the pages, moves between them, hands them every sample, and connects them
// with what is around them.
//
// What it is made of, each with a file of its own:
//   mainwindow_frame       the navigation rail, the status bar, the search box and the global buttons
//   mainwindow_menu.cpp    the Settings menu, the notification area icon's menu, the About box
//   mainwindow_setup       installing, updating, what is registered with Windows, handing over to another copy
//   mainwindow_background  what is started beside the window: the process history and the kernel trace
//   mainwindow_placement   where the window was the last time, as the settings keep it
//   summon                 coming forward over whatever has the screen (Ctrl+Shift+Esc)
//   tray_icon              the icon in the notification area
#pragma once

#include "app/application.h"
#include "app/mainwindow_setup.h"
#include "app/messages.h"
#include "app/summon.h"
#include "app/tray_icon.h"
#include "core/owned.h"
#include "core/resilience.h"
#include "ui/widget_window.h"
#include "views/pages.h"

namespace app {

class BackgroundServices;
class Instance;
struct OtherCopy;
class Readouts;
class RootView;
class WindowAttendant;   // app/seams.h
namespace hooks {
class WindowAccess;   // src/hooks: only in a program made for tests
}

// What every page is given. A part of the main window that has to be there for longer than the pages; they
// belong to ui::Window, so this is a base of the main window in front of that one.
struct HeldContext {
    const PageContext context_;
};

class MainWindow : public PageHost, private HeldContext, public ui::Window {
public:
    // Both have to outlive the window.
    MainWindow(App& app, BackgroundServices& services);
    ~MainWindow() override;
    App& app() const { return app_; }

    bool init(bool show, bool activate = true);
    // How other copies of the program reach this one (see app/instance.h). It has to outlive the window.
    void setInstance(Instance& instance) {
        instance_ = &instance;
        summoner_.setInstance(instance);
    }
    // Another program that says it is Task Warden runs beside this one (see Instance::beside); null: none.
    const OtherCopy* otherCopy() const;
    // Whoever attends to this window in a test, from now on (app/seams.h). In the program that is handed
    // out nobody does. Before init().
    void setAttendant(std::unique_ptr<WindowAttendant> attendant);

    // ---- pages
    // Each page has its place in the navigation rail, also while there is no page for it (see PageSlot).
    int pageCount() const { return (int)slots_.size(); }
    const std::wstring& pageName(int i) const { return slots_[(size_t)i].name; }   // (0 <= i < pageCount())
    wchar_t pageGlyph(int i) const { return slots_[(size_t)i].glyph; }
    Page* page(int i) { return i >= 0 && i < pageCount() ? slots_[(size_t)i].page : nullptr; }   // null: there is none
    int currentIndex() const { return current_; }
    Page* currentPage() { return page(current_); }
    ProcessNavigator* processes() { return named_.processes; }
    Page* processesPage() { return dynamic_cast<Page*>(named_.processes); }   // the same one, as a page
    int pageIndex(std::wstring_view name) const;                              // -1: there is no page of that name
    void showPage(int index);
    bool showPage(std::wstring_view name);   // false: there is no page of that name
    void showProcesses();
    void goToProcess(u32 pid) override;
    // Selects the process a person means by this (an id, or a name: see tw::resolveTargets) in the
    // process list, with the first sample there is. The page shown stays the same.
    void selectWhenListed(const std::wstring& typed);
    void goToService(const std::wstring& name) override;
    void goToPerformance(DeviceType device);

    // ---- the search box
    void focusSearch(wchar_t initial = 0) override;
    void setSearchText(const std::wstring& text) override;   // what the box shows; the page is not told
    void applyFilter(const std::wstring& text);              // both

    // ---- what else pages ask for (see views/page_host.h)
    void say(const std::wstring& text, bool error = false) override { toast(text, error); }
    ui::Window& window() override { return *this; }
    void pickSaveFile(const SaveAs& what, std::function<void(const std::wstring&)> done) override;
    void shellAction(std::function<std::wstring()> action, std::function<void()> onSuccess = {},
                     std::function<void()> always = {}) override;
    bool listsHeld() const override { return frozen_; }

    // ---- global controls
    void setRefreshInterval(int ms);   // 0: paused
    void togglePause();
    void setAlwaysOnTop(bool on);
    void setZoomPercent(int percent);
    void stepZoom(int direction);   // to the next larger (1) or smaller (-1) of kZoomSteps
    void setResolveAddresses(bool on) override;
    void runNewTask() override;
    void showSettingsMenu(ui::Point at);
    void showAbout();
    void optionsChanged();   // App::opt has been changed: store it and act on it
    // really ends the program (the close button may only hide the window: see Options::closeToTray)
    void exitApp();

    // ---- setup (mainwindow_setup.cpp). What needs administrator rights has Windows ask for them.
    void installThisCopy();
    void setTaskManagerReplacement(bool replace);
    void setStartAtSignIn(bool on);
    // Capture from boot (core/bootcapture.h): explains what turning it on or off does, and asks.
    // `changed` runs once that is through, whatever the outcome (not when the answer was no).
    void toggleBootCapture(std::function<void()> changed = {}) override;
    void restartElevated() override;
    // another build was installed under the running copy: start it and step aside
    void restartIntoNewBuild();
    // Such a build is there; and which one it is (nothing: that could not be told).
    bool buildWaiting() const { return installWatch_.replaced(); }
    const std::optional<tw::BuildId>& waitingBuild() const { return installWatch_.replacedBy(); }

    // ---- being seen
    // shows the window, wherever it was: hidden, minimized, never shown yet
    void showNow();
    // Comes forward, in front of whatever has the screen (see app/summon.h). `wasInFront`: the window
    // that had the foreground before ours was shown, when the caller knows it.
    void summon(HWND wasInFront = nullptr);
    OnScreen onScreenProbe();   // does the display really show this window?
    void openRescueScreen();

protected:
    bool onAccelerator(const ui::KeyEvent& e) override;
    bool onMessage(UINT message, WPARAM wp, LPARAM lp, LRESULT& result) override;
    bool onCloseRequest() override;
    void onDestroyed() override;
    void onRendered() override;
    void onToast(const std::wstring& text, bool error) override;
    void onThemeChanged() override;
    void onScaleChanged() override;
    bool onMenuKey() override;   // F10 and ALT open the Settings menu
    // short of memory, lists jump instead of gliding
    bool motionAllowed() const override { return tw::budget() > tw::Budget::Lean; }

private:
    friend class hooks::WindowAccess;

    // ---- setting up
    void buildPages();
    void watchDisplay();
    void createReadouts();
    void showFirstTime(bool show, bool activate);
    bool startTimer(UINT_PTR id, UINT ms);

    void fitIconSize();   // icons in the size that lists draw them at in this scale

    // ---- messages
    void noteInput(UINT message, WPARAM wp);
    bool onTimer(UINT_PTR id);
    void onTick();
    bool tickWanted();
    void syncTick();
    void onTrayMessage(WPARAM wp, LPARAM lp);
    void onSizeChanged(WPARAM how);
    void onDisplayPower(const POWERBROADCAST_SETTING& setting);
    void onSessionEnd();
    void onInstallLooked(bool justReplaced);

    // ---- samples
    void onSampleReady();
    void applySnapshot(std::shared_ptr<const tw::Snapshot> snap);
    void applyBudget(const tw::SystemStats& sys);
    enum class Recipients {
        All,
        Background,   // only pages that keep records of their own while nobody sees them
        CatchUp,      // the others: they have not had this sample yet
    };
    void deliver(const std::shared_ptr<const tw::Snapshot>& snap, Recipients to);
    bool onScreen() const;
    void setInteractive(bool on);
    void cameIntoView();
    void updateTray();
    // The menu of the notification area icon: what it offers.
    enum class TrayChoice : UINT { Nothing, ShowOrHide, OnTop, Pause, Exit };
    tw::Owned<HMENU, DestroyMenu> makeTrayMenu(bool shown) const;
    void onTrayChoice(TrayChoice chosen, bool shown);
    void showTrayMenu(POINT at);

    // ---- pages that fail
    // One misbehaving page must not take the program down. A page that throws while it is given a
    // sample is taken out of the window and destroyed: whatever state the exception has left it in,
    // nothing is asked of it any more, and what was still being worked on for it finds nobody. A
    // notice stands in its place, and a few samples later the page is built anew. After several
    // failures in a row that is left to the user ("Try again").
    // (Anything else a page may throw at any other time ends the program, and crash recovery
    // restarts it: see core/resilience.h.)
    struct PageSlot {
        Page* page = nullptr;   // null: taken out
        // what stands for it among the widgets of the window: the page, or an empty one
        ui::Widget* place = nullptr;
        // that empty one, made beforehand: taking a page out needs next to no memory
        std::unique_ptr<ui::Widget> spare;
        size_t entry = 0;   // which page it is, for makePage()
        std::wstring name;
        wchar_t glyph = 0;
        int built = 1;          // how often it has been
        bool stopped = false;   // it is out, and not built again by itself
        int failures = 0;
        u64 lastAt = 0, retryAt = 0;   // in samples (see samples_)
        std::wstring what;
    };
    template <class F>
    bool guarded(Page* p, F call);   // false: it failed, or there was not enough memory for it
    void pageFailed(Page* p, const std::wstring& what);
    void takeOut(PageSlot& slot);
    void unname(const Page* p);
    void rebuildPage(PageSlot& slot, const std::shared_ptr<const tw::Snapshot>& snap);
    void retryCurrentPage();
    void syncPages();              // shows the current page, or the notice in its place
    void syncSearchBox(Page& p);   // the search box shows what this page filters by

    int indexOf(const Page* p) const;                        // -1: not one of the pages
    void goToPage(const Page* p) { showPage(indexOf(p)); }   // (null: stays where it is)

    // ---- options that need more than being stored
    void tellPagesOfOptions();
    void savePlacement();
    void saveAll();
    // a click on the readout or the icon: show the window and bring it forward
    void openFromOutside();
    void askPingHost();
    ui::MenuItem& addToggle(ui::MenuItem& to, const wchar_t* id, std::wstring text, bool Options::* option);
    void addDisplayItems(ui::Menu& m);
    void addHistoryItems(ui::MenuItem& parent);
    void addSetupItems(ui::Menu& m);
    void runSetupStep(std::function<std::wstring()> step, std::function<void(const InstallView&)> done,
                      std::function<void()> always = {});
    // `then` runs in any case; bootCapture_ says whether it could be told
    void lookUpBootCapture(std::function<void()> then = {});
    std::wstring successorArguments() const;   // the command line for a copy that takes over from this one

    App& app_;
    BackgroundServices& services_;

    // The end of anything in flight for this window: what runs in the background hands its result
    // over only while this says true.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

    // ---- pages
    RootView* root_ = nullptr;
    std::vector<PageSlot> slots_;   // made once; the pages are owned by root_
    // which of them are the ones others go to; null: could not be built, or is out
    PageSet named_;
    // the place of the process list; -1: it could not be built at the start
    int processesAt_ = -1;
    int current_ = -1;

    std::wstring selectTyped_;   // see selectWhenListed; empty: nothing (any more)

    // ---- samples
    u64 samples_ = 0;   // how many have been applied
    // one has arrived and is held back until input and painting have had their turn
    bool sampleWaiting_ = false;
    bool servedSinceSample_ = true;   // they have, since the last one was applied
    bool viewsCurrent_ = true;        // the views show the latest sample
    double deliveredAt_ = 0;          // when they last got one
    bool frozen_ = false;             // they are held still while Ctrl is down
    int zoomWheel_ = 0;               // what the wheel has turned with Ctrl down and not yet zoomed by
    bool covered_ = false;            // the window is behind another program's (see hiddenBehind)
    bool interactive_ = false;        // what Windows was last told about our being on screen
    bool displayOn_ = true;
    tw::Budget lastBudget_ = tw::Budget::Normal;
    double nextUiSample_ = 0;   // sampling on the UI thread, when no sampler thread could be created

    // ---- the window
    // it is drawn with the built-in font, because Windows ran out of what it takes, and the user
    // has been told
    bool plainDrawing_ = false;
    bool ticking_ = false;        // the tick timer runs
    bool timerRefused_ = false;   // Windows could not give us a timer, and the user has been told
    bool factsPending_ = false;   // file details arrived; a frame showing them is on its way
    // the window has been put in its place: from then on its place is worth saving
    bool placementKnown_ = false;
    bool maximizeWhenShown_ = false;   // it is hidden, and was maximized when the program last ran
    bool exiting_ = false;             // the program was told to end, not just to close its window
    int timelineStage_ = 0;            // 0 nothing drawn yet, 1 first frame, 2 first frame with data
    int lastIntervalMs_ = 1000;        // the update speed "resume" goes back to
    UINT taskbarCreated_ = 0;          // the message Explorer sends to every window when it has started

    // ---- the parts
    Instance* instance_ = nullptr;   // null: not told yet
    Summoner summoner_{app_, *this};
    TrayIcon tray_;
    // the taskbar readout and the overlay on full-screen programs (app/readout.h)
    std::unique_ptr<Readouts> readouts_;
    InstallWatch installWatch_{[this](bool justReplaced) {
        onInstallLooked(justReplaced);
    }};
    std::optional<bool> bootCapture_;   // is capture from boot on? Empty: not looked up yet
    // something registered with Windows is being changed; Windows may be asking the user
    bool setupStepRunning_ = false;
    std::unique_ptr<WindowAttendant> attendant_;   // null: nobody
};

}   // namespace app
