// The names the live kernel trace (core/etw.cpp) works with: the texts its events refer to by
// number, the tables that say which file or registry key an address in an event stands for, and
// the way from the kernel's paths to those people know.
//
// All of it has a ceiling. Events arrive for everything that happens on the machine, for as long as
// the program runs, and now and then the one that would have closed an entry never arrives: a
// table that waits for it, or for a page of the window to tidy up, grows until memory is gone.
#pragma once

#include <list>

#include "core/common.h"

namespace tw {

// Every distinct text once, under a number. A number is not given out again before two thousand
// million others have been: when its text has been forgotten it has none, not a wrong one.
// Not synchronised.
class TraceNames {
public:
    // The number of a text, which counts as used just now; 0 for an empty one. Makes room by
    // forgetting the texts not used for longest.
    u32 intern(std::wstring_view text);
    const std::wstring* find(u32 id) const;   // null: forgotten, or never given out
    bool use(u32 id);                         // counts it as used just now. False: forgotten
    // The file a real-time session spools to: reporting what happens to it would be tracing the tracer.
    bool isOwnSpool(u32 id) const;

    // Forgets texts, at most `most` of them, until the rest takes no more than `allowed` bytes.
    void trim(size_t most, u64 allowed);
    static u64 limit();   // what they may take, from the state of the machine

private:
    struct Entry {
        std::wstring text;
        u32 id = 0;
        bool ownSpool = false;
    };
    std::list<Entry> entries_;                                                   // the one used last comes first
    std::unordered_map<std::wstring_view, std::list<Entry>::iterator> byText_;   // (the keys look into entries_)
    std::unordered_map<u32, std::list<Entry>::iterator> byId_;
    u32 nextId_ = 1;
    u64 bytes_ = 0;   // roughly
};

// A table with a ceiling. What is entered or looked up goes to the younger of two halves; when
// that is full it becomes the older one, and the previous older one is let go. So what is in use
// stays, and what an event that never came has left behind goes, without anybody looking for it.
// Every entry has a cost, 1 unless given otherwise; the ceiling is on their sum. Not synchronised.
template <class Key, class Value>
class AgingTable {
public:
    explicit AgingTable(u64 limit) : half_(limit / 2) {}

    Value* find(Key key) {
        if (auto it = young_.find(key); it != young_.end()) return &it->second.value;
        auto it = old_.find(key);
        if (it == old_.end()) return nullptr;
        const u64 cost = it->second.cost;
        auto node = old_.extract(it);
        makeRoom(cost);
        const auto placed = young_.insert(std::move(node)).position;
        youngCost_ += cost;
        return &placed->second.value;
    }
    bool contains(Key key) const { return young_.count(key) || old_.count(key); }
    void set(Key key, Value value, u64 cost = 1) {
        erase(key);
        makeRoom(cost);
        young_.emplace(key, Entry{std::move(value), cost});
        youngCost_ += cost;
    }
    void erase(Key key) {
        if (auto it = young_.find(key); it != young_.end()) {
            youngCost_ -= it->second.cost;
            young_.erase(it);
            return;
        }
        old_.erase(key);
    }
    size_t size() const { return young_.size() + old_.size(); }
    void swap(AgingTable& other) {
        young_.swap(other.young_);
        old_.swap(other.old_);
        std::swap(youngCost_, other.youngCost_);
        std::swap(half_, other.half_);
    }

private:
    struct Entry {
        Value value;
        u64 cost;
    };
    void makeRoom(u64 cost) {
        if (young_.empty() || youngCost_ + cost <= half_) return;
        old_ = std::move(young_);
        young_ = {};
        youngCost_ = 0;
    }
    std::unordered_map<Key, Entry> young_, old_;
    u64 youngCost_ = 0;
    u64 half_;
};

// Kernel paths to drive letters, for one thread that has a great many to convert. ntPathToDos()
// asks Windows again for every path on a volume that has no letter; here the answer for a volume
// is remembered for a while, also when it is "none".
class DevicePaths {
public:
    std::wstring toDos(std::wstring_view ntPath);

private:
    struct Volume {
        std::wstring device;   // "\Device\HarddiskVolume3"
        std::wstring drive;    // "C:"; empty when it has no letter
        bool asked = false;
        double askedAt = 0;
    };
    std::vector<Volume> volumes_;
};

}   // namespace tw
