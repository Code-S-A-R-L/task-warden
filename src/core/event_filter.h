// The filter language for recorded trace events (the Events page): words that must all match, each looked
// for in one column or in all of them.
//   svchost            in the path, the process name, the operation or the result
//   pid:1234           the process with that number, exactly
//   proc:  op:  path:  result:      in that column only (op: also takes a class, as in op:registry)
//   -word  !word       everything that does not match the word
//   "two words"        quotes keep a phrase together
#pragma once

#include "core/event_store.h"

namespace tw {

class EventFilter {
public:
    EventFilter() = default;
    explicit EventFilter(std::wstring_view typed);

    bool empty() const { return terms_.empty(); }   // lets everything through
    // What in the filter means nothing (a process number that is not a number), in a sentence.
    // Such a word matches no event. Empty: all of it was understood.
    const std::wstring& problem() const { return problem_; }

    // Appends the numbers of the events of this chunk that match, from number `from` on.
    void select(const EventChunk& chunk, u64 from, std::vector<u64>& numbers) const;

private:
    struct Term {
        enum class In { Everything, Pid, Process, Operation, Path, Result, Nothing } in = In::Everything;
        std::wstring text;
        u32 pid = 0;
        bool exclude = false;
    };
    struct Memo;   // what one term has been found to match so far in a chunk
    static bool hits(const Term& t, const EventChunk& chunk, const StoredEvent& s, Memo& memo);

    std::vector<Term> terms_;
    std::wstring problem_;
};

// A word that looks for `value` in one column ("path", "op"), as the filter box would hold it.
std::wstring filterWord(const wchar_t* column, std::wstring_view value, bool exclude);

}   // namespace tw
