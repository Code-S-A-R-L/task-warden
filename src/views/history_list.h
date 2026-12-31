// Which records the timeline of the History page lists, in which order, and how the facts in a record
// read. Works on the records it is given and on nothing else, so any thread can use it.
#pragma once

#include "core/history.h"

namespace app {

using SharedRecord = tw::ProcessHistory::Shared;

// The columns of the timeline.
enum class HistCol : int { Started, Process, Pid, Lived, Exit, Origin, Parent, User, Integrity, Signer, Command };

constexpr double kShortLivedSeconds = 10.0;   // what counts as short-lived: gone in less than this

// ---------------------------------------------------------------- how a record reads
std::wstring exitText(const tw::ProcRecord& r);   // empty: no exit code is known
std::wstring livedText(const tw::ProcRecord& r, tw::u64 now);
std::wstring signText(const tw::ProcRecord& r);
// the command line, or the program when that is not known
std::wstring commandText(const tw::ProcRecord& r);
// "consent.exe (1234)": the process that made it, when that is not its parent
std::wstring creatorText(const tw::ProcRecord& r);
// Everything known about one process, for the properties box and the clipboard.
std::wstring describeRecord(const tw::ProcRecord& r, tw::u64 now);

// The local day a moment belongs to, from midnight to midnight (that need not be 24 hours).
struct LocalDay {
    tw::u64 begin = 0, end = 0;   // FILETIME (UTC)
    bool holds(tw::u64 time) const { return time >= begin && time < end; }
};
LocalDay localDayOf(tw::u64 time);
// A time, with the date unless it is of that day.
std::wstring timeText(tw::u64 time, const LocalDay& today);

// ---------------------------------------------------------------- the filter
// What the filter box of the timeline can hold: words that must all appear somewhere in the record
// (tw::HistoryFilter), and words that name a column and mean exactly that:
//   name:cmd.exe      the program with that file name
//   path:"C:\a b.exe" the program with that full path
//   parent:<number>   what one particular process started (the number of its record, in hexadecimal)
class TimelineFilter {
public:
    explicit TimelineFilter(std::wstring_view typed);
    bool matches(const tw::ProcRecord& r) const;
    tw::u64 parent() const { return parent_; }   // 0: the filter names none

    // The words above, as the filter box holds them.
    static std::wstring forProgram(const std::wstring& name, const std::wstring& path);
    static std::wstring forChildrenOf(tw::u64 record);

private:
    // Takes the words with a meaning of their own out of `typed` and returns the others.
    std::wstring takeColumns(std::wstring_view typed);

    std::wstring name_, path_;
    tw::u64 parent_ = 0;
    tw::HistoryFilter words_;   // (after the others: it is made from what they leave)
};

// ---------------------------------------------------------------- the list
struct HistoryList {
    std::vector<SharedRecord> all;               // every record there is
    std::vector<tw::u32> view;                   // those listed, in order: positions in `all`
    std::unordered_map<tw::u64, tw::u32> byId;   // record id -> position in `all`
    std::unordered_map<tw::u64, int> rowOfId;    // record id -> row

    const tw::ProcRecord& row(int i) const { return *all[view[(size_t)i]]; }
    const SharedRecord& sharedRow(int i) const { return all[view[(size_t)i]]; }
    const tw::ProcRecord* find(tw::u64 id) const;   // null: no such record
    // What the Parent column shows: "cmd.exe (1234)", "(1234) not recorded", or nothing.
    std::wstring parentText(const tw::ProcRecord& r) const;
};

struct HistoryOrder {
    HistCol column = HistCol::Started;
    bool descending = true;
};

HistoryList listHistory(std::vector<SharedRecord> all, const TimelineFilter& filter, bool shortLivedOnly,
                        const HistoryOrder& order, tw::u64 now);

}   // namespace app
