#include "app/mainwindow_background.h"

#include "app/application.h"
#include "core/bootcapture.h"

namespace app {

using namespace tw;

namespace {

void tell(const std::wstring& problem) {
    ui::Window::postMain([problem] { showWorkFailed(problem); });
}

}   // namespace

// (Work that has not come back when the program ends still uses the application: then the process ends
// without taking it down, see App::shutdown.)
void BackgroundServices::startHistory() {
    const bool ownFiles = app_.may.historyFiles;
    // It is fed by every sample, and by kernel process events once the trace is running.
    const bool started =
        app_.workers->run([&app = app_, ownFiles, keep = app_.opt.historyOnDisk, days = app_.opt.historyDays] {
            if (app.workers->ending()) return;   // closed before this thread got going
            ProcessHistory::Config hc;
            hc.keepOnDisk = ownFiles && keep;
            if (ownFiles) hc.dir = historyDir();
            hc.keepDays = (u32)days;
            hc.sweep = ownFiles;   // this copy keeps the files: it is the one that lets old ones go
            app.procHistory.start(hc, app.tracer);
            // What Windows recorded by itself since it started (capture from boot), if that is switched
            // on and this copy has the rights to read it. Closing the program meanwhile loses nothing:
            // the recording stays where it is until a history has taken it (see importBootCapture).
            if (ownFiles && bootCaptureRefusal().empty() && !app.workers->ending() && bootCaptureState().on) {
                size_t added = 0;
                importBootCapture(app.procHistory, added);
            }
        });
    if (!started) tell(L"Windows is out of threads: no process history is kept in this run");
}

// ---------------------------------------------------------------- the kernel trace
// Only a copy with administrator rights may trace. The copy on the rescue screen does not: the one
// that opened it is tracing already, and a second trace would cost memory for nothing.
bool BackgroundServices::mayTrace() const {
    return app_.run.elevated && app_.run.onDesktop();
}

// Without the trace the disk and network columns of the process list stay empty: say why.
void BackgroundServices::Trace::tellWithout(const std::wstring& why) {
    if (!problemTold.exchange(true)) tell(L"Disk and network figures per process are not available: " + why);
}

void BackgroundServices::startTrace() {
    if (trace_->starting.exchange(true)) return;
    triedAt_ = monotonicSeconds();
    const bool started = app_.workers->run([&app = app_, trace = trace_] {
        const ScopeExit done{[&trace] {
            trace->starting = false;
        }};
        const std::wstring error = app.startTracing();
        if (error.empty())
            trace->problemTold = false;
        else
            trace->tellWithout(error);
    });
    if (started) return;
    trace_->starting = false;
    trace_->tellWithout(L"Windows is out of threads");
}

void BackgroundServices::start() {
    startHistory();
    if (mayTrace()) startTrace();
}

void BackgroundServices::keepTracing() {
    constexpr double kRetrySeconds = 60.0;
    if (!mayTrace() || trace_->starting || app_.workers->ending() || app_.tracer.running() ||
        monotonicSeconds() - triedAt_ < kRetrySeconds)
        return;
    if (const std::wstring why = app_.tracer.lastError(); !why.empty()) trace_->tellWithout(why);
    startTrace();
}

}   // namespace app
