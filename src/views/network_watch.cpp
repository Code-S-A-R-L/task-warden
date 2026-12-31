#include "views/network_watch.h"

namespace app {

using namespace tw;

void EndpointWatch::track(const std::vector<Connection>& table, const Look& look,
                          const std::function<std::wstring(u32 pid)>& processName) {
    const double breakAfter = std::max((double)look.highlightSecs, 2.0 * look.refreshMs / 1000.0) + 1.0;
    const bool goesOn = look.complete && watching_ && look.now - lastLook_ <= breakAfter;
    watching_ = look.complete && look.onShow;
    lastLook_ = look.now;
    if (!goesOn) {
        endpoints_.clear();
        gone_.clear();
    }

    // The endpoints of last time that have not been found again so far. (No two rows of a reading
    // are equal: a process that has the same one open several times over has numbered ones, see
    // Connection::twin.)
    std::unordered_map<Connection, Endpoint*, ConnectionHash> before;
    before.reserve(endpoints_.size());
    for (Endpoint& e : endpoints_)
        before.emplace(e.c, &e);
    std::vector<Endpoint> next;
    next.reserve(table.size());
    for (const Connection& c : table) {
        Endpoint e{c, processName(c.pid)};
        if (auto it = before.find(c); it != before.end()) {
            e.firstSeen = it->second->firstSeen;
            before.erase(it);
        } else if (goesOn) {
            e.firstSeen = look.now;
        }
        next.push_back(std::move(e));
    }
    for (auto& [c, e] : before)
        gone_.push_back(Gone{std::move(*e), look.now});
    endpoints_ = std::move(next);
    std::erase_if(gone_,
                  [&](const Gone& g) { return look.highlightSecs <= 0 || look.now - g.at > look.highlightSecs; });
}

}   // namespace app
