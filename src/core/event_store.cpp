#include "core/event_store.h"

#include "core/resilience.h"

namespace tw {

namespace {

constexpr u64 kMB = 1024 * 1024;
// No path, registry key or command line that Windows accepts is longer than this. What claims to be
// is cut off.
constexpr size_t kLongestText = 32767;
// A chunk ends early when its events bring this much text with them, so that letting go of one
// chunk is always a small step.
constexpr u64 kChunkTextBytes = kMB;
// What a text costs beside its characters: the string, its share in the table of texts, its place in a chunk.
constexpr u64 kTextOverhead = 160;

u64 costOf(const std::wstring& text) {
    return text.capacity() * sizeof(wchar_t) + kTextOverhead;
}

u64 costOf(const EventChunk& c) {
    return sizeof(EventChunk) + c.events.capacity() * sizeof(StoredEvent) + c.texts.capacity() * sizeof(c.texts[0]);
}

const std::shared_ptr<const std::wstring>& emptyText() {
    static const std::shared_ptr<const std::wstring> empty = std::make_shared<const std::wstring>();
    return empty;
}

}   // namespace

void EventStore::beginChunk() {
    auto chunk = std::make_shared<EventChunk>();
    chunk->first = next_;
    chunk->events.reserve(kChunkEvents);
    chunk->texts.push_back(emptyText());
    const u64 closed = chunks_.empty() ? 0 : costOf(*chunks_.back());
    chunks_.push_back(std::move(chunk));
    closedBytes_ += closed;
    newestTextBytes_ = 0;
    placed_.clear();
}

u32 EventStore::place(EventChunk& chunk, std::wstring_view text) {
    if (text.empty()) return 0;
    text = text.substr(0, kLongestText);
    auto it = texts_.find(text);
    if (it == texts_.end()) {
        auto shared = std::make_shared<const std::wstring>(text);
        const std::wstring_view key = *shared;
        const u64 cost = costOf(*shared);
        it = texts_.emplace(key, Shared{std::move(shared), 0}).first;
        textBytes_ += cost;
        newestTextBytes_ += cost;
    } else if (auto at = placed_.find(it->second.text.get()); at != placed_.end()) {
        return at->second;
    }
    const u32 position = (u32)chunk.texts.size();
    try {
        chunk.texts.push_back(it->second.text);
        try {
            placed_.emplace(it->second.text.get(), position);
        } catch (...) {
            chunk.texts.pop_back();
            throw;
        }
    } catch (...) {
        if (it->second.chunks == 0) {   // nobody refers to it yet, so nobody would ever let go of it
            textBytes_ -= costOf(*it->second.text);
            texts_.erase(it);
        }
        throw;
    }
    ++it->second.chunks;
    return position;
}

void EventStore::add(const TraceEvent& e, std::wstring_view path, std::wstring_view process) {
    if (chunks_.empty() || chunks_.back()->events.size() >= kChunkEvents || newestTextBytes_ >= kChunkTextBytes)
        beginChunk();
    EventChunk& chunk = *chunks_.back();
    StoredEvent stored;
    stored.e = e;
    stored.e.path = 0;
    stored.path = place(chunk, path);
    stored.process = place(chunk, process);
    chunk.events.push_back(stored);   // (there is room for a full chunk: this cannot fail)
    ++next_;
}

void EventStore::clear() {
    chunks_.clear();
    std::unordered_map<std::wstring_view, Shared>().swap(texts_);
    std::unordered_map<const std::wstring*, u32>().swap(placed_);
    textBytes_ = closedBytes_ = newestTextBytes_ = 0;
}

EventStore::Found EventStore::find(u64 number) const {
    if (number < first() || number >= next_) return {};
    auto it = std::upper_bound(chunks_.begin(), chunks_.end(), number,
                               [](u64 n, const std::shared_ptr<EventChunk>& c) { return n < c->first; });
    const EventChunk& chunk = **std::prev(it);   // (the first chunk begins at first(), so there is one before)
    return Found{&chunk, &chunk.events[(size_t)(number - chunk.first)]};
}

EventSnapshot EventStore::snapshot() const {
    EventSnapshot out;
    out.reserve(chunks_.size());
    for (size_t i = 0; i < chunks_.size(); ++i) {
        // The newest one still grows: others get a copy of it as it is now.
        if (i + 1 < chunks_.size())
            out.push_back(chunks_[i]);
        else
            out.push_back(std::make_shared<const EventChunk>(*chunks_[i]));
    }
    return out;
}

u64 EventStore::bytes() const {
    return textBytes_ + closedBytes_ + (chunks_.empty() ? 0 : costOf(*chunks_.back()));
}

void EventStore::dropOldest() {
    const std::shared_ptr<EventChunk> oldest = std::move(chunks_.front());
    chunks_.pop_front();
    if (chunks_.empty()) {   // it was the newest one as well
        placed_.clear();
        newestTextBytes_ = 0;
    } else {
        closedBytes_ -= costOf(*oldest);
    }
    for (size_t i = 1; i < oldest->texts.size(); ++i) {
        auto it = texts_.find(std::wstring_view(*oldest->texts[i]));
        if (it == texts_.end() || --it->second.chunks) continue;
        textBytes_ -= costOf(*it->second.text);
        texts_.erase(it);
    }
}

size_t EventStore::keepWithin(u64 maxBytes) {
    size_t gone = 0;
    while (!chunks_.empty() && (size() > kMaxEvents || bytes() > maxBytes)) {
        gone += chunks_.front()->events.size();
        dropOldest();
    }
    return gone;
}

u64 eventMemoryLimit() {
    static const u64 installed = [] {   // does not change while the program runs; 0: Windows would not say
        MEMORYSTATUSEX ms{sizeof(ms)};
        return GlobalMemoryStatusEx(&ms) ? (u64)ms.ullTotalPhys : 0;
    }();
    switch (budget()) {
        case Budget::Survival: return 4 * kMB;
        case Budget::Lean: return 32 * kMB;
        case Budget::Normal: return installed ? std::clamp(installed / 128, 48 * kMB, 192 * kMB) : 64 * kMB;
        case Budget::Full: return installed ? std::clamp(installed / 64, 64 * kMB, 384 * kMB) : 64 * kMB;
    }
    return 64 * kMB;
}

}   // namespace tw
