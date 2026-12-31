// What a page is given when it is made: the window around it, and those parts of the program it works with.
// There is no other way to any of them, so a page can be made with others in their place.
#pragma once

#include "core/common.h"
#include "views/options.h"
#include "views/page_host.h"
#include "views/program_files.h"
#include "views/series.h"
#include "views/settings_store.h"

namespace tw {
class EventTracer;
class ProcessHistory;
struct Snapshot;
}   // namespace tw

namespace app {

class Background;   // views/view_tasks.h

// How this copy of the program was started, as far as pages go by it. Set before there is a page, and not
// changed again.
struct ThisRun {
    bool elevated = false;      // it has administrator rights
    bool rescueChild = false;   // it is the copy shown on the rescue screen
    tw::u32 watcherPid = 0;     // ... and this process will take the user back to their desktop; 0: none
    // its window is never shown: whoever started it has it drawn into pictures, as if somebody saw
    // it
    bool offScreen = false;
    // Its window is on the user's desktop, like that of any program.
    bool onDesktop() const { return !rescueChild && !offScreen; }
};

// The samples as the window has them. For the window's thread.
class LatestSamples {
public:
    virtual ~LatestSamples() = default;
    virtual const std::shared_ptr<const tw::Snapshot>& latest() const = 0;   // null: there has been none yet
    virtual void refreshNow() = 0;                                           // the next one now, and not when it is due
    virtual void setDetailPid(tw::u32 pid) = 0;   // with the threads of this process from now on (0: of none)
};

// Handed on by reference. What it names lasts longer than every page, and longer than all work the pages
// have given to `work`: the program ends without taking anything down as long as some of it is still
// running (see App::shutdown). So such work may hold references to `tracer` and `history`, which any
// thread may use. Everything else in here is for the window's thread.
struct PageContext {
    PageHost& host;
    LatestSamples& samples;
    PerfSeries& series;   // what the graphs draw
    ProgramFiles& files;
    const Options& options;
    SettingsStore& settings;
    const ThisRun& run;
    Background& work;          // for everything that may take a moment
    tw::EventTracer& tracer;   // the kernel trace: it runs only with administrator rights
    tw::ProcessHistory& history;
    // Starts the kernel trace, and has the samples say what each process does on disk and network. An error
    // message, or nothing. Takes a moment: not on the window's thread. Two threads may call it at once.
    std::function<std::wstring()> startTracing;
};

}   // namespace app
