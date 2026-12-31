#include "views/proc_columns.h"

#include <cmath>

#include "views/proc_info.h"
#include "views/program_files.h"

namespace app {

using namespace tw;
using ui::Align;

ProcStatus statusOf(const ListedProcess& p) {
    if (p.gone()) return ProcStatus::Exited;
    const u32 flags = p.row->flags;
    if (flags & PF_NotResponding) return ProcStatus::NotResponding;
    if (flags & PF_Suspended) return ProcStatus::Suspended;
    if (flags & PF_Efficiency) return ProcStatus::Efficiency;
    return p.state == ItemState::New ? ProcStatus::New : ProcStatus::None;
}

// ================================================================ ProcAgg
void ProcAgg::add(const ProcRow& r) {
    ++count;
    cpu += r.cpu;
    cpuKernel += r.cpuKernel;
    gpu += r.gpu;
    privateWs += r.privateWs;
    workingSet += r.workingSet;
    commit += r.commit;
    gpuDedicated += r.gpuDedicated;
    ioRead += r.ioReadRate;
    ioWrite += r.ioWriteRate;
    ioOther += r.ioOtherRate;
    netSend += r.netSendRate;
    netRecv += r.netRecvRate;
    diskRead += r.diskReadRate;
    diskWrite += r.diskWriteRate;
    threads += r.threads;
    handles += r.handles;
    gdiObjects += r.gdiObjects;
    userObjects += r.userObjects;
    cpuTime += r.cpuTime();
}

void ProcAgg::add(const ProcAgg& o) {
    count += o.count;
    cpu += o.cpu;
    cpuKernel += o.cpuKernel;
    gpu += o.gpu;
    privateWs += o.privateWs;
    workingSet += o.workingSet;
    commit += o.commit;
    gpuDedicated += o.gpuDedicated;
    ioRead += o.ioRead;
    ioWrite += o.ioWrite;
    ioOther += o.ioOther;
    netSend += o.netSend;
    netRecv += o.netRecv;
    diskRead += o.diskRead;
    diskWrite += o.diskWrite;
    threads += o.threads;
    handles += o.handles;
    gdiObjects += o.gdiObjects;
    userObjects += o.userObjects;
    cpuTime += o.cpuTime;
}

// ================================================================ heat
namespace {
// The wash starts at a strength that can just be seen and is full at `full` percent.
float percentHeat(float pct, float full) {
    return pct <= kNoticeablePct ? 0.f : std::clamp(0.14f + pct / full, 0.f, 1.f);
}
constexpr float kCpuFull = 40.f, kGpuFull = 50.f, kThreadFull = 20.f;
constexpr float kLeastWash = 0.12f;
constexpr double kMemoryStart = 0.002;   // of the computer's memory: less is not marked
constexpr double kMemorySlope = 6.0;     // full at about 15% of it
constexpr double kRateStart = 1024.0;    // bytes per second: less is not marked
constexpr double kRateDecades = 5.0;     // full a hundred thousand times above that
}   // namespace

float cpuHeat(float pct) {
    return percentHeat(pct, kCpuFull);
}
float gpuHeat(float pct) {
    return percentHeat(pct, kGpuFull);
}
float threadHeat(float pct) {
    return percentHeat(pct, kThreadFull);
}

float memoryHeat(u64 bytes, u64 totalRam) {
    const double share = totalRam ? (double)bytes / (double)totalRam : 0.0;
    return share < kMemoryStart ? 0.f : std::clamp(kLeastWash + (float)(share * kMemorySlope), 0.f, 1.f);
}

float rateHeat(double bytesPerSec) {
    if (!(bytesPerSec >= kRateStart)) return 0.f;
    return std::clamp(kLeastWash + (float)(std::log10(bytesPerSec / kRateStart) / kRateDecades), 0.f, 1.f);
}

// ================================================================ the table
const wchar_t* signatureText(const FileFacts& file) {
    switch (file.sign) {
        case SignState::Valid: return file.signer.c_str();
        case SignState::Unsigned: return L"Not signed";
        case SignState::Invalid: return file.signer.empty() ? L"Invalid signature" : L"Invalid: ";
        case SignState::Error: return L"Could not verify";
        default: return L"Verifying\u2026";
    }
}

namespace {

// Priority classes in the order of the priority they stand for (their values are not in it).
int priorityRank(u32 priorityClass) {
    switch (priorityClass) {
        case IDLE_PRIORITY_CLASS: return 1;
        case BELOW_NORMAL_PRIORITY_CLASS: return 2;
        case NORMAL_PRIORITY_CLASS: return 3;
        case ABOVE_NORMAL_PRIORITY_CLASS: return 4;
        case HIGH_PRIORITY_CLASS: return 5;
        case REALTIME_PRIORITY_CLASS: return 6;
        default: return 0;
    }
}

const wchar_t* elevatedText(const ProcRow& p) {
    return (p.flags & PF_NoAccess) ? L"" : (p.flags & PF_Elevated) ? L"Yes" : L"No";
}

// A table row for a column that is a figure, for one that is text, and for one that is both: the
// figure for sorting, the text for reading.
#define NUMBER(expr)                                                                                                   \
    [](const ListedProcess& it) -> double {                                                                            \
        const ProcRow& p = *it.row;                                                                                    \
        return (double)(expr);                                                                                         \
    }
#define SUM(expr)                                                                                                      \
    [](const ProcAgg& g) -> double {                                                                                   \
        return (double)(expr);                                                                                         \
    }
#define TEXT_OF(expr)                                                                                                  \
    [](const ProcRow& p, const FileFacts& file) -> std::wstring_view {                                                 \
        (void)p;                                                                                                       \
        (void)file;                                                                                                    \
        return expr;                                                                                                   \
    }

std::vector<ProcColumn> describeColumns() {
    using C = ProcCol;
    constexpr Align Left = Align::Left, Right = Align::Right;
    constexpr const wchar_t *kGeneral = L"General", *kCpu = L"CPU", *kMemory = L"Memory", *kIo = L"I/O", *kGpu = L"GPU",
                            *kObjects = L"Objects", *kImage = L"Image", *kSecurity = L"Security";
    return {
        {C::Name, L"Name", 236, Left, true, kGeneral, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.id->name), false},
        {C::Pid, L"PID", 62, Right, true, kGeneral, false, L"", Show::Plain, Heat::None, NUMBER(p.pid()), nullptr,
         nullptr, false},
        {C::Status, L"Status", 100, Left, true, kGeneral, false, L"", Show::Text, Heat::None,
         [](const ListedProcess& it) { return (double)statusOf(it); }, nullptr, nullptr, false},
        {C::User, L"User", 100, Left, true, kGeneral, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.id->user), false},
        {C::Cpu, L"CPU", 64, Right, true, kCpu, true,
         L"Share of total processor capacity used during the last interval", Show::Percent, Heat::Cpu, NUMBER(p.cpu),
         SUM(g.cpu), nullptr, false},
        {C::CpuGraph, L"CPU history", 84, Left, true, kCpu, true, L"CPU usage over the last minute", Show::Graph,
         Heat::None, NUMBER(p.cpu), SUM(g.cpu), nullptr, false},
        {C::Mem, L"Memory", 86, Right, true, kMemory, true,
         L"Private working set: physical memory used only by this process", Show::Bytes, Heat::Memory,
         NUMBER(p.privateWs), SUM(g.privateWs), nullptr, false},
        // (wide enough for "999.9 MB/s" in the heading)
        {C::IoTotal, L"I/O", 98, Right, true, kIo, true, L"Read + write transfer rate (files, network and devices)",
         Show::Rate, Heat::Rate, NUMBER(p.ioRate()), SUM(g.ioRead + g.ioWrite), nullptr, false},
        {C::Gpu, L"GPU", 58, Right, true, kGpu, true, L"Utilisation of the busiest GPU engine", Show::Percent,
         Heat::Gpu, NUMBER(p.gpu), SUM(std::min(100.f, g.gpu)), nullptr, false},
        {C::Threads, L"Threads", 66, Right, true, kObjects, true, L"", Show::Count, Heat::None, NUMBER(p.threads),
         SUM(g.threads), nullptr, false},
        {C::Handles, L"Handles", 70, Right, true, kObjects, true, L"", Show::Count, Heat::None, NUMBER(p.handles),
         SUM(g.handles), nullptr, false},
        {C::Description, L"Description", 184, Left, true, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(file.description), true},
        // --- hidden by default
        {C::Session, L"Session", 62, Right, false, kGeneral, false, L"", Show::Plain, Heat::None, NUMBER(p.id->session),
         nullptr, nullptr, false},
        {C::Kind, L"Type", 130, Left, false, kGeneral, false, L"", Show::Text, Heat::None, NUMBER((int)p.kind), nullptr,
         TEXT_OF(kindName(p.kind)), false},
        {C::Parent, L"Parent PID", 80, Right, false, kGeneral, false, L"", Show::Plain, Heat::None, NUMBER(p.id->ppid),
         nullptr, nullptr, false},
        {C::StartTime, L"Start time", 140, Left, false, kGeneral, true, L"", Show::Text, Heat::None, nullptr, nullptr,
         nullptr, false},
        {C::RunTime, L"Running for", 96, Right, false, kGeneral, true, L"", Show::Text, Heat::None, nullptr, nullptr,
         nullptr, false},
        {C::Title, L"Window title", 220, Left, false, kGeneral, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.windowTitle ? std::wstring_view(*p.windowTitle) : L""), false},
        {C::Services, L"Services", 200, Left, false, kGeneral, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.services && !p.services->empty() ? std::wstring_view(p.services->front()) : L""), false},
        {C::CmdLine, L"Command line", 360, Left, false, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.id->commandLine), false},
        {C::Path, L"Image path", 320, Left, false, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.id->path), false},
        {C::Company, L"Company", 160, Left, false, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(file.company), true},
        {C::Version, L"Version", 110, Left, false, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(file.version), true},
        {C::Signer, L"Verified signer", 180, Left, false, kImage, false,
         L"Authenticode signature of the image (enable verification in Settings)", Show::Text, Heat::None, nullptr,
         nullptr, TEXT_OF(signatureText(file)), true},
        {C::Package, L"Package", 240, Left, false, kImage, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(p.id->packageFullName), false},
        {C::Arch, L"Architecture", 86, Left, false, kSecurity, false, L"", Show::Text, Heat::None,
         NUMBER((int)p.id->arch), nullptr, TEXT_OF(archName(p.id->arch)), false},
        {C::Integrity, L"Integrity", 84, Left, false, kSecurity, false, L"", Show::Text, Heat::None,
         NUMBER((int)p.id->integrity), nullptr, TEXT_OF(integrityName(p.id->integrity)), false},
        {C::Elevated, L"Elevated", 74, Left, false, kSecurity, false, L"", Show::Text, Heat::None, nullptr, nullptr,
         TEXT_OF(elevatedText(p)), false},
        {C::Protection, L"Protection", 120, Left, false, kSecurity, false, L"", Show::Text, Heat::None, nullptr,
         nullptr, TEXT_OF(p.id->protection), false},
        {C::CpuTime, L"CPU time", 96, Right, false, kCpu, true, L"", Show::CpuTime, Heat::None, NUMBER(p.cpuTime()),
         SUM(g.cpuTime), nullptr, false},
        {C::Kernel, L"Kernel", 66, Right, false, kCpu, true, L"Kernel-mode share of CPU usage", Show::Percent,
         Heat::None, NUMBER(p.cpuKernel), SUM(g.cpuKernel), nullptr, false},
        {C::Priority, L"Priority", 96, Left, false, kCpu, false, L"", Show::Text, Heat::None,
         NUMBER(priorityRank(p.priorityClass)), nullptr, TEXT_OF(priorityClassName(p.priorityClass)), false},
        {C::BasePri, L"Base priority", 90, Right, false, kCpu, true, L"", Show::Plain, Heat::None,
         NUMBER(p.basePriority), nullptr, nullptr, false},
        {C::MemGraph, L"Memory history", 92, Left, false, kMemory, true, L"", Show::Graph, Heat::None,
         NUMBER(p.privateWs), SUM(g.privateWs), nullptr, false},
        {C::WorkingSet, L"Working set", 96, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.workingSet), SUM(g.workingSet), nullptr, false},
        {C::PeakWs, L"Peak working set", 110, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.peakWorkingSet), nullptr, nullptr, false},
        {C::Commit, L"Commit size", 96, Right, false, kMemory, true,
         L"Private bytes: committed memory that cannot be shared", Show::Bytes, Heat::None, NUMBER(p.commit),
         SUM(g.commit), nullptr, false},
        {C::PeakCommit, L"Peak commit", 96, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.peakCommit), nullptr, nullptr, false},
        {C::Virtual, L"Virtual size", 96, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.virtualSize), nullptr, nullptr, false},
        {C::PagedPool, L"Paged pool", 90, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.pagedPool), nullptr, nullptr, false},
        {C::NonPagedPool, L"NP pool", 84, Right, false, kMemory, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.nonPagedPool), nullptr, nullptr, false},
        {C::PageFaults, L"Page faults/s", 96, Right, false, kMemory, true, L"", Show::PerSecond, Heat::None,
         NUMBER(p.pageFaultsPerSec), nullptr, nullptr, false},
        {C::HardFaults, L"Hard faults/s", 96, Right, false, kMemory, true, L"", Show::PerSecond, Heat::None,
         NUMBER(p.hardFaultsPerSec), nullptr, nullptr, false},
        {C::IoRead, L"I/O read", 86, Right, false, kIo, true, L"", Show::Rate, Heat::Rate, NUMBER(p.ioReadRate),
         SUM(g.ioRead), nullptr, false},
        {C::IoWrite, L"I/O write", 86, Right, false, kIo, true, L"", Show::Rate, Heat::Rate, NUMBER(p.ioWriteRate),
         SUM(g.ioWrite), nullptr, false},
        {C::IoOther, L"I/O other", 86, Right, false, kIo, true, L"", Show::Rate, Heat::None, NUMBER(p.ioOtherRate),
         SUM(g.ioOther), nullptr, false},
        {C::IoReadBytes, L"Read bytes", 96, Right, false, kIo, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.ioReadBytes), nullptr, nullptr, false},
        {C::IoWriteBytes, L"Written bytes", 100, Right, false, kIo, true, L"", Show::Bytes, Heat::None,
         NUMBER(p.ioWriteBytes), nullptr, nullptr, false},
        {C::DiskRead, L"Disk read", 90, Right, false, kIo, true,
         L"Disk reads attributed by event tracing (requires administrator)", Show::TracedRate, Heat::Rate,
         NUMBER(p.diskReadRate), SUM(g.diskRead), nullptr, false},
        {C::DiskWrite, L"Disk write", 90, Right, false, kIo, true,
         L"Disk writes attributed by event tracing (requires administrator)", Show::TracedRate, Heat::Rate,
         NUMBER(p.diskWriteRate), SUM(g.diskWrite), nullptr, false},
        {C::NetSend, L"Net send", 90, Right, false, kIo, true,
         L"Network bytes sent, attributed by event tracing (requires administrator)", Show::TracedRate, Heat::Rate,
         NUMBER(p.netSendRate), SUM(g.netSend), nullptr, false},
        {C::NetRecv, L"Net receive", 90, Right, false, kIo, true,
         L"Network bytes received, attributed by event tracing (requires administrator)", Show::TracedRate, Heat::Rate,
         NUMBER(p.netRecvRate), SUM(g.netRecv), nullptr, false},
        {C::GpuMem, L"GPU memory", 96, Right, false, kGpu, true, L"Dedicated GPU memory", Show::BytesOrBlank,
         Heat::None, NUMBER(p.gpuDedicated), SUM(g.gpuDedicated), nullptr, false},
        {C::GpuShared, L"GPU shared", 96, Right, false, kGpu, true, L"", Show::BytesOrBlank, Heat::None,
         NUMBER(p.gpuShared), nullptr, nullptr, false},
        {C::Gdi, L"GDI objects", 90, Right, false, kObjects, true, L"", Show::CountOrBlank, Heat::None,
         NUMBER(p.gdiObjects), SUM(g.gdiObjects), nullptr, false},
        {C::UserObj, L"USER objects", 96, Right, false, kObjects, true, L"", Show::CountOrBlank, Heat::None,
         NUMBER(p.userObjects), SUM(g.userObjects), nullptr, false},
    };
}

#undef NUMBER
#undef SUM
#undef TEXT_OF

}   // namespace

const std::vector<ProcColumn>& procColumns() {
    static const std::vector<ProcColumn> columns = describeColumns();
    return columns;
}

const ProcColumn* procColumn(int id) {
    // Asked for every cell that is drawn: by number, not by searching.
    static const std::vector<const ProcColumn*> byId = [] {
        std::vector<const ProcColumn*> all;
        for (const ProcColumn& c : procColumns()) {
            const size_t at = (size_t)columnId(c.id);
            if (all.size() <= at) all.resize(at + 1);
            all[at] = &c;
        }
        return all;
    }();
    return id >= 0 && (size_t)id < byId.size() ? byId[(size_t)id] : nullptr;
}

}   // namespace app
