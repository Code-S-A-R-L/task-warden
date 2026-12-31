// See rescue_console.h. What this file may use:
//   - functions of ntdll and kernel32, nothing else: a damaged Windows may have nothing else to offer.
//     The few native declarations it needs stand here and not in core/nt.h, because that header brings
//     the program's common ones with it, and they bring strings and containers that allocate;
//   - memory that is part of the program image. What the process list of an ordinary computer needs is
//     there from the start. A longer list is given more, when Windows has some; when not, the console
//     shows what there is room for and says how much is missing;
//   - no text formatting by the C library: its functions go through locale tables, and end the program
//     when a text does not fit its buffer. Text (below) cuts it off instead.
// (<algorithm> is here for sorting, which works in place.)
#include "core/rescue_console.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <windows.h>
#include <psapi.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <climits>

#include "build_info.h"                  // the build number (written by build.ps1): a constant, not a dependency
#include "core/process_start.h"          // (kernel32 only, like this file)
#include "core/process_vital.h"          // (a rule, nothing else)
#include "core/rescue_console_vital.h"   // (names, nothing else)

namespace tw::rescue_native {

using Status = LONG;
inline bool ok(Status s) {
    return s >= 0;
}
constexpr Status kListTooLong = (Status)0xC0000004L;   // STATUS_INFO_LENGTH_MISMATCH

// NtQuerySystemInformation
constexpr ULONG kProcessList = 5;       // SystemProcessInformation
constexpr ULONG kImageOfProcess = 88;   // SystemProcessIdInformation
// NtQueryInformationProcess
constexpr ULONG kBasics = 0;           // ProcessBasicInformation
constexpr ULONG kImageName = 27;       // ProcessImageFileName
constexpr ULONG kStopsComputer = 29;   // ProcessBreakOnTermination
constexpr ULONG kConsoleHost = 49;     // ProcessConsoleHostProcess
// Thread states
constexpr ULONG kWaiting = 5, kSuspended = 5;   // KTHREAD_STATE, and the KWAIT_REASON that goes with it

struct UnicodeString {   // UNICODE_STRING; lengths in bytes
    USHORT length, capacity;
    wchar_t* text;
};
struct ThreadInfo {   // SYSTEM_THREAD_INFORMATION
    LARGE_INTEGER kernelTime, userTime, createTime;
    ULONG waitTime;
    void* startAddress;
    HANDLE process, thread;
    LONG priority, basePriority;
    ULONG contextSwitches, state, waitReason;
};
struct ProcessInfo {   // SYSTEM_PROCESS_INFORMATION, followed by `threads` ThreadInfos
    ULONG next;        // bytes to the next one, 0 for the last
    ULONG threads;
    LARGE_INTEGER privateWorkingSet;
    ULONG hardFaults, mostThreads;
    ULONGLONG cycles;
    LARGE_INTEGER createTime, userTime, kernelTime;
    UnicodeString image;
    LONG basePriority;
    HANDLE pid, parent;
    ULONG handles, session;
    ULONG_PTR key;
    ULONGLONG rest[18];
};
static_assert(sizeof(ThreadInfo) == 0x50 && offsetof(ThreadInfo, waitReason) == 0x48);
static_assert(sizeof(ProcessInfo) == 0x100 && offsetof(ProcessInfo, createTime) == 0x20 &&
              offsetof(ProcessInfo, image) == 0x38 && offsetof(ProcessInfo, pid) == 0x50 &&
              offsetof(ProcessInfo, handles) == 0x60);
struct ProcessBasics {   // PROCESS_BASIC_INFORMATION
    Status exitStatus;
    void* peb;
    ULONG_PTR affinity;
    LONG basePriority;
    HANDLE pid, parent;
};
static_assert(sizeof(ProcessBasics) == 0x30);
struct ImageOfProcess {   // SYSTEM_PROCESS_ID_INFORMATION
    HANDLE pid;
    UnicodeString image;
};

extern "C" {
Status NTAPI NtQuerySystemInformation(ULONG cls, void* info, ULONG len, ULONG* retLen);
Status NTAPI NtQueryInformationProcess(HANDLE process, ULONG cls, void* info, ULONG len, ULONG* retLen);
Status NTAPI NtGetNextProcess(HANDLE previous, ACCESS_MASK access, ULONG attributes, ULONG flags, HANDLE* next);
Status NTAPI NtSuspendProcess(HANDLE process);
Status NTAPI NtResumeProcess(HANDLE process);
Status NTAPI NtOpenProcessToken(HANDLE process, ACCESS_MASK access, HANDLE* token);
Status NTAPI NtQueryInformationToken(HANDLE token, ULONG cls, void* info, ULONG len, ULONG* retLen);
Status NTAPI NtAdjustPrivilegesToken(HANDLE token, BOOLEAN disableAll, TOKEN_PRIVILEGES* newState, ULONG len,
                                     TOKEN_PRIVILEGES* previous, ULONG* retLen);
Status NTAPI NtClose(HANDLE handle);
WCHAR NTAPI RtlUpcaseUnicodeChar(WCHAR c);
}

}   // namespace tw::rescue_native

namespace tw {
namespace {

namespace native = rescue_native;
using u32 = unsigned int;
using u64 = unsigned long long;

// Behind the build number in the title: made from other sources than those the number was given to.
#if TW_BUILD_LOCAL
constexpr wchar_t kBuildMark[] = L" + local changes";
#else
constexpr wchar_t kBuildMark[] = L"";
#endif

// ---------------------------------------------------------------- looks
constexpr WORD kNormal = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
constexpr WORD kBright = kNormal | FOREGROUND_INTENSITY;
constexpr WORD kDim = FOREGROUND_INTENSITY;   // dark grey
constexpr WORD kTitle = BACKGROUND_BLUE | kBright;
constexpr WORD kSelected = BACKGROUND_RED | BACKGROUND_GREEN | BACKGROUND_BLUE;   // black on grey
constexpr WORD kHot = FOREGROUND_RED | FOREGROUND_INTENSITY;
constexpr WORD kWarm = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
constexpr WORD kPrompt = BACKGROUND_RED | BACKGROUND_GREEN | BACKGROUND_INTENSITY;   // black on yellow
constexpr WORD kGood = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
constexpr double kHotCpu = 25, kWarmCpu = 5;   // percent of the computer

// ---------------------------------------------------------------- times and sizes
constexpr ULONGLONG kSampleMs = 1000;
constexpr DWORD kFirstIntervalMs = 250;   // so that the list opens with CPU figures instead of zeros
constexpr ULONGLONG kMessageMs = 6000;    // how long a message stays
constexpr DWORD kFailureShownMs = 8000;   // how long a window that only has bad news stays open
constexpr u32 kIdlePid = 0, kSystemPid = 4;
constexpr u32 kNoSession = ~0u;           // Windows did not say
constexpr DWORD kSeDebugPrivilege = 20;   // the number is fixed by the kernel
constexpr int kNameChars = 48;
constexpr int kInputChars = 480;
constexpr int kMessageChars = 200;
constexpr int kPathChars = 600;
constexpr int kPromptNameChars = 30;   // so much of a name that the question behind it fits a narrow window
constexpr int kTreeRounds = 8;
constexpr int kMinWidth = 20, kMinHeight = 6;

struct Row {
    u32 pid, parent, session;
    u32 threads, handles;   // 0 threads: not known (see oneByOne)
    u64 created, cpuTime, memory;
    double cpu;   // percent of the computer
    bool suspended;
    wchar_t name[kNameChars];
};
struct Earlier {   // of the sample before
    u32 pid;
    u64 created, cpuTime;
};
struct Victim {   // one process of a tree that is being ended
    u32 pid;
    u64 created;
    HANDLE process;
    DWORD error;   // why it could not be opened
    bool frozen;
};

// The memory that is there from the start (see above). It is part of the program image, and Windows
// counts all of it against the program from its first moment, used or not, in every run of the
// windowed program too: so it is what the console cannot do without, and no more. That is the table
// of a thousand processes and the screen. The kernel's own list of all processes and threads, close
// to a megabyte on an ordinary machine, is not: the console takes the block the program lent it (see
// lendRescueConsole), or asks Windows, and with neither it goes from one process to the next
// (oneByOne), which needs no memory to speak of.
constexpr int kBaseRows = 1024, kMaxRows = 65536;
constexpr int kBaseList = 64 * 1024, kMaxList = 64 * 1024 * 1024;
constexpr int kBaseCells = 240 * 80, kMaxCells = 4 * 1024 * 1024;
constexpr int kMaxTree = 2048;
Row g_rows[kBaseRows];
Earlier g_earlier[kBaseRows];
int g_order[kBaseRows];
alignas(16) BYTE g_list[kBaseList];
CHAR_INFO g_cells[kBaseCells];
Victim g_tree[kMaxTree];
std::atomic<BYTE*> g_lent{nullptr};   // see lendRescueConsole
std::atomic<int> g_lentBytes{0};      // set before g_lent
std::atomic<bool> g_inUse{false};

// The tables above are there once, so there is one console, or one rescueEnd(), at a time.
class OnlyOne {
public:
    OnlyOne() : mine_(!g_inUse.exchange(true)) {}
    ~OnlyOne() {
        if (mine_) g_inUse.store(false);
    }
    OnlyOne(const OnlyOne&) = delete;
    OnlyOne& operator=(const OnlyOne&) = delete;
    explicit operator bool() const { return mine_; }

private:
    const bool mine_;
};

// An array that begins in the program image and can be exchanged for a larger one from Windows.
template <class T>
class Table {
public:
    template <int N>
    explicit Table(T (&base)[N]) : at(base), capacity(N) {}
    ~Table() {
        if (borrowed_) VirtualFree(at, 0, MEM_RELEASE);
    }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    // Room for `want` elements; the first `keep` stay as they are. False: no memory, nothing has changed.
    bool grow(int want, int keep) {
        if (want <= capacity) return true;
        T* fresh =
            static_cast<T*>(VirtualAlloc(nullptr, sizeof(T) * (SIZE_T)want, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!fresh) return false;
        for (int i = 0; i < keep; ++i)
            fresh[i] = at[i];
        if (borrowed_) VirtualFree(at, 0, MEM_RELEASE);
        at = fresh;
        capacity = want;
        borrowed_ = true;
        return true;
    }

    // Memory somebody else owns and keeps for as long as this lives, in place of the array in the image.
    void adopt(T* memory, int count) {
        if (borrowed_ || count <= capacity) return;
        at = memory;
        capacity = count;
    }

    T* at;
    int capacity;

private:
    bool borrowed_ = false;
};

// ================================================================ text
int length(const wchar_t* s) {
    int n = 0;
    while (s[n])
        ++n;
    return n;
}

// Puts a line together in a buffer of fixed size. What does not fit is cut off.
class Text {
public:
    template <int N>
    explicit Text(wchar_t (&buf)[N]) : Text(buf, N) {}
    Text(wchar_t* buf, int cap) : buf_(buf), cap_(buf ? cap : 0) {
        if (cap_ > 0) buf_[0] = 0;
    }
    Text& add(wchar_t c) {
        if (len_ + 1 >= cap_) return *this;
        buf_[len_++] = c;
        buf_[len_] = 0;
        return *this;
    }
    Text& add(const wchar_t* s, int most = INT_MAX) {
        for (int i = 0; i < most && s[i]; ++i)
            add(s[i]);
        return *this;
    }
    Text& num(u64 v) {
        wchar_t digits[20];
        int n = 0;
        do
            digits[n++] = (wchar_t)(L'0' + v % 10);
        while (v /= 10);
        for (int i = n - 1; i >= 0; --i)
            add(digits[i]);
        return *this;
    }
    // A number that is not negative, with `decimals` digits behind the point.
    Text& fixed(double v, int decimals) {
        u64 scale = 1;
        for (int i = 0; i < decimals; ++i)
            scale *= 10;
        const u64 scaled = (u64)(v * (double)scale + 0.5);
        num(scaled / scale);
        if (decimals) add(L'.');
        for (u64 rest = scaled % scale, place = scale / 10; place; rest %= place, place /= 10)
            add((wchar_t)(L'0' + rest / place));
        return *this;
    }
    Text& right(const wchar_t* s, int width) {
        for (int i = length(s); i < width; ++i)
            add(L' ');
        return add(s);
    }
    Text& right(u64 v, int width) {
        wchar_t cell[24];
        Text(cell).num(v);
        return right(cell, width);
    }
    Text& left(const wchar_t* s, int width) {
        add(s, width);
        for (int i = length(s); i < width; ++i)
            add(L' ');
        return *this;
    }
    Text& bytes(u64 v) {
        const double kb = (double)v / 1024.0;
        if (kb < 1024.0) return fixed(kb, 0).add(L" KB");
        if (kb < 1024.0 * 1024.0) return fixed(kb / 1024.0, 1).add(L" MB");
        return fixed(kb / 1024.0 / 1024.0, 2).add(L" GB");
    }
    int size() const { return len_; }

private:
    wchar_t* buf_;
    int cap_, len_ = 0;
};

// A process may be called anything. What would move the cursor, start an escape sequence or turn the
// direction of writing around is shown as a question mark.
wchar_t printable(wchar_t c) {
    const bool control = c < 0x20 || (c >= 0x7F && c < 0xA0);
    const bool direction = (c >= 0x200E && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
    return control || direction ? L'?' : c;
}

wchar_t fold(wchar_t c) {
    return native::RtlUpcaseUnicodeChar(c);
}

int compareText(const wchar_t* a, const wchar_t* b) {
    while (*a && fold(*a) == fold(*b)) {
        ++a;
        ++b;
    }
    return (int)fold(*a) - (int)fold(*b);
}

bool containsText(const wchar_t* hay, const wchar_t* needle) {
    if (!*needle) return true;
    for (; *hay; ++hay) {
        const wchar_t *h = hay, *n = needle;
        while (*h && *n && fold(*h) == fold(*n)) {
            ++h;
            ++n;
        }
        if (!*n) return true;
    }
    return false;
}

// What follows `start` in `text`, or null when `text` does not begin with it.
const wchar_t* after(const wchar_t* text, const wchar_t* start) {
    while (*start) {
        if (fold(*text) != fold(*start)) return nullptr;
        ++text;
        ++start;
    }
    return text;
}

// ================================================================ the list of processes
struct Processes {
    Table<Row> rows{g_rows};
    Table<Earlier> earlier{g_earlier};
    Table<int> order{g_order};   // indexes into `rows`, as they are shown
    Table<BYTE> list{g_list};    // the kernel's own list
    int listBytes = 0;
    bool whole = false;    // `list` is good; otherwise `rows` is all there is (see oneByOne)
    bool failed = false;   // the last attempt brought nothing at all
    int count = 0, earlierCount = 0;
    int missing = 0;   // processes that had no room in `rows`
    double cpuTotal = 0;
    LONGLONG takenAt = 0;   // QueryPerformanceCounter

    Processes() {
        if (BYTE* const lent = g_lent.load()) list.adopt(lent, g_lentBytes.load());
    }
    int room() const { return std::min({rows.capacity, earlier.capacity, order.capacity}); }
};

void rowFromList(const native::ProcessInfo& p, const BYTE* list, int listBytes, Row& r) {
    r.pid = (u32)(ULONG_PTR)p.pid;
    r.parent = (u32)(ULONG_PTR)p.parent;
    r.session = p.session;
    r.threads = p.threads;
    r.handles = p.handles;
    r.created = (u64)p.createTime.QuadPart;
    r.cpuTime = (u64)p.kernelTime.QuadPart + (u64)p.userTime.QuadPart;
    r.memory = (u64)p.privateWorkingSet.QuadPart;
    r.cpu = 0;
    Text name(r.name);
    const BYTE* text = reinterpret_cast<const BYTE*>(p.image.text);
    if (r.pid == kIdlePid) {
        name.add(L"System Idle Process");
    } else if (text >= list && p.image.length && text + p.image.length <= list + listBytes) {
        for (int i = 0; i < p.image.length / 2; ++i)
            name.add(printable(p.image.text[i]));
    } else {
        name.add(r.pid == kSystemPid ? L"System" : L"(unnamed)");
    }
    // Suspended: every thread is waiting with the reason "suspended".
    auto* threads = reinterpret_cast<const native::ThreadInfo*>(&p + 1);
    r.suspended = r.threads > 0 && r.pid != kIdlePid;
    for (u32 t = 0; t < r.threads && r.suspended; ++t)
        if (threads[t].state != native::kWaiting || threads[t].waitReason != native::kSuspended) r.suspended = false;
}

// Goes through every process of the last reading: from the kernel's own list when there is one, so that
// processes without a place in the table are found as well.
class Each {
public:
    explicit Each(const Processes& p) : p_(p) {}
    bool next(Row& r) {
        if (!p_.whole) {
            if (at_ >= p_.count) return false;
            r = p_.rows.at[at_++];
            return true;
        }
        const int left = p_.listBytes - at_;
        if (done_ || left < (int)sizeof(native::ProcessInfo)) return false;
        const auto* p = reinterpret_cast<const native::ProcessInfo*>(p_.list.at + at_);
        // not the layout we know
        if (p->threads > (left - sizeof(native::ProcessInfo)) / sizeof(native::ThreadInfo)) return false;
        rowFromList(*p, p_.list.at, p_.listBytes, r);
        if (!p->next || p->next > (ULONG)left)
            done_ = true;
        else
            at_ += (int)p->next;
        return true;
    }

private:
    const Processes& p_;
    int at_ = 0;
    bool done_ = false;
};

bool readList(Processes& p) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        ULONG need = 0;
        const native::Status st =
            native::NtQuerySystemInformation(native::kProcessList, p.list.at, (ULONG)p.list.capacity, &need);
        if (native::ok(st)) {
            p.listBytes = need && need < (ULONG)p.list.capacity ? (int)need : p.list.capacity;
            return true;
        }
        if (st != native::kListTooLong || need > (ULONG)kMaxList / 2) return false;
        if (!p.list.grow((int)(need + need / 4 + 64 * 1024), 0)) return false;   // room for those that start meanwhile
    }
    return false;
}

struct Times {
    u64 created = 0, ended = 0, used = 0;
};
bool timesOf(HANDLE process, Times& t) {
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &ended, &kernel, &user)) return false;
    const auto number = [](const FILETIME& f) {
        return ((u64)f.dwHighDateTime << 32) | f.dwLowDateTime;
    };
    t = Times{number(created), number(ended), number(kernel) + number(user)};
    return true;
}

bool rowFromHandle(HANDLE h, Row& r) {
    native::ProcessBasics basics{};
    if (!native::ok(native::NtQueryInformationProcess(h, native::kBasics, &basics, sizeof(basics), nullptr)))
        return false;
    Times times;
    // (one that has ended stays around while somebody holds a handle to it)
    if (!timesOf(h, times) || times.ended) return false;
    r = {};
    r.pid = (u32)(ULONG_PTR)basics.pid;
    r.parent = (u32)(ULONG_PTR)basics.parent;
    r.created = times.created;
    r.cpuTime = times.used;
    DWORD session = 0;
    r.session = ProcessIdToSessionId(r.pid, &session) ? session : kNoSession;
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(h, &memory, sizeof(memory))) r.memory = memory.WorkingSetSize;
    struct {
        native::UnicodeString image;
        wchar_t room[kPathChars];
    } path;
    Text name(r.name);
    if (native::ok(native::NtQueryInformationProcess(h, native::kImageName, &path, sizeof(path), nullptr)) &&
        path.image.length) {
        const int n = path.image.length / 2;
        int start = n;
        while (start > 0 && path.image.text[start - 1] != L'\\')
            --start;
        for (int i = start; i < n; ++i)
            name.add(printable(path.image.text[i]));
    }
    if (!name.size()) name.add(r.pid == kSystemPid ? L"System" : L"(unnamed)");
    return true;
}

// When there is no memory for the kernel's list: from one process to the next, which needs none to
// speak of. Finds the processes this user may ask about, and can tell neither their threads nor their
// handles.
bool oneByOne(Processes& p) {
    p.count = p.missing = 0;
    HANDLE at = nullptr;
    for (;;) {
        HANDLE next = nullptr;
        const native::Status st = native::NtGetNextProcess(at, PROCESS_QUERY_LIMITED_INFORMATION, 0, 0, &next);
        if (at) CloseHandle(at);
        if (!native::ok(st) || !next) break;
        at = next;
        if (p.count >= p.room())
            ++p.missing;
        else if (rowFromHandle(at, p.rows.at[p.count]))
            ++p.count;
    }
    return p.count > 0;
}

// Reads the processes anew, for Each. The table is only touched when the kernel's list cannot be had.
bool refreshList(Processes& p) {
    p.whole = readList(p);
    return p.whole || oneByOne(p);
}

const Earlier* findEarlier(const Processes& p, u32 pid) {
    const Earlier *first = p.earlier.at, *end = first + p.earlierCount;
    const Earlier* found = std::lower_bound(first, end, pid, [](const Earlier& e, u32 v) { return e.pid < v; });
    return found != end && found->pid == pid ? found : nullptr;
}

// A full sample: the table, and what each process has used since the last one.
bool sample(Processes& p) {
    p.failed = !refreshList(p);
    LARGE_INTEGER now{}, frequency{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    if (p.failed) {
        p.count = 0;
        return false;
    }
    if (p.whole) {
        Row r;
        int total = 0;
        for (Each e(p); e.next(r);)
            ++total;
        if (total > p.room()) {
            const int want = std::min(total + total / 4, kMaxRows);
            if (p.earlier.grow(want, p.earlierCount) && p.rows.grow(want, 0)) p.order.grow(want, 0);
        }
        p.count = p.missing = 0;
        for (Each e(p); e.next(r);) {
            if (p.count < p.room())
                p.rows.at[p.count++] = r;
            else
                ++p.missing;
        }
    }

    // Processor time against what all processors of the computer had to give in between - by a clock that
    // nobody sets.
    const double seconds =
        p.takenAt && frequency.QuadPart ? (double)(now.QuadPart - p.takenAt) / (double)frequency.QuadPart : 0;
    const DWORD processors = std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    const double capacity = seconds * 1e7 * (double)processors;
    p.takenAt = now.QuadPart;
    double idle = -1, used = 0;
    for (int i = 0; i < p.count; ++i) {
        Row& r = p.rows.at[i];
        const Earlier* before = capacity > 0 ? findEarlier(p, r.pid) : nullptr;
        r.cpu = before && before->created == r.created && r.cpuTime >= before->cpuTime
                    ? 100.0 * (double)(r.cpuTime - before->cpuTime) / capacity
                    : 0;
        if (r.pid == kIdlePid)
            idle = r.cpu;
        else
            used += r.cpu;
    }
    if (capacity > 0) p.cpuTotal = std::clamp(idle >= 0 ? 100.0 - idle : used, 0.0, 100.0);

    p.earlierCount = p.count;
    for (int i = 0; i < p.count; ++i)
        p.earlier.at[i] = Earlier{p.rows.at[i].pid, p.rows.at[i].created, p.rows.at[i].cpuTime};
    std::sort(p.earlier.at, p.earlier.at + p.earlierCount,
              [](const Earlier& a, const Earlier& b) { return a.pid < b.pid; });
    return true;
}

bool find(const Processes& p, u32 pid, Row& r) {
    for (Each e(p); e.next(r);)
        if (r.pid == pid) return true;
    return false;
}

// ================================================================ state
enum class Mode { List, Question, Filter, Run };
enum class Sort { Cpu, Memory, Pid, Name };
enum class Action { End, EndTree, Suspend };

// A process somebody chose: the id alone could belong to another one by the time it is acted on.
struct Target {
    u32 pid = 0;
    u64 created = 0;
    wchar_t name[kNameChars] = L"";
};
struct View {
    Table<CHAR_INFO> cells{g_cells};
    HANDLE in = nullptr, out = nullptr;
    int width = 0, height = 0;
    SHORT left = 0, top = 0;
    bool drawn = false;   // what is on the screen is what this program believes is there
    int shown = 0, selected = 0, scroll = 0;
    u32 selectedPid = 0;
    Sort sort = Sort::Cpu;
    bool reversed = false;   // the other way round: smallest first for CPU and memory, largest first for id and name
    // The list is to show the selected row when it is drawn next: the user went there. (A sample that moves the
    // selected process does not move the list: what is at the top stays in view.)
    bool reveal = true;
    wchar_t filter[64] = L"";
    const wchar_t* reason = nullptr;
};
struct Input {
    Mode mode = Mode::List;
    wchar_t line[kInputChars] = L"";   // Filter and Run
    int length = 0;
    bool tooLong = false;          // something typed did not fit
    Action action = Action::End;   // Question
    Target target;
    bool unsure = false;      // ... about a process that may be vital
    bool justAsked = false;   // the question has not been on the screen yet
};
struct Message {
    wchar_t text[kMessageChars] = L"";
    WORD attr = kNormal;
    ULONGLONG until = 0;
};
// The processes this console itself depends on. 0 = none, or not known.
struct Own {
    u32 self = 0;
    u32 host = 0;          // draws the console's window and reads its keyboard
    u32 hostStarter = 0;   // ... on behalf of this one (Windows Terminal)
    u32 caller = 0;        // the shell that waits for this program to end
};
struct State {
    Processes ps;
    View view;
    Input input;
    Message message;
    Own own;
    int debugPrivilege = -1;   // -1: not tried yet
    bool quit = false;
};

Text say(State& s, WORD attr) {
    s.message.attr = attr;
    s.message.until = GetTickCount64() + kMessageMs;
    return Text(s.message.text);
}

Text& addTarget(Text& t, const wchar_t* name, u32 pid, int most = INT_MAX) {
    return t.add(name, most).add(L" (").num(pid).add(L")");
}

// Set by the console when the user presses Ctrl+Break or closes the window. (Ctrl+C arrives as a key.)
std::atomic<bool> g_stopRequested{false};
BOOL WINAPI onConsoleEvent(DWORD) {
    g_stopRequested.store(true);
    return TRUE;
}

// ================================================================ opening processes
bool enableDebugPrivilege(State& s) {
    if (s.debugPrivilege >= 0) return s.debugPrivilege == 1;
    s.debugPrivilege = 0;
    HANDLE token = nullptr;
    if (!native::ok(native::NtOpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)))
        return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid.LowPart = kSeDebugPrivilege;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const native::Status st = native::NtAdjustPrivilegesToken(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    native::NtClose(token);
    s.debugPrivilege = st == 0 ? 1 : 0;   // any other success code means the privilege is not held
    return s.debugPrivilege == 1;
}

HANDLE openProcess(State& s, u32 pid, DWORD access, DWORD& err) {
    HANDLE h = OpenProcess(access, FALSE, pid);
    if (!h && GetLastError() == ERROR_ACCESS_DENIED && enableDebugPrivilege(s)) h = OpenProcess(access, FALSE, pid);
    err = h ? 0 : GetLastError();
    return h;
}

// The process that was meant, opened - or null, with ERROR_INVALID_PARAMETER in `err` when it has gone,
// even if another one has its id by now. While the handle is held the id stays with this process.
HANDLE openTarget(State& s, u32 pid, u64 created, DWORD access, DWORD& err) {
    HANDLE h = openProcess(s, pid, access | PROCESS_QUERY_LIMITED_INFORMATION, err);
    Times times;
    if (!h || (timesOf(h, times) && times.created == created)) return h;
    CloseHandle(h);
    err = ERROR_INVALID_PARAMETER;
    return nullptr;
}

const wchar_t* why(DWORD err) {
    switch (err) {
        case ERROR_ACCESS_DENIED: return L"access denied (needs administrator rights)";
        case ERROR_INVALID_PARAMETER: return L"it has already exited";
        default: return L"Windows refused";
    }
}

// ================================================================ what must be left alone
enum class Vital { No, Yes, Unknown };
enum class File { None, InSystem32, Elsewhere, Unknown };

// "\Device\HarddiskVolume3\Windows\System32\", the way the kernel writes it: the folder ntdll was loaded from.
bool system32Folder(wchar_t (&out)[kPathChars]) {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const DWORD n = ntdll ? K32GetMappedFileNameW(GetCurrentProcess(), ntdll, out, kPathChars) : 0;
    if (!n || n >= kPathChars) return false;
    int end = (int)n;
    while (end > 0 && out[end - 1] != L'\\')
        --end;
    out[end] = 0;
    return end > 0;
}

// Where the program of a process lies. The kernel answers this for every process, whoever asks.
File fileOf(u32 pid) {
    wchar_t path[kPathChars], folder[kPathChars];
    native::ImageOfProcess info{};
    info.pid = (HANDLE)(ULONG_PTR)pid;
    info.image.text = path;
    info.image.capacity = (USHORT)(sizeof(path) - sizeof(wchar_t));
    if (!native::ok(native::NtQuerySystemInformation(native::kImageOfProcess, &info, sizeof(info), nullptr)))
        return File::Unknown;
    const int n = std::min<int>(info.image.length / 2, kPathChars - 1);
    path[n] = 0;
    if (!std::count(path, path + n, L'\\')) return File::None;   // a process of the kernel's own: a name at most
    const wchar_t* name = after(path, L"\\SystemRoot\\System32\\");
    if (!name) {
        if (!system32Folder(folder)) return File::Unknown;
        name = after(path, folder);
    }
    return name && !std::count(name, (const wchar_t*)path + n, L'\\') ? File::InSystem32 : File::Elsewhere;
}

template <int N>
bool isOneOf(const Row& r, const wchar_t* const (&names)[N]) {
    return std::any_of(names, names + N, [&r](const wchar_t* name) { return !compareText(r.name, name); });
}

// Whether a process runs as Windows' own account.
RunsAs accountOf(HANDLE process) {
    HANDLE token = nullptr;
    if (!native::ok(native::NtOpenProcessToken(process, TOKEN_QUERY, &token))) return RunsAs::NotKnown;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    ULONG got = 0;
    const bool read = native::ok(native::NtQueryInformationToken(token, TokenUser, user, sizeof(user), &got));
    native::NtClose(token);
    if (!read) return RunsAs::NotKnown;
    const SID& sid = *static_cast<const SID*>(reinterpret_cast<const TOKEN_USER*>(user)->User.Sid);
    static constexpr SID_IDENTIFIER_AUTHORITY kWindows = SECURITY_NT_AUTHORITY;
    const bool system = sid.SubAuthorityCount == 1 && sid.SubAuthority[0] == SECURITY_LOCAL_SYSTEM_RID &&
                        std::equal(kWindows.Value, kWindows.Value + 6, sid.IdentifierAuthority.Value);
    return system ? RunsAs::System : RunsAs::SomebodyElse;
}

// One of kVitalPrograms: is it where, and as old as, the one Windows itself has started?
bool startedByWindows(const Processes& p, const Row& r) {
    if (isOneOf(r, kVitalInSession0)) return r.session == 0;
    Row other;
    for (Each e(p); e.next(other);)
        if (other.session == r.session && other.created < r.created && !compareText(other.name, r.name)) return false;
    return true;
}

// Does Windows stop when this process ends? By the rule in process_vital.h, which the rest of the program
// goes by as well. Unlike that, this says so when it does not know: where Windows gives no answer and
// nothing else speaks for the process, the person at the keyboard is told and asked.
Vital isVital(State& s, const Row& r) {
    if (r.pid == kIdlePid || r.pid == kSystemPid) return Vital::Yes;
    VitalMark mark = VitalMark::MayNotAsk;
    RunsAs user = RunsAs::NotKnown;
    DWORD err = 0;
    HANDLE h = openTarget(s, r.pid, r.created, PROCESS_QUERY_INFORMATION, err);
    // (recent Windows versions answer with the smaller right as well)
    if (!h) h = openTarget(s, r.pid, r.created, 0, err);
    if (h) {
        ULONG stops = 0;
        if (native::ok(native::NtQueryInformationProcess(h, native::kStopsComputer, &stops, sizeof(stops), nullptr)))
            mark = stops ? VitalMark::Marked : VitalMark::NotMarked;
        user = accountOf(h);
        CloseHandle(h);
    }
    const bool kernels = isOneOf(r, kVitalKernelProcesses);
    const VitalFile named = !isOneOf(r, kVitalPrograms)           ? VitalFile::None
                            : compareText(r.name, kVitalUnmarked) ? VitalFile::Marked
                                                                  : VitalFile::Unmarked;
    VitalFile file = VitalFile::None;
    // (else its file makes no difference)
    if (mark != VitalMark::Marked && (kernels || isVitalProcess(mark, named, user, true))) {
        const File where = fileOf(r.pid);
        if (where == File::Unknown) return Vital::Unknown;
        if (kernels && where == File::None && r.session == 0) return Vital::Yes;
        if (where == File::InSystem32) file = named;
    }
    if (isVitalProcess(mark, file, user, file != VitalFile::None && startedByWindows(s.ps, r))) return Vital::Yes;
    return mark == VitalMark::MayNotAsk ? Vital::Unknown : Vital::No;
}

// Finds out which processes this console depends on. `borrowed`: it runs in somebody else's console.
void learnOwn(State& s, bool borrowed) {
    Own& o = s.own;
    o.self = GetCurrentProcessId();
    ULONG_PTR host = 0;
    if (native::ok(
            native::NtQueryInformationProcess(GetCurrentProcess(), native::kConsoleHost, &host, sizeof(host), nullptr)))
        o.host = (u32)(host & ~(ULONG_PTR)3);   // (the lowest bits are flags: process ids are multiples of 4)
    // Who started a process - if it is still there, and not a later one with the same id.
    const auto starterOf = [&s](u32 pid) {
        Row child, parent;
        return pid && find(s.ps, pid, child) && find(s.ps, child.parent, parent) && parent.created <= child.created
                   ? parent.pid
                   : 0u;
    };
    if (borrowed) o.caller = starterOf(o.self);
    const u32 starter = starterOf(o.host);
    if (starter != o.self) o.hostStarter = starter;
}

// ================================================================ actions
struct EndResult {
    int ended = 0, failed = 0;
    int kept = 0;   // children left alone: vital, perhaps vital, or this console
    DWORD firstError = 0;
    bool gone = false;                      // the target itself had ended before anything was done
    bool tooMany = false, unread = false;   // there may be children that were not found
    bool complete() const { return !gone && !failed && !tooMany && !unread; }
};

constexpr DWORD kEndAccess = PROCESS_TERMINATE | SYNCHRONIZE;

// Opens a process that is to be ended, and freezes it if it is one of a tree. False when it has gone.
bool openVictim(State& s, Victim& v, bool freeze) {
    v.process = freeze ? openTarget(s, v.pid, v.created, kEndAccess | PROCESS_SUSPEND_RESUME, v.error) : nullptr;
    if (v.process)
        v.frozen = native::ok(native::NtSuspendProcess(v.process));
    else
        v.process = openTarget(s, v.pid, v.created, kEndAccess, v.error);
    return v.process || v.error != ERROR_INVALID_PARAMETER;
}

// Adds every process that one of the first `n` victims started, their children included. Returns the new
// number. With `act` each is opened and frozen as it is found.
int addChildren(State& s, int n, bool act, EndResult& r) {
    r.kept = 0;
    for (int at = 0; at < n; ++at) {
        Row c;
        for (Each e(s.ps); e.next(c);) {
            if (c.parent != g_tree[at].pid || c.pid == c.parent || c.created < g_tree[at].created) continue;
            if (std::any_of(g_tree, g_tree + n, [&c](const Victim& v) { return v.pid == c.pid; })) continue;
            if (c.pid == s.own.self || c.pid == s.own.host || isVital(s, c) != Vital::No) {
                ++r.kept;
                continue;
            }
            if (n == kMaxTree) {
                r.tooMany = true;
                continue;
            }
            Victim v{c.pid, c.created, nullptr, 0, false};
            if (!act || openVictim(s, v, true)) g_tree[n++] = v;
        }
    }
    return n;
}

// Ends a process, with `tree` everything it started as well. Decided before: that this may be done.
EndResult endTarget(State& s, const Target& t, bool tree) {
    EndResult r;
    int n = 1;
    g_tree[0] = Victim{t.pid, t.created, nullptr, 0, false};
    if (!openVictim(s, g_tree[0], tree)) {
        r.gone = true;
        return r;
    }
    if (tree) {
        // From the top down, each frozen as it is found: a parent that is frozen cannot replace a child
        // that has been ended. The list is read again until it has nobody new, for the ones that
        // were started while this was going on.
        for (int round = 0; round < kTreeRounds; ++round) {
            if (!refreshList(s.ps)) {
                r.unread = true;
                break;
            }
            const int before = n;
            n = addChildren(s, n, true, r);
            if (n == before) break;
        }
    }
    for (int i = 0; i < n; ++i) {
        Victim& v = g_tree[i];
        DWORD err = v.error;
        if (v.process) {
            if (!TerminateProcess(v.process, 1)) {
                err = GetLastError();
                if (WaitForSingleObject(v.process, 0) == WAIT_OBJECT_0)
                    err = 0;   // it has ended by itself meanwhile
                else if (v.frozen)
                    native::NtResumeProcess(v.process);   // it stays, so it has to run again
            }
            CloseHandle(v.process);
            v.process = nullptr;
        }
        if (!err)
            ++r.ended;
        else
            ++r.failed;
        if (err && !r.firstError) r.firstError = err;
    }
    return r;
}

// The result as a sentence. Returns its colour.
WORD describe(Text& m, const Target& t, const EndResult& r) {
    if (r.gone) {
        addTarget(m, t.name, t.pid).add(L" has already exited.");
        return kNormal;
    }
    WORD attr = kGood;
    if (!r.failed) {
        addTarget(m.add(L"Ended "), t.name, t.pid);
        if (r.ended > 1) m.add(L" and ").num((u64)(r.ended - 1)).add(L" child process(es)");
        m.add(L".");
    } else if (r.ended) {
        m.add(L"Ended ")
            .num((u64)r.ended)
            .add(L" of ")
            .num((u64)(r.ended + r.failed))
            .add(L"; the rest: ")
            .add(why(r.firstError))
            .add(L".");
        attr = kWarm;
    } else {
        addTarget(m.add(L"Could not end "), t.name, t.pid).add(L": ").add(why(r.firstError)).add(L".");
        attr = kHot;
    }
    if (r.kept) m.add(L" Skipped ").num((u64)r.kept).add(L" that Windows or this console needs.");
    if (r.tooMany || r.unread) {
        m.add(L" There may be more.");
        if (attr == kGood) attr = kWarm;
    }
    return attr;
}

void setSuspended(State& s, const Target& t, bool suspend) {
    DWORD err = 0;
    HANDLE h = openTarget(s, t.pid, t.created, PROCESS_SUSPEND_RESUME, err);
    if (h) {
        if (!native::ok(suspend ? native::NtSuspendProcess(h) : native::NtResumeProcess(h))) err = ERROR_GEN_FAILURE;
        CloseHandle(h);
    }
    if (!err) {
        Text m = say(s, kGood);
        addTarget(m.add(suspend ? L"Suspended " : L"Resumed "), t.name, t.pid).add(L".");
    } else {
        Text m = say(s, kHot);
        addTarget(m.add(suspend ? L"Could not suspend " : L"Could not resume "), t.name, t.pid)
            .add(L": ")
            .add(why(err))
            .add(L".");
    }
}

const Row* selectedRow(const State& s) {
    return s.view.shown ? &s.ps.rows.at[s.ps.order.at[s.view.selected]] : nullptr;
}

Target targetOf(const Row& r) {
    Target t;
    t.pid = r.pid;
    t.created = r.created;
    Text(t.name).add(r.name);
    return t;
}

// Why the selected process is not one to suspend: this console would be the one that stands still.
const wchar_t* neededHere(const Own& o, u32 pid) {
    if (pid == o.self) return L" is this console.";
    if (pid == o.host || pid == o.hostStarter) return L" shows this console's window.";
    if (pid == o.caller) return L" is waiting for this console.";
    return nullptr;
}

// A key that does something to the selected process: refuses, or asks first.
void ask(State& s, Action action) {
    const Row* r = selectedRow(s);
    if (!r) return;
    s.view.reveal = true;                              // (what is asked about is on the screen while it is asked)
    if (action == Action::Suspend && r->suspended) {   // waking a process up needs no second thoughts
        setSuspended(s, targetOf(*r), false);
        return;
    }
    if (action != Action::Suspend && r->pid == s.own.self) {
        say(s, kWarm).add(L"That is this console. Q quits.");
        return;
    }
    if (const wchar_t* needed = action == Action::Suspend ? neededHere(s.own, r->pid) : nullptr) {
        say(s, kWarm).add(L"Not suspended: ").add(r->name).add(needed);
        return;
    }
    const Vital vital = isVital(s, *r);
    if (vital == Vital::Yes) {
        say(s, kWarm).add(r->name).add(L" is critical to Windows: left alone.");
        return;
    }
    s.input.mode = Mode::Question;
    s.input.action = action;
    s.input.target = targetOf(*r);
    s.input.unsure = vital == Vital::Unknown;
    s.input.justAsked = true;
}

void arrange(State& s);

void carryOut(State& s) {
    const Input& i = s.input;
    if (i.action == Action::Suspend) {
        setSuspended(s, i.target, true);
        return;
    }
    const EndResult r = endTarget(s, i.target, i.action == Action::EndTree);
    Text m = say(s, kNormal);
    s.message.attr = describe(m, i.target, r);
    arrange(s);   // (reading the list again may have changed the table)
}

// ================================================================ starting a program
bool isFile(const wchar_t* path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

enum class Found { Yes, NoSuchFile, NotInWindows, NotFullPath };

// The file a typed word stands for: by its full path, or by its name if it is one of Windows' own
// programs. Windows would also look beside this program and in the current folder, and first at that -
// where anybody may have put a cmd.exe for an administrator to start.
Found findProgram(const wchar_t* word, const wchar_t* windows, wchar_t (&out)[kPathChars]) {
    bool path = false, dot = false;
    for (const wchar_t* c = word; *c; ++c) {
        if (*c == L'\\' || *c == L'/' || *c == L':') {
            path = true;
            dot = false;
        } else if (*c == L'.') {
            dot = true;
        }
    }
    const auto there = [&](const wchar_t* folder, const wchar_t* below) {
        Text(out).add(folder).add(below).add(word);
        if (isFile(out)) return true;
        Text(out).add(folder).add(below).add(word).add(L".exe");
        return !dot && isFile(out);
    };
    if (path) {
        if (!isFullPath(word)) return Found::NotFullPath;
        return there(L"", L"") ? Found::Yes : Found::NoSuchFile;
    }
    if (*windows)   // (without it these would be folders of whatever drive we happen to be on)
        for (const wchar_t* below : {L"\\System32\\", L"\\", L"\\System32\\WindowsPowerShell\\v1.0\\"})
            if (there(windows, below)) return Found::Yes;
    return Found::NotInWindows;
}

void runCommand(State& s) {
    const wchar_t* line = s.input.line;
    while (*line == L' ')
        ++line;
    // The program is the first word, or what is between the first quotation marks.
    wchar_t word[kInputChars];
    const bool quoted = *line == L'"';
    const wchar_t* rest = line + (quoted ? 1 : 0);
    int n = 0;
    while (*rest && *rest != (quoted ? L'"' : L' '))
        word[n++] = *rest++;
    word[n] = 0;
    if (quoted && *rest) ++rest;
    if (!n) return;
    constexpr int kShownChars = 60;

    wchar_t windows[MAX_PATH];
    const UINT got = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (!got || got >= MAX_PATH) windows[0] = 0;
    wchar_t program[kPathChars];
    switch (findProgram(word, windows, program)) {
        case Found::Yes: break;
        case Found::NoSuchFile:
            say(s, kHot)
                .add(L"There is no file \"")
                .add(word, kShownChars)
                .add(L"\". Put a path with spaces in quotes.");
            return;
        case Found::NotInWindows:
            say(s, kHot).add(L"Windows has no program \"").add(word, kShownChars).add(L"\". Give the full path.");
            return;
        case Found::NotFullPath: say(s, kHot).add(L"\"").add(word, kShownChars).add(L"\" is not a full path."); return;
    }
    wchar_t command[kPathChars + kInputChars];
    // the program that was found, then the rest as it was typed
    Text(command).add(L"\"").add(program).add(L"\"").add(rest);
    ProgramStart how;
    how.program = program;
    how.commandLine = command;
    how.folder = windows[0] ? windows : nullptr;   // at home there, instead of wherever this program was started from
    how.flags = CREATE_NEW_CONSOLE;
    DWORD pid = 0;
    if (const DWORD err = startProgram(how, &pid); err == ERROR_SUCCESS)
        say(s, kGood).add(L"Started ").add(word, kShownChars).add(L" (").num(pid).add(L").");
    else
        say(s, kHot).add(L"Could not start \"").add(word, kShownChars).add(L"\" (error ").num(err).add(L").");
}

// ================================================================ drawing
// Filters and sorts the table.
void arrange(State& s) {
    View& v = s.view;
    const Row* rows = s.ps.rows.at;
    int* order = s.ps.order.at;
    v.shown = 0;
    for (int i = 0; i < s.ps.count; ++i) {
        const Row& r = rows[i];
        if (r.pid == kIdlePid) continue;   // idle time is shown as the total, not as a process
        if (v.filter[0]) {
            wchar_t pid[16];
            Text(pid).num(r.pid);
            if (!containsText(r.name, v.filter) && compareText(pid, v.filter)) continue;
        }
        order[v.shown++] = i;
    }
    const Sort how = v.sort;
    const bool reversed = v.reversed;
    std::sort(order, order + v.shown, [rows, how, reversed](int ia, int ib) {
        // (The usual way first: the busiest and the largest on top, ids and names from the smallest on.)
        const Row &a = rows[reversed ? ib : ia], &b = rows[reversed ? ia : ib];
        if (how == Sort::Cpu && a.cpu != b.cpu) return a.cpu > b.cpu;
        if ((how == Sort::Cpu || how == Sort::Memory) && a.memory != b.memory) return a.memory > b.memory;
        if (how == Sort::Name)
            if (const int c = compareText(a.name, b.name)) return c < 0;
        return a.pid < b.pid;
    });
    // The selection follows its process, not its position.
    int found = -1;
    for (int i = 0; i < v.shown && found < 0; ++i)
        if (rows[order[i]].pid == v.selectedPid) found = i;
    v.selected = found >= 0 ? found : std::max(0, std::min(v.selected, v.shown - 1));
    v.selectedPid = v.shown ? rows[order[v.selected]].pid : 0;
}

void put(View& v, int x, int y, const wchar_t* text, WORD attr, int width = -1) {
    if (y < 0 || y >= v.height) return;
    CHAR_INFO* line = v.cells.at + (size_t)y * v.width;
    int i = 0;
    for (; text[i] && x + i < v.width && (width < 0 || i < width); ++i) {
        line[x + i].Char.UnicodeChar = text[i];
        line[x + i].Attributes = attr;
    }
    for (; i < width && x + i < v.width; ++i) {
        line[x + i].Char.UnicodeChar = L' ';
        line[x + i].Attributes = attr;
    }
}

bool fitScreen(View& v) {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(v.out, &info)) return false;
    v.left = info.srWindow.Left;
    v.top = info.srWindow.Top;
    v.width = info.srWindow.Right - info.srWindow.Left + 1;
    v.height = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (v.width < kMinWidth || v.height < kMinHeight || v.width > kMaxCells / v.height) return false;
    return v.cells.grow(v.width * v.height, 0);
}

void drawTitle(State& s) {
    View& v = s.view;
    const Processes& p = s.ps;
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    GlobalMemoryStatusEx(&m);
    wchar_t line[512];
    Text(line)
        .add(L" Task Warden rescue console (build ")
        .num(TW_BUILD_NUMBER)
        .add(kBuildMark)
        .add(L")    CPU ")
        .right((u64)(p.cpuTotal + 0.5), 3)
        .add(L"%    Memory ")
        .num(m.dwMemoryLoad)
        .add(L"% (")
        .bytes(m.ullTotalPhys - m.ullAvailPhys)
        .add(L" of ")
        .bytes(m.ullTotalPhys)
        .add(L")    ")
        .num((u64)std::max(0, p.count - (p.whole ? 1 : 0) + p.missing))   // without the idle process, which is none
        .add(L" processes");
    put(v, 0, 0, line, kTitle, v.width);

    Text second(line);
    second.add(L" ");
    WORD attr = kDim;
    if (p.failed) {
        second.add(L"The process list cannot be read. Retrying every second.");
        attr = kHot;
    } else if (!p.whole) {
        second.add(L"Low memory: a shorter list, without threads and handles.");
        attr = kWarm;
    } else {
        second.add(v.reason && *v.reason ? v.reason : L"");
    }
    put(v, 0, 1, line, attr, v.width);
}

// The table; returns the first screen line below it.
int drawList(State& s) {
    View& v = s.view;
    const Processes& p = s.ps;
    const int nameWidth = v.width >= 110 ? 44 : v.width >= 90 ? 34 : 24;
    // The heading of the column the list is sorted by says which way: v largest first, ^ smallest first.
    const auto heading = [&v](Sort column, const wchar_t* plain, const wchar_t* falling, const wchar_t* rising) {
        if (v.sort != column) return plain;
        const bool largestFirst = (column == Sort::Cpu || column == Sort::Memory) != v.reversed;
        return largestFirst ? falling : rising;
    };
    wchar_t line[512];
    Text(line)
        .right(heading(Sort::Pid, L"PID", L"PID v", L"PID ^"), 8)
        .add(L"  ")
        .left(heading(Sort::Name, L"NAME", L"NAME v", L"NAME ^"), nameWidth)
        .add(L" ")
        .right(heading(Sort::Cpu, L"CPU%", L"CPU% v", L"CPU% ^"), 7)
        .add(L" ")
        .right(heading(Sort::Memory, L"MEMORY", L"MEMORY v", L"MEMORY ^"), 11)
        .add(L" ")
        .right(L"THREADS", 8)
        .add(L" ")
        .right(L"HANDLES", 8)
        .add(L"  STATE");
    constexpr int kTop = 3, kBelow = 2;   // title, reason, headings above; message and keys below
    put(v, 0, kTop - 1, line, kBright, v.width);

    const int rows = v.height - kTop - kBelow;
    if (std::exchange(v.reveal, false)) {
        if (v.selected < v.scroll) v.scroll = v.selected;
        if (v.selected >= v.scroll + rows) v.scroll = v.selected - rows + 1;
    }
    v.scroll = std::max(0, std::min(v.scroll, v.shown - rows));
    for (int i = 0; i < rows && v.scroll + i < v.shown; ++i) {
        const Row& r = p.rows.at[p.order.at[v.scroll + i]];
        wchar_t cpu[16], memory[24];
        Text(cpu).fixed(r.cpu, 1);
        Text(memory).bytes(r.memory);
        Text t(line);
        t.right(r.pid, 8)
            .add(L"  ")
            .left(r.name, nameWidth)
            .add(L" ")
            .right(cpu, 7)
            .add(L" ")
            .right(memory, 11)
            .add(L" ");
        if (r.threads)
            t.right(r.threads, 8).add(L" ").right(r.handles, 8);
        else
            t.right(L"-", 8).add(L" ").right(L"-", 8);
        t.add(r.suspended ? L"  suspended" : L"  ");
        const bool selected = v.scroll + i == v.selected;
        put(v, 0, kTop + i, line,
            selected            ? kSelected
            : r.suspended       ? kDim
            : r.cpu >= kHotCpu  ? kHot
            : r.cpu >= kWarmCpu ? kWarm
                                : kNormal,
            v.width);
    }
    if (!v.shown)
        put(v, 2, kTop + 1, v.filter[0] ? L"No match. Esc clears the filter." : L"No processes could be read.", kWarm);
    return kTop + rows;
}

// The line below the table: a question, what is being typed, a message, or what the table leaves out.
// Returns the column for the cursor, or -1 for none.
int drawPrompt(State& s, int y) {
    View& v = s.view;
    const Input& in = s.input;
    wchar_t line[512];
    Text t(line);
    t.add(L" ");
    if (in.mode == Mode::Question) {
        addTarget(t.add(in.action == Action::Suspend ? L"Suspend " : L"End "), in.target.name, in.target.pid,
                  kPromptNameChars);
        if (in.action == Action::EndTree) t.add(L" and its children");
        t.add(L"?  Y = yes, N = no");
        put(v, 0, y, line, kPrompt, v.width);
        if (in.unsure) put(v, 0, y - 1, L" Windows may need this process: the computer could stop.", kPrompt, v.width);
        return -1;
    }
    if (in.mode == Mode::Filter || in.mode == Mode::Run) {
        t.add(in.mode == Mode::Filter ? L"Show only names containing: " : L"Program to start: ");
        // The end of a long line is where the typing goes on.
        const int room = std::max(1, v.width - t.size() - 1);
        t.add(in.line + std::max(0, in.length - room));
        put(v, 0, y, line, kPrompt, v.width);
        return std::min(t.size(), v.width - 1);
    }
    if (s.message.text[0] && GetTickCount64() < s.message.until) {
        t.add(s.message.text);
        put(v, 0, y, line, s.message.attr, v.width);
        return -1;
    }
    if (v.filter[0])
        t.add(L"Showing ")
            .num((u64)v.shown)
            .add(L" of ")
            .num((u64)std::max(0, s.ps.count - (s.ps.whole ? 1 : 0)))
            .add(L": names containing \"")
            .add(v.filter)
            .add(L"\" (Esc clears) ");
    if (s.ps.missing) t.add(L"Low memory: ").num((u64)s.ps.missing).add(L" more not shown.");
    if (t.size() > 1) put(v, 0, y, line, kWarm, v.width);
    return -1;
}

void render(State& s) {
    View& v = s.view;
    v.drawn = false;
    if (!fitScreen(v)) return;
    for (int i = 0; i < v.width * v.height; ++i) {
        v.cells.at[i].Char.UnicodeChar = L' ';
        v.cells.at[i].Attributes = kNormal;
    }
    drawTitle(s);
    const int cursor = drawPrompt(s, drawList(s));
    put(v, 0, v.height - 1,
        v.width >= 108 ? L" Up/Down select   K end   T end tree   S suspend   F filter   C M P N sort, Shift reverses  "
                         L" R run   Q quit"
        : v.width >= 74 ? L" K end  T end tree  S suspend  F filter  C M P N sort  R run  Q quit"
                        : L" Q quit R run K T S F",
        kTitle, v.width);

    SMALL_RECT region{v.left, v.top, (SHORT)(v.left + v.width - 1), (SHORT)(v.top + v.height - 1)};
    v.drawn = WriteConsoleOutputW(v.out, v.cells.at, COORD{(SHORT)v.width, (SHORT)v.height}, COORD{0, 0}, &region) != 0;
    CONSOLE_CURSOR_INFO ci{25, cursor >= 0 ? TRUE : FALSE};
    SetConsoleCursorInfo(v.out, &ci);
    if (cursor >= 0) SetConsoleCursorPosition(v.out, COORD{(SHORT)(v.left + cursor), (SHORT)(v.top + v.height - 2)});
}

// ================================================================ input
void move(State& s, int delta) {
    View& v = s.view;
    if (!v.shown) return;
    v.selected = std::clamp(v.selected + delta, 0, v.shown - 1);
    v.selectedPid = s.ps.rows.at[s.ps.order.at[v.selected]].pid;
    v.reveal = true;
}

void startTyping(State& s, Mode mode, const wchar_t* text) {
    s.input.mode = mode;
    s.input.tooLong = false;
    Text t(s.input.line);
    s.input.length = t.add(text).size();
}

// A key while a question is asked. Only an answer is one: a key that is held down, or Shift on its own,
// says neither yes nor no.
void onAnswer(State& s, WORD vk) {
    if (vk == 'Y' && s.view.drawn) {
        s.input.mode = Mode::List;
        carryOut(s);
    } else if (vk == 'N' || vk == VK_ESCAPE) {
        s.input.mode = Mode::List;
        say(s, kNormal).add(L"Nothing was done.");
    }
}

void onTyping(State& s, const KEY_EVENT_RECORD& k, bool control, bool alt) {
    Input& in = s.input;
    const wchar_t ch = k.uChar.UnicodeChar;
    const Mode mode = in.mode;
    if (k.wVirtualKeyCode == VK_ESCAPE) {
        in.mode = Mode::List;
    } else if (k.wVirtualKeyCode == VK_RETURN) {
        in.mode = Mode::List;
        if (mode == Mode::Filter) {
            Text(s.view.filter).add(in.line);
            arrange(s);
            s.view.reveal = true;
        } else if (in.tooLong) {
            say(s, kHot).add(L"Too long: ").num(kInputChars - 1).add(L" characters at most.");
        } else {
            runCommand(s);
        }
    } else if (k.wVirtualKeyCode == VK_BACK) {
        if (in.length) in.line[--in.length] = 0;
    } else if (ch >= L' ' && control == alt) {   // (the two together are AltGr, which types characters)
        const int most = mode == Mode::Run ? kInputChars - 1 : (int)_countof(s.view.filter) - 1;
        if (in.length < most) {
            in.line[in.length++] = ch;
            in.line[in.length] = 0;
        } else {
            in.tooLong = true;
        }
    }
}

// `shift`: held with the key. For the keys that sort it turns the order round.
void onCommand(State& s, WORD vk, bool shift) {
    const int page = std::max(1, s.view.height - kMinHeight);
    // A new order is read from its top: the first row is selected and shown.
    const auto sortBy = [&s, shift](Sort how) {
        s.view.sort = how;
        s.view.reversed = shift;
        s.view.selected = 0;
        s.view.selectedPid = 0;
        arrange(s);
        s.view.reveal = true;
    };
    switch (vk) {
        case VK_UP: move(s, -1); break;
        case VK_DOWN: move(s, 1); break;
        case VK_PRIOR: move(s, -page); break;
        case VK_NEXT: move(s, page); break;
        case VK_HOME: move(s, -kMaxRows); break;
        case VK_END: move(s, kMaxRows); break;
        // (What does something to a process only counts while the user can see to which.)
        case 'K':
        case VK_DELETE:
            if (s.view.drawn) ask(s, Action::End);
            break;
        case 'T':
            if (s.view.drawn) ask(s, Action::EndTree);
            break;
        case 'S':
            if (s.view.drawn) ask(s, Action::Suspend);
            break;
        case 'C': sortBy(Sort::Cpu); break;
        case 'M': sortBy(Sort::Memory); break;
        case 'P': sortBy(Sort::Pid); break;
        case 'N': sortBy(Sort::Name); break;
        case 'F':
        case VK_OEM_2: startTyping(s, Mode::Filter, s.view.filter); break;
        case 'R': startTyping(s, Mode::Run, L""); break;
        case VK_ESCAPE:
            if (s.view.filter[0]) {
                s.view.filter[0] = 0;
                arrange(s);
                s.view.reveal = true;
            } else {
                s.quit = true;
            }
            break;
        case 'Q': s.quit = true; break;
        default: break;
    }
}

void onKey(State& s, const KEY_EVENT_RECORD& k) {
    if (!k.bKeyDown) return;
    const bool control = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    const bool alt = (k.dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) != 0;
    if (control && !alt && k.wVirtualKeyCode == 'C') {   // "get me out", as everywhere, whatever is going on
        s.quit = true;
        return;
    }
    if (s.input.mode == Mode::Filter || s.input.mode == Mode::Run) {
        onTyping(s, k, control, alt);
        return;
    }
    if (control || alt) return;   // Ctrl+S, Alt+K: meant for somebody else
    if (s.input.mode == Mode::Question)
        onAnswer(s, k.wVirtualKeyCode);
    else
        onCommand(s, k.wVirtualKeyCode, (k.dwControlKeyState & SHIFT_PRESSED) != 0);
}

// ================================================================ the console it runs in
// Takes over a console, and gives it back as it was found when it goes out of scope.
class Session {
public:
    // Returns kRescueQuit when all is well, otherwise what to return to the caller.
    int open(bool allocate) {
        made_ = allocate && AllocConsole();   // (it fails when there is one already: then that one will do)
        in_ = openConsole(L"CONIN$");
        screen_ = openConsole(L"CONOUT$");
        if (!in_ || !screen_) return refuse();
        // A console that belongs to somebody keeps its contents: this draws on a screen of its own.
        if (!made_)
            own_ = checked(CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                     nullptr, CONSOLE_TEXTMODE_BUFFER, nullptr));
        if (own_ && !SetConsoleActiveScreenBuffer(own_)) {
            CloseHandle(own_);
            own_ = nullptr;
        }
        // Stay responsive whatever else is busy, the way a task manager must.
        priorityClass_ = GetPriorityClass(GetCurrentProcess());
        threadPriority_ = GetThreadPriority(GetCurrentThread());
        SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        // Keys as events; no selection mode that would freeze the display.
        modeKnown_ = GetConsoleMode(in_, &mode_) != 0;
        SetConsoleMode(in_, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
        cursorKnown_ = GetConsoleCursorInfo(out(), &cursor_) != 0;
        handler_ = SetConsoleCtrlHandler(onConsoleEvent, TRUE) != 0;
        SetLastError(ERROR_SUCCESS);
        // (it may be empty)
        titleKnown_ = GetConsoleTitleW(title_, _countof(title_)) || GetLastError() == ERROR_SUCCESS;
        SetConsoleTitleW(L"Task Warden rescue console");
        return kRescueQuit;
    }
    ~Session() {
        if (handler_) SetConsoleCtrlHandler(onConsoleEvent, FALSE);
        if (titleKnown_) SetConsoleTitleW(title_);
        if (modeKnown_) SetConsoleMode(in_, mode_);
        if (cursorKnown_) SetConsoleCursorInfo(out(), &cursor_);
        if (own_) {
            SetConsoleActiveScreenBuffer(screen_);
            CloseHandle(own_);
        } else if (screen_ && drewOnIt) {   // our last picture stays: whatever comes next starts below it
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (GetConsoleScreenBufferInfo(screen_, &info))
                SetConsoleCursorPosition(screen_, COORD{info.srWindow.Left, info.srWindow.Bottom});
            write(L"\r\n");
        }
        if (threadPriority_ != THREAD_PRIORITY_ERROR_RETURN) SetThreadPriority(GetCurrentThread(), threadPriority_);
        if (priorityClass_) SetPriorityClass(GetCurrentProcess(), priorityClass_);
        if (in_) CloseHandle(in_);
        if (screen_) CloseHandle(screen_);
        if (made_) FreeConsole();
    }
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    HANDLE in() const { return in_; }
    HANDLE out() const { return own_ ? own_ : screen_; }
    bool borrowed() const { return !made_; }
    bool drewOnIt = false;

private:
    static HANDLE checked(HANDLE h) { return h == INVALID_HANDLE_VALUE ? nullptr : h; }
    static HANDLE openConsole(const wchar_t* name) {
        return checked(CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, 0, nullptr));
    }
    void write(const wchar_t* text) {
        DWORD written = 0;
        WriteConsoleW(screen_, text, (DWORD)length(text), &written, nullptr);
    }
    // There is no console to work in. Says so wherever that is still possible.
    int refuse() {
        if (screen_) {
            write(L"\r\nTask Warden's rescue console cannot read the keyboard of this window.\r\n");
            if (made_) Sleep(kFailureShownMs);   // the window goes with this program: time to read it
            return kRescueNoAccess;
        }
        static constexpr char kNone[] = "Task Warden's rescue console found no console window to work in.\r\n";
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        DWORD written = 0;
        if (err && err != INVALID_HANDLE_VALUE) WriteFile(err, kNone, sizeof(kNone) - 1, &written, nullptr);
        return made_ || in_ ? kRescueNoAccess : kRescueNoConsole;
    }

    bool made_ = false;   // the console window is ours
    HANDLE in_ = nullptr, screen_ = nullptr;
    HANDLE own_ = nullptr;   // a second screen in somebody else's console
    DWORD priorityClass_ = 0;
    int threadPriority_ = THREAD_PRIORITY_ERROR_RETURN;
    DWORD mode_ = 0;
    CONSOLE_CURSOR_INFO cursor_{};
    wchar_t title_[256]{};
    bool modeKnown_ = false, cursorKnown_ = false, titleKnown_ = false, handler_ = false;
};

}   // namespace

// ================================================================ entry points
void lendRescueConsole(void* block, size_t bytes) {
    g_lentBytes.store(block ? (int)std::min<size_t>(bytes, (size_t)kMaxList) : 0);
    g_lent.store(static_cast<BYTE*>(block));
}

int rescueEnd(unsigned pid, bool tree, bool dryRun, wchar_t* message, int cap) {
    static_assert(kMessageChars <= 200 + 1);   // as promised in the header
    Text m(message, std::min(cap, kMessageChars));
    const OnlyOne only;
    if (!only) {
        m.add(L"Another request is still running.");
        return kRescueNoList;
    }
    State s;
    if (!refreshList(s.ps)) {
        m.add(L"The process list could not be read.");
        return kRescueNoList;
    }
    Row r;
    if (!find(s.ps, pid, r)) {
        m.add(L"There is no process ").num(pid).add(L".");
        return kRescueNoProcess;
    }
    learnOwn(s, true);
    if (pid == s.own.self) {
        m.add(L"That is this program itself: left alone.");
        return kRescueVital;
    }
    switch (isVital(s, r)) {
        case Vital::Yes: m.add(r.name).add(L" is critical to Windows: left alone."); return kRescueVital;
        case Vital::Unknown:
            addTarget(m, r.name, r.pid).add(L" is left alone: Windows may need it. An administrator console can tell.");
            return kRescueUnsure;
        case Vital::No: break;
    }
    const Target t = targetOf(r);
    if (dryRun) {
        EndResult would;
        g_tree[0] = Victim{t.pid, t.created, nullptr, 0, false};
        const int n = tree ? addChildren(s, 1, false, would) : 1;
        addTarget(m.add(L"Would end "), t.name, t.pid);
        if (tree) m.add(L" and ").num((u64)(n - 1)).add(L" child process(es)");
        m.add(L".");
        return kRescueEnded;
    }
    const EndResult result = endTarget(s, t, tree);
    describe(m, t, result);
    return result.gone ? kRescueNoProcess : result.complete() ? kRescueEnded : kRescueRefused;
}

int runRescueConsole(const wchar_t* reason, bool allocate) {
    const OnlyOne only;
    if (!only) return kRescueNoAccess;
    g_stopRequested.store(false);
    Session console;
    if (const int code = console.open(allocate); code != kRescueQuit) return code;
    console.drewOnIt = true;
    State s;
    s.view.reason = reason;
    s.view.in = console.in();
    s.view.out = console.out();

    sample(s.ps);
    learnOwn(s, console.borrowed());
    Sleep(kFirstIntervalMs);
    sample(s.ps);
    arrange(s);
    render(s);
    ULONGLONG lastSample = GetTickCount64();
    while (!s.quit && !g_stopRequested.load()) {
        const ULONGLONG passed = GetTickCount64() - lastSample;
        const DWORD got = WaitForSingleObject(s.view.in, passed >= kSampleMs ? 0 : (DWORD)(kSampleMs - passed));
        if (got == WAIT_FAILED) break;   // the console is gone
        if (got == WAIT_OBJECT_0) {
            INPUT_RECORD events[32];
            DWORD n = 0;
            if (!ReadConsoleInputW(s.view.in, events, _countof(events), &n)) break;
            for (DWORD i = 0; i < n && !s.quit && !s.input.justAsked; ++i)
                if (events[i].EventType == KEY_EVENT) onKey(s, events[i].Event.KeyEvent);
            render(s);
            if (s.input.justAsked) {
                // What was typed before the question could be read is not an answer to it.
                s.input.justAsked = false;
                FlushConsoleInputBuffer(s.view.in);
                if (!s.view.drawn) s.input.mode = Mode::List;
            }
        }
        if (GetTickCount64() - lastSample >= kSampleMs) {
            lastSample = GetTickCount64();
            sample(s.ps);
            arrange(s);
            render(s);
        }
    }
    return kRescueQuit;
}

}   // namespace tw
