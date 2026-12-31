// What the tabs of the details pane show: their columns, and the rows made for one process. No
// widgets here: the readers run on a worker thread and return values, and the rows of the two tabs
// that come out of the sample are made from the sample.
#pragma once

#include "core/procdetail.h"
#include "core/process.h"
#include "views/grid.h"
#include "views/program_files.h"

namespace app {

// The settings file remembers the tab by its name, and each tab's columns under that name.
enum class DetailTab : int { Overview, Threads, Modules, Handles, Network, Environment, Security, Windows, Count };
constexpr int kDetailTabs = static_cast<int>(DetailTab::Count);

struct DetailTabInfo {
    const wchar_t* name;
    // Live tabs follow every sample while they are showing. The others are read once for a process
    // and again on request: reading them takes long, and what they show changes slowly or not at all.
    bool live;
};
const DetailTabInfo& detailTabInfo(DetailTab tab);

// Column ids of the lists. The settings file keeps widths and sort order under these numbers: a new
// column gets the next free one, and none is ever given to another column.
enum class OverviewCol : int { Property = 0, Value = 1 };
enum class ThreadCol : int {
    Tid = 0,
    Cpu = 1,
    State = 2,
    WaitReason = 3,
    Priority = 4,
    StartAddress = 5,
    Switches = 6,
    CpuTime = 7,
    Started = 8
};
enum class ModuleCol : int { Name = 0, Base = 1, Size = 2, Description = 3, Company = 4, Version = 5, Path = 6 };
enum class HandleCol : int { Type = 0, Name = 1, Handle = 2, Access = 3 };
enum class SocketCol : int {
    Protocol = 0,
    LocalAddress = 1,
    LocalPort = 2,
    RemoteAddress = 3,
    RemotePort = 4,
    State = 5
};
enum class VariableCol : int { Name = 0, Value = 1 };
enum class SecurityCol : int { Category = 0, Name = 1, Value = 2 };
enum class WindowCol : int { Title = 0, Class = 1, Handle = 2, State = 3, Thread = 4, Size = 5 };

// Gives a tab's list its columns and its first sort order.
void setUpColumns(DetailTab tab, Grid& list);

// ---------------------------------------------------------------- from the sample
// The one row that stands for another process, the parent, has that process's id in GridRow::data;
// it is 0 in all others, and when the parent has gone.
std::vector<GridRow> overviewRows(const tw::ProcRow& p, const tw::Snapshot& s, const FileFacts& file);
// GridRow::data is the thread id.
std::vector<GridRow> threadRows(const std::vector<tw::ThreadRow>& threads, const std::vector<tw::ModuleInfo>& modules);

// ---------------------------------------------------------------- read on a worker
struct TabContent {
    std::vector<GridRow> rows;
    std::wstring error;        // why there is nothing, or not everything
    bool denied = false;       // ... because it takes more rights than this program has
    std::wstring incomplete;   // what is missing from a list that was read
    // What the rows stand for; GridRow::data is the index into it.
    std::vector<tw::ModuleInfo> modules;   // Modules
    std::vector<tw::HandleInfo> handles;   // Handles
    std::vector<HWND> windows;             // Windows
};
// Reads one of the other tabs for the process `target` names and no other. `stop` is asked from
// time to time; what is returned after it said yes is of no use.
TabContent readTab(DetailTab tab, const tw::ProcRef& target, const std::function<bool()>& stop);

}   // namespace app
