// The lines of the history files, and how records are put together from them again. Where the files
// are and how they are written is in core/history_store.h.
//
// One line per fact, tab-separated, UTF-8. Each file begins with
//   V  1                                          the version of this format
// and goes on with these, in any order:
//   S  id pid ppid start parentStart creatorPid session flags integrity name path commandLine user creatorName
//                                                 a process started (written once per process)
//   A  id ppid parentStart creatorPid flags integrity name path commandLine user creatorName
//                                                 what became known about it later; an empty field, 0 or
//                                                 "unknown": nothing new
//   O  id origin others entryKind entryWhere entryName name parentName parentCommand
//                                                 what started it
//   E  id end kind exitCode                       how it ended (exitCode empty: not known)
//   F  id signState signer sha256 flags           its program file, looked at later
// Numbers are decimal, ids hexadecimal, choices words. In texts \\ \t \n \r stand for those characters.
//
// The files of a copy without administrator rights lie where every program of the user can write to
// them. So nothing in them is believed: a line that is not exactly of this form is dropped, and what
// a line says is for showing, never a reason to change something on the machine.
#pragma once

#include "core/history_record.h"

namespace tw::hist {

inline constexpr std::string_view kVersionLine = "V\t1";
inline constexpr std::string_view kFileHeader = "V\t1\n";

std::string startLine(const ProcRecord& r);
std::string laterLine(const ProcRecord& news);   // `news` holds the id and only what is new (see newFacts)
std::string originLine(const ProcRecord& r);
std::string endLine(const ProcRecord& r);
std::string fileLine(const ProcRecord& r);
std::string allLines(const ProcRecord& r);   // every line it takes to write the whole record down

// Two accounts of the same process: `into` gets whatever only `more` knows. What was known already
// is not replaced by something poorer. (Its end, origin and program file are not touched.)
void mergeFacts(ProcRecord& into, const ProcRecord& more);
// What `after` knows that `before` did not, for laterLine. False: nothing.
bool newFacts(const ProcRecord& before, const ProcRecord& after, ProcRecord& news);

// Puts records together from lines, whatever order they come in.
class Reader {
public:
    explicit Reader(size_t most) : most_(most) {}   // 0: no limit
    void beginFile(u64 piece);                      // the lines that follow are from this file (its key: see pieceKey)
    void line(std::string_view text);
    void lineTooLong() { ++rejected_; }
    bool fileRefused() const { return refused_; }   // it does not begin the way a file of this version does
    u64 rejected() const { return rejected_; }
    // The records, oldest first. `pieces` (may be null): for each, the file its start was read from.
    void finish(std::vector<ProcRecord>& out, std::vector<u64>* pieces);

private:
    struct Entry {
        ProcRecord rec;
        u64 piece = 0;
    };
    bool take(std::string_view text);
    bool takeStart(const std::vector<std::string_view>& fields);
    ProcRecord* recordFor(u64 id);
    void closeEarlierHolders();
    void keepNewest();

    size_t most_;
    std::vector<Entry> entries_;
    std::unordered_map<u64, size_t> index_;       // id -> position in entries_
    std::unordered_map<u64, ProcRecord> early_;   // what lines said about processes whose start was not read (yet)
    // records let go to stay within the limit: later lines about them are ignored
    std::unordered_set<u64> dropped_;
    u64 piece_ = 0, rejected_ = 0;
    bool first_ = true, refused_ = true;
};

}   // namespace tw::hist
