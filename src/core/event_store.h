// Recorded trace events, and the texts they mention, within a fixed amount of memory: what the Events
// page shows.
//
// Events are kept in chunks, in the order they were recorded, and every event has a number that is
// never used again. A chunk holds its own list of the texts its events mention; a text that several
// chunks mention exists once. So letting go of the oldest chunk frees exactly what only its events
// needed - nothing else has to be renumbered or swept up - and other threads can work on the chunks
// while recording goes on: a chunk that has been handed out never changes.
#pragma once

#include <deque>

#include "core/etw.h"

namespace tw {

struct StoredEvent {
    TraceEvent e;                // (e.path is 0: the tracer's own numbers mean nothing here)
    u32 path = 0, process = 0;   // positions in the texts of its chunk
};

struct EventChunk {
    u64 first = 0;   // the number of its first event; the others follow
    std::vector<StoredEvent> events;
    std::vector<std::shared_ptr<const std::wstring>> texts;   // [0] is the empty text

    u64 end() const { return first + events.size(); }
    const std::wstring& path(const StoredEvent& s) const { return *texts[s.path]; }
    const std::wstring& process(const StoredEvent& s) const { return *texts[s.process]; }
};

// The recorded events at one moment, for another thread.
using EventSnapshot = std::vector<std::shared_ptr<const EventChunk>>;

class EventStore {
public:
    static constexpr size_t kMaxEvents = 500'000;
    static constexpr size_t kChunkEvents = 2048;

    // Records one event. Throws std::bad_alloc when there is no memory for it; it is then not
    // recorded, and the store is as good as before.
    void add(const TraceEvent& e, std::wstring_view path, std::wstring_view process);
    void clear();

    u64 first() const { return chunks_.empty() ? next_ : chunks_.front()->first; }   // the oldest event kept
    u64 next() const { return next_; }                                               // what the next one will get
    size_t size() const { return (size_t)(next_ - first()); }
    bool empty() const { return size() == 0; }

    struct Found {
        const EventChunk* chunk = nullptr;
        const StoredEvent* event = nullptr;
        explicit operator bool() const { return event != nullptr; }
        const std::wstring& path() const { return chunk->path(*event); }
        const std::wstring& process() const { return chunk->process(*event); }
    };
    Found find(u64 number) const;   // valid until the store changes

    // oldest first, for the thread that records
    const std::deque<std::shared_ptr<EventChunk>>& chunks() const { return chunks_; }
    EventSnapshot snapshot() const;

    // What the events and their texts take up, all of it.
    u64 bytes() const;
    // Lets go of the oldest events, a chunk at a time, until at most kMaxEvents are left and they
    // take up no more than that. Returns how many went.
    size_t keepWithin(u64 maxBytes);

private:
    struct Shared {   // a text, and the number of chunks that mention it
        std::shared_ptr<const std::wstring> text;
        size_t chunks = 0;
    };

    void beginChunk();
    // the position of a text in the chunk, which is the newest one
    u32 place(EventChunk& chunk, std::wstring_view text);
    void dropOldest();

    std::deque<std::shared_ptr<EventChunk>> chunks_;
    std::unordered_map<std::wstring_view, Shared> texts_;   // the key is a view of the text itself
    std::unordered_map<const std::wstring*, u32> placed_;   // the texts of the newest chunk: their position in it
    u64 next_ = 1;
    u64 textBytes_ = 0;         // all texts
    u64 closedBytes_ = 0;       // every chunk but the newest, without the texts
    u64 newestTextBytes_ = 0;   // texts the newest chunk brought
};

// How much memory recorded events may take on this machine now: generous when it has plenty, small
// when memory is short, next to nothing when Windows has run out.
u64 eventMemoryLimit();

}   // namespace tw
