// The application: everything the window and its pages work with, and how it ends. There is one, made in
// main.cpp and handed on from there; nothing reaches it in any other way. A page does not see it: it gets a
// PageContext, which the main window puts together from its parts.
#pragma once

#include "app/file_cache.h"
#include "app/lane.h"
#include "app/settings.h"
#include "core/etw.h"
#include "core/history.h"
#include "core/process.h"
#include "views/options.h"
#include "views/page_context.h"
#include "views/series.h"
#include "views/view_tasks.h"

namespace ui {
class RenderContext;
}

namespace app {

class App final : public LatestSamples {
public:
    // On the window's thread. `drawing` has to last longer than this: see `graphics`.
    explicit App(ui::RenderContext& drawing);
    ~App() override;
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // ---- from any thread
    // Each of these waits for other things than the other, so that nothing the user asks for ever
    // queues behind something that is stuck: an administrator question that nobody answers costs
    // nothing. (What goes on all the time and may get stuck - the notification area icon, the
    // settings file, the taskbar probe - has a lane of its own, with whoever needs it.)
    // what the user asked for and the shell does: each on a thread of its own (see shellAction)
    const std::shared_ptr<Workers> actions = std::make_shared<Workers>();
    // everything else that runs beside the window
    const std::shared_ptr<Workers> workers = std::make_shared<Workers>();
    tw::EventTracer tracer;           // kernel event tracing (running only when elevated)
    tw::ProcessHistory procHistory;   // every process that started, kept after it has gone (see core/history.h)
    tw::Sampler sampler;

    // ---- on the UI thread only
    // What everything that draws has in common (ui/canvas_context.h): handed to every window that is made,
    // and where the icons of programs go.
    ui::RenderContext& graphics;
    Settings settings;
    Options opt;
    std::shared_ptr<const tw::Snapshot> snap;   // the latest sample; null before the first
    // (shared with whoever holds a ring of it: see PerfSeries::share)
    const std::shared_ptr<PerfSeries> series = std::make_shared<PerfSeries>();
    FileCache files;
    Background work{workers};    // what runs on `workers` and comes back with a result
    Background asked{actions};   // the same on `actions`

    // Starts the kernel trace, for a copy with administrator rights, and has the sampler use what it
    // tells about the disk and network traffic of each process. An error message, or nothing. Takes a
    // moment: not on the UI thread. Two threads may call it at once.
    std::wstring startTracing();

    // Everything that has to be over, or written down, before the process may end: background work
    // gets `graceMs` to finish, sampling stops, the kernel trace session is closed (it would outlive
    // the process), the history and the settings are written. Does its work once; later calls only
    // answer.
    // True: no thread is left that could reach this object, or the window. It may be destroyed. False:
    // work that did not come back within the grace may still be using both. Then nothing may be taken
    // down, and the process has to be ended as it is (tw::endProcess).
    bool shutdown(tw::u32 graceMs);

    // What the user asked for and the shell does (see PageHost::shellAction). An error is shown as a
    // toast in the main window.
    void shellAction(std::function<std::wstring()> action, std::function<void()> onSuccess = {},
                     std::function<void()> always = {});

    // ---- the way of a sample from the sampler's thread to the window (latest wins). The sampler
    // starts before the window exists, so the first sample is usually ready by the time the first
    // frame has been drawn.
    void startSampling();
    // From now on `window` is told of samples (msg::Snapshot), of one that is waiting at once. Null:
    // nobody is.
    void announceSamplesTo(HWND window);
    std::shared_ptr<const tw::Snapshot> takeSample();   // the one that is waiting, if any
    // A sample is waiting that the window could not be told of: its queue was full. For the window
    // to ask now and then.
    bool sampleForgotten() const;
    bool sampleOnUiThread = false;   // no sampler thread could be created: the window's timer samples

    // LatestSamples
    const std::shared_ptr<const tw::Snapshot>& latest() const override { return snap; }
    void refreshNow() override { sampler.refreshNow(); }
    void setDetailPid(tw::u32 pid) override { sampler.setDetailPid(pid); }

    // ---- how this copy was started: set before there is a window, and not changed again
    ThisRun run;             // ... what the pages are told of it
    bool summoned = false;   // by Ctrl+Shift+Esc (standing in for Task Manager) or --summon
    // the arguments a copy that takes over from this one gets (see Args::relaunchArgs)
    std::wstring relaunchArgs;
    std::wstring rescueArguments;   // more arguments for the copy on the rescue screen; empty: none
    // behind the name in the title of the window, when this is no ordinary copy; empty: it is
    std::wstring titleMark;
    // What this copy may do beside having a window: all of it, for the one a person works with. The copy on
    // the rescue screen leaves these things to the copy that opened it.
    struct Leave {
        enum class Settings : tw::u8 {
            Own,        // the settings file is this copy's to read and to write
            ReadOnly,   // it belongs to another one
            None,       // it is not even read: everything has its default
        } settings = Settings::Own;
        bool historyFiles = true;   // to keep the process history in files; else in memory only
        bool trayIcon = true;       // to have an icon in the notification area
        bool readouts = true;       // to show the readout on the taskbar and the overlay
    } may;

private:
    void tellWindow();
    bool allOver() const;
    // These change together, under snapMu_: snapPosted_ says that the window has been told of the
    // sample that is waiting.
    mutable std::mutex snapMu_;
    std::shared_ptr<const tw::Snapshot> pendingSnap_;
    bool snapPosted_ = false;
    HWND snapTarget_ = nullptr;
    std::atomic<bool> shutDown_{false};
};

// Shows an error in the main window, if there is one. UI thread.
void showWorkFailed(const std::wstring& why);

}   // namespace app
