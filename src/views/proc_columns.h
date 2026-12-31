// The columns of the process list. Each is described once, in one table: its heading, the figure or
// text it takes from a process, how that adds up over several processes, and how it is written.
// Sorting, group totals and the cells themselves all read that description, so none of them can
// disagree with the others about what a column means.
#pragma once

#include "core/process.h"
#include "ui/base.h"

namespace app {

using tw::i32;
using tw::u32;
using tw::u64;
using tw::u8;

struct FileFacts;

// These numbers are a file format: the settings file keeps the width, visibility and order of the
// columns, and the one sorted by, under them. A new column gets the next free number; a number is
// never given to another column.
enum class ProcCol : int {
    Name = 1,
    Pid = 2,
    Status = 3,
    User = 4,
    Session = 5,
    Cpu = 6,
    CpuGraph = 7,
    CpuTime = 8,
    Kernel = 9,
    Mem = 10,
    MemGraph = 11,
    WorkingSet = 12,
    PeakWs = 13,
    Commit = 14,
    PeakCommit = 15,
    Virtual = 16,
    PagedPool = 17,
    NonPagedPool = 18,
    PageFaults = 19,
    HardFaults = 20,
    IoTotal = 21,
    IoRead = 22,
    IoWrite = 23,
    IoOther = 24,
    IoReadBytes = 25,
    IoWriteBytes = 26,
    DiskRead = 27,
    DiskWrite = 28,
    NetSend = 29,
    NetRecv = 30,
    Gpu = 31,
    GpuMem = 32,
    GpuShared = 33,
    Threads = 34,
    Handles = 35,
    Gdi = 36,
    UserObj = 37,
    Priority = 38,
    BasePri = 39,
    Description = 40,
    Company = 41,
    Version = 42,
    CmdLine = 43,
    Path = 44,
    Title = 45,
    Kind = 46,
    Arch = 47,
    Integrity = 48,
    Elevated = 49,
    Protection = 50,
    Package = 51,
    Services = 52,
    Parent = 53,
    StartTime = 54,
    RunTime = 55,
    Signer = 56,
};
constexpr int columnId(ProcCol c) {
    return static_cast<int>(c);
}   // as the table widget and the settings know it

// A process in the list: one that is running, one that has only just appeared, or one that has gone
// and is still shown for a moment.
enum class ItemState : u8 { Running, New, Exited };
struct ListedProcess {
    const tw::ProcRow* row = nullptr;
    ItemState state = ItemState::Running;
    bool gone() const { return state == ItemState::Exited; }
    // Something can be done to it: it is running, and it is a process and not a line of the kernel's accounts.
    bool actionable() const { return !gone() && !(row->flags & tw::PF_Pseudo); }
};

// What the Status column says, in the order it sorts by. One of these at a time: the last that applies.
enum class ProcStatus : u8 { None, New, Efficiency, Suspended, NotResponding, Exited };
ProcStatus statusOf(const ListedProcess& p);

// Sums over several processes: group rows, section rows and collapsed parents in the tree show them.
// The fields are named after those of ProcRow they add up.
struct ProcAgg {
    int count = 0;
    float cpu = 0, cpuKernel = 0, gpu = 0;
    u64 privateWs = 0, workingSet = 0, commit = 0, gpuDedicated = 0;
    float ioRead = 0, ioWrite = 0, ioOther = 0;
    float netSend = 0, netRecv = 0, diskRead = 0, diskWrite = 0;
    u32 threads = 0, handles = 0, gdiObjects = 0, userObjects = 0;
    u64 cpuTime = 0;
    void add(const tw::ProcRow& r);
    void add(const ProcAgg& o);
};

// How a figure is written.
enum class Show : u8 {
    Text,           // the column is text
    Plain,          // a whole number that is a name rather than an amount: 1234
    Count,          // 12,345
    CountOrBlank,   // ... nothing when it is zero
    PerSecond,      // a count per second
    Percent,
    Bytes,
    BytesOrBlank,   // ... nothing when it is zero
    Rate,           // bytes per second
    TracedRate,     // ... known only while kernel tracing runs
    CpuTime,        // 1:02:03.45, from units of 100 ns
    Graph,          // drawn, not written
};
// Which scale the wash behind a figure follows (see the functions below).
enum class Heat : u8 { None, Cpu, Gpu, Memory, Rate };

struct ProcColumn {
    ProcCol id;
    const wchar_t* title;
    float width;
    ui::Align align;
    bool shown;                // on a fresh installation
    const wchar_t* category;   // where the column chooser lists it
    bool descendingFirst;      // the first click on the heading puts the largest on top
    const wchar_t* tip;
    Show show;
    Heat heat;
    // The figure of one process. Sorting goes by it; it is what the cell shows unless there is `text`.
    double (*number)(const ListedProcess& p);
    // The same figure summed over several processes. Null: it does not add up.
    double (*sum)(const ProcAgg& g);
    // The text of one process. Sorting goes by it when there is no `number`.
    std::wstring_view (*text)(const tw::ProcRow& p, const FileFacts& file);
    bool fromFile;   // `text` needs to know the program file: `file` is empty otherwise
};
const std::vector<ProcColumn>& procColumns();   // in the order they are listed in
const ProcColumn* procColumn(int id);           // null: no such column

// ---------------------------------------------------------------- heat: 0 (no wash) to 1
constexpr float kNoticeablePct = 0.05f;   // a percentage below this is shown as "< 0.1%"
float cpuHeat(float pct);
float gpuHeat(float pct);
float threadHeat(float pct);   // one thread of a process: full at half of cpuHeat
float memoryHeat(u64 bytes, u64 totalRam);
float rateHeat(double bytesPerSec);

// What the signature column says about a file, apart from the signer's name.
const wchar_t* signatureText(const FileFacts& file);

}   // namespace app
