// What the program's installing switches ask for, carried out without a window: the one place that knows
// which step belongs to which switch, whichever program has read the command line.
#pragma once

#include "core/install.h"

namespace tw {

struct MachineCommand {
    bool install = false;       // --install
    bool uninstall = false;     // --uninstall
    bool taskmgrOnly = false;   // --taskmgr-only: nothing but who answers Ctrl+Shift+Esc
    // --machine-only: this is the copy with administrator rights, doing the machine part for
    // another one
    bool machineOnly = false;
    std::optional<TaskMgrChoice> taskmgr;   // --taskmgr on | off | keep (what is not said is kept)
    std::optional<bool> bootCapture;        // --boot-capture on | off
    bool asked() const { return install || uninstall || taskmgrOnly || bootCapture; }
};

// Does the one thing that was asked for (with several at once, the first of: capture from boot, install,
// uninstall, Ctrl+Shift+Esc). Appends what it did to `log` and returns an error message, or nothing. Windows
// may ask for administrator rights on the way, and this waits for the answer.
std::wstring runMachineCommand(const MachineCommand& command, std::vector<std::wstring>& log);

}   // namespace tw
