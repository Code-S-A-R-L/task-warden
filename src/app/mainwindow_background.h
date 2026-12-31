// What runs beside the window from the start: the process history (reading back its files, and what
// Windows recorded by itself while no copy ran) and the kernel trace that tells which process causes
// which disk and network traffic.
//
// Started here, ended by App::shutdown. Everything is started on background threads, and none of it
// needs the window: what there is to tell the user goes to whichever main window there is.
#pragma once

#include <atomic>
#include <memory>
#include <string>

namespace app {

class App;

// For the UI thread. It has to last as long as the window does; the work it has started knows the
// application and no part of this object that it does not share.
class BackgroundServices {
public:
    explicit BackgroundServices(App& app) : app_(app) {}
    BackgroundServices(const BackgroundServices&) = delete;
    BackgroundServices& operator=(const BackgroundServices&) = delete;

    // Call once, when the application knows how this copy was started and which options it has.
    void start();
    // Any program with administrator rights can end the kernel trace. Starts it again when that has
    // happened, at most once a minute, and says once why it was gone. For now and then.
    void keepTracing();

private:
    // Of the kernel trace: shared with the thread that starts it.
    struct Trace {
        std::atomic<bool> starting{false};
        std::atomic<bool> problemTold{false};   // since it last ran: it is not said again every minute
        void tellWithout(const std::wstring& why);
    };
    void startHistory();
    bool mayTrace() const;
    void startTrace();

    App& app_;
    double triedAt_ = 0;   // when the trace was last started or tried to be
    const std::shared_ptr<Trace> trace_ = std::make_shared<Trace>();
};

}   // namespace app
