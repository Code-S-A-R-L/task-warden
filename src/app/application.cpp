#include "app/application.h"

#include <objbase.h>

#include "app/messages.h"
#include "ui/canvas_context.h"

namespace app {

using namespace tw;

namespace {

// At the end of the program: how long the shell gets for what it was asked last (enough to start a
// program, not enough to notice), and the disk for the settings.
constexpr u32 kShellGraceMs = 400;
constexpr u32 kSettingsGraceMs = 2000;

void toastFromAnywhere(std::wstring text) {
    ui::Window::postMain([text = std::move(text)] {
        if (ui::Window* w = ui::Window::mainWindow()) w->toast(text, true);
    });
}

// Told by the threads of Lane and Workers. Something that fails is likely to fail again a second
// later: one message a minute is enough.
void tellOfFailure(const char* what) {
    static std::atomic<ULONGLONG> toldAt{0};
    const ULONGLONG now = GetTickCount64(), before = toldAt.load();
    if (before && now - before < 60'000) return;
    toldAt = now;
    toastFromAnywhere(L"Something in the background has failed: " + widen(what));
}

}   // namespace

App::App(ui::RenderContext& drawing) : graphics(drawing), files(drawing.images) {
    // (Neither of the two holds anything of this object: they may be called for as long as the process lives.)
    setBackgroundFailureHandler(tellOfFailure);
    settings.setProblemHandler([](const std::wstring& text) { toastFromAnywhere(text); });
}

App::~App() = default;

// ================================================================ samples
// Tells the window of the sample that is waiting. Called with snapMu_ held, by whoever has just
// changed something: so the two sides cannot each take the other to have done it. When Windows does
// not take the message (the window's queue is full), it is tried again with the next sample.
void App::tellWindow() {
    if (snapTarget_ && pendingSnap_ && !snapPosted_) snapPosted_ = PostMessageW(snapTarget_, msg::Snapshot, 0, 0) != 0;
}

void App::startSampling() {
    sampler.setInterval((u32)opt.refreshMs);
    // When Windows cannot give the sampler a thread, the window samples on a timer instead.
    // (The sampler's thread uses this object. It is waited for before that goes: see shutdown.)
    sampleOnUiThread = !sampler.start([this](std::shared_ptr<const Snapshot> s) {
        // The process history sees every sample, here on the sampler's thread: the window may skip
        // samples when it is busy or hidden, and must not be held up by the bookkeeping.
        procHistory.onSnapshot(*s);
        std::lock_guard lk(snapMu_);
        pendingSnap_ = std::move(s);
        tellWindow();
    });
}

void App::announceSamplesTo(HWND window) {
    std::lock_guard lk(snapMu_);
    snapTarget_ = window;
    snapPosted_ = false;   // (a message to another window does not count)
    tellWindow();
}

std::shared_ptr<const Snapshot> App::takeSample() {
    std::lock_guard lk(snapMu_);
    snapPosted_ = false;
    return std::exchange(pendingSnap_, nullptr);
}

bool App::sampleForgotten() const {
    std::lock_guard lk(snapMu_);
    return pendingSnap_ && !snapPosted_;
}

std::wstring App::startTracing() {
    std::wstring error;
    if (!tracer.start(error)) return error.empty() ? std::wstring(L"Windows did not start the trace") : error;
    sampler.setTraceIoSource([this](std::unordered_map<u32, TraceIo>& out) { return tracer.processIo(out); });
    return {};
}

// ================================================================ the end
// Which threads can reach this object or the window: the sampler's (joined by sampler.stop), and those of
// `workers`, of the lanes had from it, and of `actions` (all counted). All others - of the trace, the
// history, the settings, the file loader, the performance counters, and the lanes of the notification area
// icon, the taskbar probe and the install watch - share a state of their own with whoever made them. What
// they have to tell goes through ui::Window::postMain, which does nothing without a window. So they may be
// left behind, also after everything else has gone.
bool App::allOver() const {
    return workers->running() == 0 && actions->running() == 0;
}

bool App::shutdown(u32 graceMs) {
    if (shutDown_.exchange(true)) return allOver();
    // What is left of the grace, in milliseconds: for everything that is only given the chance to finish.
    const double until = monotonicSeconds() + graceMs / 1000.0;
    const auto left = [until] {
        return (u32)(std::max(0.0, until - monotonicSeconds()) * 1000.0);
    };
    workers->end();
    actions->end();
    announceSamplesTo(nullptr);
    settings.save();   // (written on another thread, while this one winds up the rest)
    // First what has to happen: sampling ends, the kernel trace session is closed (it would stay behind),
    // the history and the settings are written. Each has its own limit.
    sampler.stop();
    startupMark(L"shutdown: sampling stopped");
    tracer.close();
    procHistory.stop();   // writes what is still waiting to be written; a start still reading its files gives up
    startupMark(L"shutdown: trace closed, history written");
    settings.flush(kSettingsGraceMs);
    startupMark(L"shutdown: settings written");
    // Then what loses nothing by being cut off, for as long as is left of the grace: on a machine that is
    // starved, work that waits for Explorer or a service does not come back while the starving lasts.
    workers->waitIdle(left());
    files.shutdown();
    actions->waitIdle(std::min<u32>(kShellGraceMs, left()));
    startupMark(L"shutdown: background work over, or left behind");
    return allOver();
}

// ================================================================ work for the user
void showWorkFailed(const std::wstring& why) {
    if (ui::Window* w = ui::Window::mainWindow()) w->toast(why, true);
}

void App::shellAction(std::function<std::wstring()> action, std::function<void()> onSuccess,
                      std::function<void()> always) {
    // With Explorer hung, everything that goes through it stays under way. There is no use in
    // piling up more than this.
    constexpr int kMostAtOnce = 8;
    const auto finish = [onSuccess = std::move(onSuccess), always = std::move(always)](const std::wstring& error) {
        ui::Window::postMain([error, onSuccess, always] {
            if (!error.empty())
                showWorkFailed(error);
            else if (onSuccess)
                onSuccess();
            if (always) always();
        });
    };
    if (actions->running() >= kMostAtOnce) {
        finish(L"Windows has not finished what it was asked to do before. Explorer may have stopped responding.");
        return;
    }
    const bool started = actions->run([action = std::move(action), finish] {
        std::wstring error;
        try {
            // The shell wants a single-threaded apartment on the thread that calls it.
            const bool com = haveDll(L"ole32.dll") &&
                             SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
            ScopeExit leave{[com] {
                if (com) CoUninitialize();
            }};
            error = action();
        } catch (const std::bad_alloc&) {
            error = L"Out of memory";
        } catch (const std::exception& e) {
            error = L"That did not work: " + widen(e.what());
        }
        finish(error);
    });
    if (!started) finish(L"Windows has no thread to do this with");
}

}   // namespace app
