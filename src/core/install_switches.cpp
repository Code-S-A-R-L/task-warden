#include "core/install_switches.h"

#include "core/bootcapture.h"

namespace tw {

namespace {

// Uninstalling leaves nothing of ours registered with Windows: the capture from boot goes too.
std::wstring uninstallAll(bool machineOnly, std::vector<std::wstring>& log) {
    // (Without the rights for it, the copy that has them does it.)
    std::wstring captureLeft;
    if ((machineOnly || thisMachine().mayChange()) && bootCaptureState().on) captureLeft = setBootCapture(false, log);
    const std::wstring error = machineOnly ? uninstallMachine(log) : uninstallFromHere(log);
    if (captureLeft.empty()) return error;
    const std::wstring also =
        L"Windows goes on recording process starts from boot, which could not be switched off: " + captureLeft;
    return error.empty() ? L"Task Warden is uninstalled, but " + also : error + L"  " + also;
}

}   // namespace

std::wstring runMachineCommand(const MachineCommand& command, std::vector<std::wstring>& log) {
    const TaskMgrChoice choice = command.taskmgr.value_or(TaskMgrChoice::Keep);
    if (command.bootCapture) return setBootCaptureFromHere(*command.bootCapture, log);
    if (command.install) return command.machineOnly ? installMachine(choice, log) : installFromHere(choice, log);
    if (command.uninstall) return uninstallAll(command.machineOnly, log);
    if (!command.taskmgrOnly) return L"There is nothing to do.";
    if (choice == TaskMgrChoice::Keep) {
        log.push_back(L"Ctrl+Shift+Esc was left as it is");
        return {};
    }
    const bool on = choice == TaskMgrChoice::On;
    return command.machineOnly ? setTaskManagerReplaced(on) : setTaskManagerFromHere(on, log);
}

}   // namespace tw
