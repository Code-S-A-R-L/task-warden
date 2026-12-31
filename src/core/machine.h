// The computer this copy works on, as far as something is registered with Windows or installed there:
// where the registry and the folders for that are, and who may change them. The installer
// (core/install.h), the start-up entries (core/startup.h) and the capture from boot
// (core/bootcapture.h) name every key and folder they touch through here.
#pragma once

#include "core/common.h"
#include "core/machine_elevation.h"   // the elevated copy that makes changes this one has no rights to
#include "core/machine_registry.h"    // reading and writing a key named by RegPath

namespace tw {

class BootSessions;   // core/bootcapture_sessions.h

// What is written here is this computer. A test works on one of its own, which overrides what has to be
// different: it needs no rights, and nothing real is read or changed (core/seams.h).
class Machine {
public:
    // Why this program changes nothing that is installed or registered with Windows; empty: it may.
    virtual std::wstring refusal() const { return {}; }
    // Has this process the rights for what concerns the whole machine? If not, a copy that has them is
    // started for it (core/machine_elevation.h) ...
    virtual bool mayChange() const { return isElevated(); }
    // ... unless there is something here: why Windows is not to be asked for such rights.
    virtual std::wstring rightsRefusal() const { return {}; }

    // ---- the registry
    virtual RegPath machineKey(std::wstring_view sub) const;   // HKLM\<sub> (64-bit view)
    virtual RegPath userKey(std::wstring_view sub) const;      // HKCU\<sub>

    // ---- the installation
    // What the two program files are called.
    virtual const wchar_t* guiProgram() const { return product::kGuiExe; }
    virtual const wchar_t* cliProgram() const { return product::kCliExe; }
    virtual std::wstring programFiles() const;   // the folder that programs are installed in
    // The part of the Start menu that everybody on the computer sees. Empty: Windows does not say where it is.
    virtual std::wstring startMenu() const;

    // ---- the process history
    // Copies with administrator rights keep a history of their own, where only such copies write.
    virtual bool historiesApart() const { return true; }
    // Where that is: C:\ProgramData. Empty: Windows does not say, or there is none.
    virtual std::wstring sharedData() const;

    // ---- what starts by itself
    // The entries of this process's own user are the ones that count, whoever the desktop belongs to.
    virtual bool ownUserOnly() const { return false; }
    // A Startup folder, of everybody or of the user. Nothing: where Windows says it is.
    virtual std::optional<std::wstring> startupFolder(bool /*everybody*/) const { return std::nullopt; }
    // The folder of the Task Scheduler that is looked through. Outside it nothing is seen or changed.
    virtual std::wstring taskFolder() const { return L"\\"; }

    // ---- the capture from boot
    virtual BootSessions* bootSessions() const { return nullptr; }   // null: those of Windows

protected:
    ~Machine() = default;
};
// The one all of this program works on.
const Machine& thisMachine();

namespace reg {
RegPath machineKey(std::wstring_view sub);   // thisMachine().machineKey(sub)
RegPath userKey(std::wstring_view sub);      // thisMachine().userKey(sub)
}   // namespace reg

}   // namespace tw
