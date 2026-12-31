#include "core/history_analysis.h"

namespace tw {

namespace hist {

std::vector<AncestryStep> ancestryFrom(const ProcRecord* first, const std::function<const ProcRecord*(u64)>& find) {
    constexpr size_t kLongestChain = 64;
    std::vector<AncestryStep> chain;
    if (!first) return chain;
    std::unordered_set<u64> seen{first->id};   // (a damaged file can make a process its own ancestor)
    chain.push_back(AncestryStep{*first, true, false});
    for (const ProcRecord* child = first; chain.size() < kLongestChain;) {
        const ProcRecord* up = child->parentId ? find(child->parentId) : nullptr;
        if (!up) {
            if (!child->ppid) break;
            AncestryStep step;   // an ancestor known only by number
            step.recorded = false;
            step.rec.pid = child->ppid;
            step.rec.start = child->parentStart;
            chain.push_back(std::move(step));
            break;
        }
        if (!seen.insert(up->id).second) break;
        AncestryStep step{*up, true, false};
        // Certain only when the child still runs, or when both ends are known.
        if (up->isEnded())
            step.goneBeforeChildEnded =
                !child->isEnded() || (!up->endNotSeen() && !child->endNotSeen() && up->end < child->end);
        chain.push_back(std::move(step));
        child = up;
    }
    return chain;
}

}   // namespace hist

namespace {

using RecordList = std::vector<const ProcRecord*>;

// Finds the programs that keep starting others. (A process nobody saw end has no known lifetime:
// it counts neither as a short-lived child nor as a program that exits.)
class MotherSearch {
public:
    MotherSearch(const RecordList& records, u64 now) : now_(now) {
        byId_.reserve(records.size());
        for (const ProcRecord* r : records) {
            byId_[r->id] = r;
            if (r->parentId) children_[r->parentId].push_back(r);
        }
        for (const ProcRecord* r : records)
            if (auto c = children_.find(r->id); c != children_.end()) consider(*r, c->second);
    }

    std::vector<MotherGroup> result() {
        std::vector<MotherGroup> out;
        for (auto& [key, found] : groups_) {
            MotherGroup& g = found.group;
            if (g.exits) g.typicalLifeSeconds = found.lifeTotal / std::max<u32>(1, g.runs);
            for (auto& [name, count] : found.childCounts)
                g.children.emplace_back(name, count);
            std::sort(g.children.begin(), g.children.end(),
                      [](const auto& a, const auto& b) { return a.second > b.second; });
            findRestarter(g);
            findRunning(g);
            out.push_back(std::move(g));
        }
        std::sort(out.begin(), out.end(),
                  [](const MotherGroup& a, const MotherGroup& b) { return a.lastSeen > b.lastSeen; });
        return out;
    }

private:
    static constexpr double kShortLife = 10.0;   // seconds: a child that lived no longer than this is "short-lived"
    // seconds: a program that started children and was gone within this is a "mother"
    static constexpr double kMotherLife = 120.0;
    // one that stays is a "mother" from this many short-lived children on
    static constexpr u32 kFewChildren = 3;
    static constexpr size_t kLongestChain = 32;
    static constexpr size_t kLargestTree = 4096;

    struct Found {
        MotherGroup group;
        std::map<std::wstring, u32> childCounts;
        double lifeTotal = 0;
    };

    bool livedAtMost(const ProcRecord& r, double seconds) const {
        const std::optional<double> life = r.isEnded() ? r.lifetime(now_) : std::nullopt;
        return life && *life <= seconds;
    }

    const ProcRecord* find(u64 id) const {
        auto it = byId_.find(id);
        return it == byId_.end() ? nullptr : it->second;
    }

    void consider(const ProcRecord& r, const RecordList& children) {
        const u32 shortLived = (u32)std::count_if(children.begin(), children.end(),
                                                  [&](const ProcRecord* c) { return livedAtMost(*c, kShortLife); });
        const bool exits = livedAtMost(r, kMotherLife);
        if (!exits && shortLived < kFewChildren) return;
        Found& f = groups_[std::make_pair(exits, toLower(r.path.empty() ? r.name : r.path))];
        MotherGroup& g = f.group;
        if (g.runs == 0) {
            g.name = r.name;
            g.path = r.path;
            g.exits = exits;
            g.firstSeen = r.start;
        }
        g.runs += exits ? 1 : shortLived;
        g.firstSeen = std::min(g.firstSeen, r.start);
        if (r.start >= g.lastSeen) {
            g.lastSeen = r.start;
            g.latestId = r.id;
        }
        if (exits) f.lifeTotal += *r.lifetime(now_);
        for (const ProcRecord* c : children)
            if (exits || livedAtMost(*c, kShortLife)) ++f.childCounts[c->name];
    }

    // What would start it again: the nearest thing up the chain that is an entry of some kind.
    void findRestarter(MotherGroup& g) const {
        std::vector<const ProcRecord*> chain;
        std::unordered_set<u64> seen;
        for (const ProcRecord* r = find(g.latestId); r && chain.size() < kLongestChain && seen.insert(r->id).second;
             r = r->parentId ? find(r->parentId) : nullptr) {
            chain.push_back(r);
            if (r->origin.kind == OriginKind::Parent || r->origin.kind == OriginKind::Unknown) continue;
            g.restartedBy = r->origin;
            g.restartedById = r->id;
            break;
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            g.restartChain += (g.restartChain.empty() ? L"" : L" > ") + (*it)->name;
    }

    // What of its latest run is still running.
    void findRunning(MotherGroup& g) const {
        RecordList tree;
        std::unordered_set<u64> seen;
        if (const ProcRecord* latest = find(g.latestId)) tree.push_back(latest);
        for (size_t i = 0; i < tree.size() && i < kLargestTree; ++i) {
            const ProcRecord& r = *tree[i];
            if (!seen.insert(r.id).second) continue;
            if (!r.isEnded()) g.runningTree.push_back(RunningProc{r.pid, r.start, r.name});
            if (auto c = children_.find(r.id); c != children_.end())
                tree.insert(tree.end(), c->second.begin(), c->second.end());
        }
    }

    u64 now_;
    std::unordered_map<u64, const ProcRecord*> byId_;
    std::unordered_map<u64, RecordList> children_;
    std::map<std::pair<bool, std::wstring>, Found> groups_;   // by whether it exits, and which program it is
};

}   // namespace

std::vector<AncestryStep> historyAncestry(const std::vector<ProcRecord>& records, u64 id) {
    std::unordered_map<u64, const ProcRecord*> byId;
    byId.reserve(records.size());
    for (const ProcRecord& r : records)
        byId[r.id] = &r;
    auto find = [&](u64 wanted) -> const ProcRecord* {
        auto it = byId.find(wanted);
        return it == byId.end() ? nullptr : it->second;
    };
    return hist::ancestryFrom(find(id), find);
}

std::vector<MotherGroup> historyMothers(const std::vector<ProcRecord>& records, u64 now) {
    RecordList all;
    all.reserve(records.size());
    for (const ProcRecord& r : records)
        all.push_back(&r);
    return MotherSearch(all, now).result();
}

std::vector<MotherGroup> historyMothers(const std::vector<std::shared_ptr<const ProcRecord>>& records, u64 now) {
    RecordList all;
    all.reserve(records.size());
    for (const auto& r : records)
        all.push_back(r.get());
    return MotherSearch(all, now).result();
}

}   // namespace tw
