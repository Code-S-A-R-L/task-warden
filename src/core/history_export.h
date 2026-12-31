// Process records on their way to a person or into a file: the filter box, times and durations as
// text, CSV and JSON - and what every file is made with that this program writes for others to read:
// a field of a CSV line, a JSON string, a file that appears only when it is complete. Shared by the
// window and `tw`.
#pragma once

#include "core/history_record.h"

namespace tw {

// The filter box: every word of it has to appear somewhere in a record. A number also matches a
// process id or parent id. Taken apart once, for a list of any length.
class HistoryFilter {
public:
    explicit HistoryFilter(std::wstring_view text);
    bool empty() const { return words_.empty(); }
    bool matches(const ProcRecord& r) const;

private:
    struct Word {
        std::wstring text;
        std::optional<u32> number;
    };
    std::vector<Word> words_;
};

// "12:03:41.512" / "2026-12-30 12:03:41" for a FILETIME, in local time (as it was at that date: summer time included).
std::wstring historyTime(u64 fileTime, bool withDate);
std::wstring historyIsoTime(u64 fileTime);      // "2026-12-30T11:03:41.512Z": UTC, for files
std::wstring historyDuration(double seconds);   // "38 ms", "4.2 s", "3 min 05 s", "2 h 10 min"

// ---------------------------------------------------------------- text from elsewhere
// Names, command lines, paths and window titles are written by other programs, which can put anything
// into them. These make them fit for a console, a spreadsheet or a JSON reader.

// Characters that are not text but orders to whatever shows them: control characters (an escape
// sequence can rewrite the screen, a line feed forges a row of a table), and the marks that turn the
// direction of writing round (with which "gpj.exe" reads "exe.jpg").
constexpr bool isOrder(wchar_t c) {
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}
// Half of a character that takes two units, without its other half: it would not survive the way to UTF-8.
bool loneSurrogate(std::wstring_view s, size_t i);

// The text on one line and without any of those: line breaks and tabs become blanks, the rest U+FFFD.
std::wstring safeText(std::wstring_view text);

enum class CsvQuotes : u8 { WhereNeeded, Always };
// One field of a CSV line, made of safeText(). One that a spreadsheet would take for a formula (it
// begins with = + - @, also behind blanks) has an apostrophe in front.
std::wstring csvField(std::wstring_view text, CsvQuotes quotes = CsvQuotes::WhereNeeded);

// A JSON string with its quotation marks. It means exactly `text`: what JSON does not allow as it is,
// and what a console would act on, is spelled out (\u001b).
std::wstring jsonString(std::wstring_view text);

// ---------------------------------------------------------------- files
// A text file (UTF-8, with the byte-order mark by which spreadsheet programs know that) that is written
// under a name of its own beside `path` and renamed to `path` at the end. Whatever goes wrong - a
// full disk, a drive that has gone - what was at `path` before is still there, and no half-written
// file is left. The name made up cannot be guessed and must not exist yet, a rename replaces a link
// instead of following it, and a copy with administrator rights also refuses a folder that is a link
// (see openOwnFile): it cannot be led to write somewhere else.
// For a background thread: every step may wait for the disk.
class ExportFile {
public:
    ExportFile() = default;
    ~ExportFile();
    ExportFile(const ExportFile&) = delete;
    ExportFile& operator=(const ExportFile&) = delete;

    // Each returns false when something has gone wrong, now or in an earlier step; error() says what.
    bool create(const std::wstring& path);
    bool add(std::wstring_view text);
    bool finish();   // everything is on the disk, under the chosen name
    const std::wstring& error() const { return error_; }

private:
    bool write();
    bool fail(DWORD code);

    std::wstring path_, partial_, error_;
    Handle file_;
    std::string buffer_;
};

// ---------------------------------------------------------------- records
// CSV and JSON carry the same columns, so that one can be made from the other. Times are UTC. The
// CSV is for spreadsheets, and its texts are not always as they were recorded (see csvField). JSON
// has every text unchanged.
std::wstring historyCsvHeader();
std::wstring historyCsvLine(const ProcRecord& r);
std::wstring historyJson(const ProcRecord& r);
// Writes records as CSV or JSON, to an ExportFile. Returns an error message, or nothing.
std::wstring historyExport(const std::wstring& path, bool json, const std::vector<ProcRecord>& records);
std::wstring historyExport(const std::wstring& path, bool json,
                           const std::vector<std::shared_ptr<const ProcRecord>>& records);

}   // namespace tw
