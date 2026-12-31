// What the parts of tw share: its exit codes, its output, its command line, and the commands, one
// group of which is in each of the other files here.
#pragma once

#include "core/common.h"
#include "core/history_export.h"
#include "core/process.h"

namespace tw::cli {

// ---------------------------------------------------------------- exit codes
// Scripts go by these, and `tw help` lists them. (`tw rescue-console` and `tw kill --kernel-only` have
// codes of their own: the kRescue... constants in core/rescue_console.h.)
enum class Exit : int {
    Ok = 0,
    Failed = 1,   // something that was asked for was not done, or what was named is not there
    Usage = 2,    // the command line is wrong; nothing was done
    // What was printed is right as far as it goes, and it is not everything: some of what was asked
    // about could not be looked at (processes this user may not open, most often). A code of its
    // own, because a search over all processes ends this way nearly every time without rights, and
    // a script must be able to tell that from a failure.
    Partial = 3,
};

// ---------------------------------------------------------------- output (console.cpp)
// Sets the output up: the --out file when one is named, else the standard output. Returns why the
// file cannot be written, or nothing.
std::wstring openOutput(const std::wstring& file);
// Gives the terminal back the way it was found: its mode, its cursor. Nothing is written after it.
void restoreConsole();
// Closes the output and returns the code to leave with: `code`, or Failed when the output is not complete.
int closeOutput(Exit code);

// Results go to the output, everything else (what went wrong, what was left out) to the error
// output, so that a script can keep the two apart. What cannot be written - the reader of a pipe
// has gone, the disk is full - ends a live view and makes the exit code Failed.
void out(std::wstring_view text);       // as it is: text from elsewhere goes through safe() or fit() first
void err(std::wstring_view message);    // "tw: <message>"
void errLine(std::wstring_view line);   // a further line of the message before it

bool redrawsInPlace();   // the output is a console that understands escape sequences
int consoleWidth();      // in cells, as it is now; 0: the output is not a console
int consoleHeight();
int lineLimit();     // the longest line that cannot wrap on the console; 0: no limit
void hideCursor();   // until restoreConsole()
std::wstring bold(const std::wstring& s);
std::wstring dim(const std::wstring& s);

enum class Answer { Yes, No, NobodyThere };
// Shows `question` and reads a line from the keyboard. NobodyThere: the input is not a keyboard, or
// there is no screen to show the question on.
Answer ask(const std::wstring& question);

// Ctrl+C ends most commands on the spot. While one of these exists it does not: stopping() becomes
// true instead, and the command ends by itself, so that whatever it set up (a kernel trace session,
// programs it has suspended) is not left behind. Closing the console window waits for that too, as
// long as Windows allows.
class LiveScope {
public:
    LiveScope();
    ~LiveScope();
    LiveScope(const LiveScope&) = delete;
    LiveScope& operator=(const LiveScope&) = delete;
};
bool stopping();
bool sleepOrStop(DWORD ms);   // false: told to stop before the time was over

// For a command that can run for hours. The folder a program was started in stays in use as long as it
// runs: it cannot be deleted, and a drive it is on cannot be taken out. This moves to a folder of
// Windows. Afterwards a relative path means something else, so whatever the command line names has to
// have been opened before (the --out file is). Kernel calls only, and nothing is allocated.
void leaveStartFolder();

// ---------------------------------------------------------------- text, tables, JSON (format.cpp)
// Text that came from somewhere else (names, command lines, window titles, paths) made fit to be
// shown. What that takes, csvField() and jsonString() are in core/history_export.h.
inline std::wstring safe(std::wstring_view text) {
    return safeText(text);
}
int cells(std::wstring_view text);                        // the columns it takes on the screen
std::wstring prefix(std::wstring_view text, int width);   // as much of it as fits
std::wstring cut(std::wstring_view text, int width);      // the same, with an ellipsis when something is left out
// made safe, cut and padded to exactly `width`
std::wstring fit(std::wstring_view text, int width, bool right = false);
// For a line that may wrap: made safe, and cut to `width` on a console when that leaves enough to read.
std::wstring clipped(std::wstring_view text, int width);

struct Column {
    const wchar_t* title;
    int width = 0;        // 0: the last column, which takes the rest of the line
    bool right = false;   // aligned to the right
    int gap = 0;          // blanks in front of it
};
class Table {
public:
    explicit Table(std::vector<Column> columns);
    // One line each, without a line end. `limit`: the most cells it may take (0: as long as it is).
    std::wstring header(int limit = 0) const;
    std::wstring row(const std::vector<std::wstring>& values, int limit = 0) const;
    int fixedWidth() const { return fixedWidth_; }   // of all columns but the last

private:
    std::vector<Column> columns_;
    int fixedWidth_ = 0;
};

// Builds a JSON object, a member at a time. Whatever the text holds, the result is valid JSON.
class JsonObject {
public:
    JsonObject& text(const wchar_t* key, std::wstring_view value);
    JsonObject& number(const wchar_t* key, double value);   // null when it is not a finite number
    JsonObject& flag(const wchar_t* key, bool value);
    JsonObject& json(const wchar_t* key, std::wstring_view written);   // an object or a list that is JSON already
    std::wstring done() const { return L"{" + members_ + L"}"; }

private:
    std::wstring members_;
};
std::wstring jsonList(const std::vector<std::wstring>& items);    // [a,b]
std::wstring jsonLines(const std::vector<std::wstring>& items);   // the same with an item on every line

// ---------------------------------------------------------------- the command line (args.cpp)
enum class Takes : u8 { Nothing, Text, Number, Span, Choice };
struct Option {
    const wchar_t* name;     // "sort": written --sort
    const wchar_t* letter;   // "-s", or null
    Takes takes = Takes::Nothing;
    const wchar_t* value = L"";   // what the help calls its value; for a Choice the values there are: "cpu|mem|io"
    const wchar_t* help = L"";
    bool valueOptional = false;
    bool everywhere = false;   // every command takes it
};
const std::vector<Option>& options();

struct Args {
    std::vector<std::wstring> pos;              // what is not an option, after the command
    size_t beforeDashes = 0;                    // how many of them came before a "--"
    std::map<std::wstring, std::wstring> opt;   // by long name; checkArgs() has looked at the values
    bool has(const wchar_t* name) const { return opt.count(name) != 0; }
    std::wstring get(const wchar_t* name) const;
    i64 num(const wchar_t* name, i64 def) const;
};

struct Allowed {
    const wchar_t* name;
    i64 min = 0, max = 0;   // for an option that takes a number
};
constexpr size_t kAnyNumber = (size_t)-1;
struct Command {
    const wchar_t* name;        // "kill", "history boot trial"
    Exit (*run)(const Args&);   // null: not run from the table (help, rescue-console)
    const wchar_t* words;       // what follows the name, as the help shows it
    size_t minWords, maxWords;
    std::vector<Allowed> options;
    const wchar_t* help;   // null: another spelling, not listed
};

// Takes the command line apart. Returns what is wrong with it, or nothing.
std::wstring parseArgs(int argc, wchar_t** argv, int first, Args& a);
// Does this command take these options and words, and are the values what they should be?
std::wstring checkArgs(const Command& c, const Args& a);
std::wstring usageLine(const Command& c);

// The one place in src/cli where a program made for tests takes part: more options, and what they bring
// about. What does so is in src/hooks, which is not linked into the tw.exe that is handed out. That one
// has a null here, and no code that could change it.
class MoreOptions {
public:
    virtual std::vector<Option> options() const = 0;
    // Called before a command does anything. Why it is not carried out, or nothing.
    virtual std::wstring begin(const Args& a) = 0;
    // Called when the command has run.
    virtual void end() = 0;

protected:
    ~MoreOptions() = default;
};
extern MoreOptions* moreOptions;

bool parseWhole(std::wstring_view text, i64& n);           // all of it is a whole number
bool parseSpan(std::wstring_view text, double& seconds);   // "90s", "10m", "2h", "1.5d": more than nothing

// ---------------------------------------------------------------- which process is meant (targets.cpp)
// How long the sampler watches before the figures are taken: rates are averages over that time.
constexpr u32 kWhoMs = 100;      // only who is there matters
constexpr u32 kOwnersMs = 300;   // ... and what a history record needs (accounts, services)
constexpr u32 kRatesMs = 600;    // CPU and I/O per process
constexpr u32 kSystemMs = 800;   // the figures of the whole machine

// The processes there are, after watching them for that long. Null when Windows gave no list of them,
// which has then been said: that is not the same as "there are none".
std::shared_ptr<const Snapshot> lookOnce(u32 watchMs = kWhoMs, bool gpu = false);

struct Target {
    std::shared_ptr<const Snapshot> snap;   // keeps `row` alive
    const ProcRow* row = nullptr;
};
// The one process `what` names, by the rule of resolveTargets (core/process.h). When there is none, or
// more than one, or no list to look in, that has been said and row is null.
Target findTarget(const std::wstring& what, u32 watchMs = kWhoMs, bool gpu = false);

// ---------------------------------------------------------------- the commands
// processes.cpp
std::wstring meter(float pct, int width);   // a bar of that many cells, between brackets
Exit cmdPs(const Args& a);
Exit cmdTree(const Args& a);
Exit cmdTop(const Args& a);
Exit cmdInfo(const Args& a);
// actions.cpp
Exit cmdKill(const Args& a);
Exit cmdSuspend(const Args& a);
Exit cmdResume(const Args& a);
Exit cmdPriority(const Args& a);
Exit cmdDump(const Args& a);
// inspect.cpp
Exit cmdModules(const Args& a);
Exit cmdEnv(const Args& a);
Exit cmdHandles(const Args& a);
Exit cmdFind(const Args& a);
Exit cmdLocks(const Args& a);
// services.cpp
Exit cmdServices(const Args& a);
Exit cmdStartup(const Args& a);
// network.cpp
Exit cmdPorts(const Args& a);
Exit cmdPing(const Args& a);
// history.cpp
Exit cmdHistory(const Args& a);
Exit cmdHistoryWatch(const Args& a);
Exit cmdHistoryExport(const Args& a);
Exit cmdHistoryClear(const Args& a);
Exit cmdBootStatus(const Args& a);
Exit cmdBootOn(const Args& a);
Exit cmdBootOff(const Args& a);
Exit cmdBootImport(const Args& a);
Exit cmdBootTrial(const Args& a);
Exit cmdAncestry(const Args& a);
Exit cmdMothers(const Args& a);
// trace.cpp
Exit cmdTrace(const Args& a);
Exit cmdBench(const Args& a);
// system.cpp
Exit cmdSys(const Args& a);
Exit cmdTaskbar(const Args& a);
Exit cmdWindowAt(const Args& a);
Exit cmdVersion(const Args& a);
// rescue.cpp: what needs nothing but the kernel. main() asks for these with the command line as it came,
// before anything else is touched, and each returns the exit code.
bool namesRescueConsole(const wchar_t* word);   // "rescue-console", or its older name "rescue"
int rescueConsoleCommand(int argc, wchar_t** argv);
bool isKernelOnlyKill(int argc, wchar_t** argv);   // `kill` with --kernel-only, and nobody asks for help
int kernelOnlyKill(int argc, wchar_t** argv);
bool asksForHelp(const wchar_t* argument);   // "--help", "-h", "-?" or "/?"

}   // namespace tw::cli
