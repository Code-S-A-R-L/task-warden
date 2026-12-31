// Where the process history is kept on disk: a folder of its own, one file a day, more when a day has
// much to tell (processes-20261230.tsv, processes-20261230-002.tsv, ...). What is in the files is
// described in core/history_format.h.
#pragma once

#include "core/history_format.h"

namespace tw {

// The folder this copy keeps its history in. Empty when there is none to be had.
//   without administrator rights:  %LOCALAPPDATA%\Task Warden\history
//   with them:                     <ProgramData>\Task Warden\history, which only administrators and
//                                  the system can open: it holds the command lines of every account
std::wstring historyDir();

struct HistoryReadResult {
    u32 files = 0;           // read to the end
    u32 filesSkipped = 0;    // not in this version's form, or not readable
    u64 linesRejected = 0;   // damaged, or not ones of ours
    // why not everything could be read. Empty: it could (also when there was nothing to read)
    std::wstring problem;
};
// Reads a history folder without running a recorder. Oldest first: the newest `maxRecords` (0: all)
// of those that have ended, and those that have not.
// Setting `giveUp` (may be null) from another thread ends the reading early; `out` is then incomplete.
HistoryReadResult historyLoad(const std::wstring& dir, std::vector<ProcRecord>& out, u32 maxRecords,
                              const std::atomic<bool>* giveUp = nullptr);

// Deletes the history files in a folder. Refused while a running copy keeps its history there.
// Returns an error message (which files are left, and why), or nothing.
std::wstring historyDelete(const std::wstring& dir);

namespace hist {

struct Loaded {
    std::vector<ProcRecord> records;
    std::vector<u64> pieces;   // per record: the file its start was read from
    HistoryReadResult result;
};
Loaded loadFolder(const std::wstring& dir, size_t most, const std::atomic<bool>* giveUp);

// Cuts what is read of one file into lines, and hands those to the reader. What follows the last line
// break is a line that is still being written, or never was finished: it is left out.
class LineCutter {
public:
    explicit LineCutter(Reader& reader) : reader_(reader) {}
    void piece(std::string_view bytes);   // the next bytes of the file, as many as there happen to be

private:
    static constexpr size_t kLongestLine = 256 * 1024;   // characters are cut long before that (kCommandLineChars, ...)
    Reader& reader_;
    std::string rest_;        // the beginning of a line whose end has not come yet
    bool skipping_ = false;   // inside a line that is too long
};

// ---------------------------------------------------------------- the folder
// With administrator rights: why the files in this folder are neither read nor written, because
// somebody without those rights could have put them there. Empty: they may be (also when the
// folder is not there). Always empty without administrator rights.
std::wstring folderProblem(const std::wstring& dir);
// Creates the folder if it is not there (with administrator rights: closed to everybody else), and
// looks at it as folderProblem does. Empty: it is there and may be used.
std::wstring prepareFolder(const std::wstring& dir);
bool folderExists(const std::wstring& dir);
// The judgement itself: who owns a folder, and who may write to it. Null: only administrators and
// the system. Otherwise what is wrong with it.
const wchar_t* notProtected(PSECURITY_DESCRIPTOR descriptor);

// ---------------------------------------------------------------- the files
// A file is known by its day and its number within the day. The key orders them by age.
constexpr u64 kPiecesPerDay = 100'000;
constexpr u64 pieceKey(u32 day, u32 number) {
    return (u64)day * kPiecesPerDay + number;
}   // day: yyyymmdd, UTC
u32 dayOf(u64 fileTime);
std::wstring pieceName(u64 key);                         // "processes-20261230.tsv", "processes-20261230-002.tsv"
bool parsePieceName(std::wstring_view name, u64& key);   // false for anything pieceName does not make

struct Limits {
    bool sweep = false;   // files may be deleted to stay within the limits below
    u32 keepDays = 0;     // 0: whatever their age
    u64 maxBytes = 0;     // for all files together; 0: no limit
};

// The one writer of a history folder: while it is open no other can be, in this process or another
// (it holds a lock file). Not for use from several threads at once.
class Writer {
public:
    // Prepares the folder and takes its lock. Empty: this is the writer now (or was already).
    // Otherwise why not; busy() tells whether that is because another copy has the lock.
    std::wstring open(const std::wstring& dir);
    bool isOpen() const { return (bool)lock_; }
    bool busy() const { return busy_; }
    // Appends whole lines, and takes those that reached the files off `lines`. Empty: all of them.
    // A file is closed at a fraction of the total size and the next one begun, so that the oldest
    // can go when room is needed; the total is never exceeded. `durable`: wait until the disk has it.
    std::wstring append(std::string& lines, const Limits& limits, u64 now, bool durable = false);
    void sweep(const Limits& limits, u64 now);         // deletes what is too old or too much, if it may
    std::vector<std::wstring> removeAll();             // deletes every history file; returns those that are left
    u64 current() const { return current_; }           // the file being written (0: none yet)
    u64 deletedUpTo() const { return deletedUpTo_; }   // the newest file that was deleted to stay within the limits

private:
    struct Piece {
        u64 key = 0, bytes = 0;
    };
    std::wstring pathOf(u64 key) const;
    std::vector<Piece> list();   // oldest first; also counts them up
    bool makeRoom(const Limits& limits, u64 need);
    bool remove(const Piece& piece);
    std::wstring choosePiece(const Limits& limits, u64 now);
    std::wstring openPiece(u64 key, Handle& file, u64& bytes, bool& torn) const;
    std::wstring writePiece(std::string_view lines, bool durable);

    std::wstring dir_;
    Handle lock_;
    bool busy_ = false;
    u64 current_ = 0;   // the file being written
    u64 bytes_ = 0;     // its size
    u64 total_ = 0;     // of all files, as last counted
    u64 deletedUpTo_ = 0;
};

}   // namespace hist
}   // namespace tw
