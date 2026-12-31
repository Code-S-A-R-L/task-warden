// What the Network page knows about the endpoints beyond the table Windows gives: which of them are new,
// and which have just gone. Knows nothing of the page, of the clock or of the running program: it is given
// one table after the other, with the time each was read.
#pragma once

#include <limits>

#include "core/netconn.h"

namespace app {

class EndpointWatch {
public:
    static constexpr double kBeforeWeLooked = -std::numeric_limits<double>::infinity();
    struct Endpoint {
        tw::Connection c;
        std::wstring process;                 // its name
        double firstSeen = kBeforeWeLooked;   // kBeforeWeLooked: it was there when the page began to look
    };
    struct Gone {
        Endpoint e;
        double at = 0;   // when it was found to have gone
    };
    // How the table was read.
    struct Look {
        double now = 0;          // in seconds, by a clock that only goes forward
        bool complete = true;    // every row is in the table
        bool onShow = true;      // the page is, and goes on looking
        int highlightSecs = 0;   // how long new and closed endpoints are marked; 0: not at all
        int refreshMs = 0;       // the time between two looks; 0: updates are paused
    };

    // Compares the table with the one before: what is new is marked, and what has gone stays listed for a
    // moment. Both say "just now", which is only known when the page looked just now, too: after a break
    // (another page was open, the window was hidden, updates were paused) everything counts as having been
    // there before. What is missing from a table that is not complete has not gone either, and is nothing
    // new when it is back: such a table is a break too.
    // `processName` is asked for the name of the process with that id.
    void track(const std::vector<tw::Connection>& table, const Look& look,
               const std::function<std::wstring(tw::u32 pid)>& processName);
    void pause() { watching_ = false; }   // the page is not looking any more: the next table comes after a break

    const std::vector<Endpoint>& endpoints() const { return endpoints_; }
    const std::vector<Gone>& gone() const { return gone_; }   // closed a moment ago

private:
    std::vector<Endpoint> endpoints_;
    std::vector<Gone> gone_;
    bool watching_ = false;   // the page has been on show since its last look at the table
    double lastLook_ = 0;
};

}   // namespace app
