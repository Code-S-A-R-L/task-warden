// The command line of taskwarden.exe, as data. Reading it changes nothing anywhere: what a switch
// brings about is up to whoever acts on the result (see main.cpp).
//
// The command line is input like any other. Every switch is in one table that says whether it takes
// a value and whether a copy that is restarted gets it again; what a switch does not understand is
// reported, not guessed at. A switch that is in no table is not passed over: whoever wrote it wanted
// something of this program that it would not do, so it does nothing at all (Args::refusal).
#pragma once

#include <span>

#include "core/common.h"
#include "core/install_switches.h"
#include "core/resilience.h"

namespace app {

struct Args {
    // ---- what a person may ask of the window
    struct Window {
        bool newInstance = false;   // come up beside a copy that already runs
        bool hidden = false;        // in the notification area only
        bool noActivate = false;
        bool safeGraphics = false;
        bool resetSettings = false;
        bool summon = false;          // come to the front with force (always so when standing in for Task Manager)
        bool rescueScreen = false;    // open the rescue screen straight away
        bool rescueConsole = false;   // go straight to the rescue console
        std::wstring page, filter, mode;
        std::wstring select;                   // a process id or a program name
        std::wstring theme, scroll;            // for this run only
        std::optional<std::wstring> details;   // show the details pane, on the tab of this name ("": as it was)
    } window;

    // ---- changing what is installed or registered with Windows, without a window
    struct Machine : tw::MachineCommand {
        std::wstring reportPipe;   // where to say what was done (see tw::reportElevatedResult)
    } machine;

    // ---- what one copy of the program says to the next
    struct Internal {
        tw::RecoveryRung recover = tw::RecoveryRung::Everything;   // the rung of the recovery ladder this copy runs on
        tw::u32 afterPid = 0;         // start once that copy has gone (it asked this one to take over)
        bool rescueChild = false;     // this is the copy shown on the rescue screen
        std::wstring rescueId;        // ... of this opening of it
        std::wstring rescueParent;    // ... watched over by this process ("<id>:<creation time>")
        std::wstring returnDesktop;   // ... and this is the desktop to go back to
    } internal;

    bool standsIn = false;   // Windows started this copy in place of Task Manager
    // Why nothing is to be done at all, whatever else is here, in words for a person; empty: no reason.
    std::wstring refusal;
    std::wstring problem;        // the first thing that was not understood, likewise; the rest can be done
    std::wstring relaunchArgs;   // the part of the command line that a copy taking over from this one gets
};

// What follows a switch.
enum class Takes : tw::u8 {
    Nothing,
    Value,
    Path,    // a value that is a path
    Maybe,   // a value, unless another switch follows
};
struct SwitchSpec {
    const wchar_t* name;
    Takes takes;
    bool again;   // a copy that takes over from this one (after a crash, for another build) gets it too
};

// More switches than the program has of its own: what a program made for tests adds (app/seams.h).
class MoreSwitches {
public:
    virtual const SwitchSpec* find(std::wstring_view name) const = 0;   // null: not one of them
    // Why this copy does not take this switch, in words for a person; empty: it does.
    virtual std::wstring refusal(const SwitchSpec& s) const = 0;
    virtual bool apply(const SwitchSpec& s, const std::wstring& value) = 0;   // false: that is no value for it

protected:
    ~MoreSwitches() = default;
};

// `argv`: the arguments, without the program's name. `more`: null for the switches of the program alone.
Args parseArgs(std::span<const wchar_t* const> argv, MoreSwitches* more = nullptr);

// One argument as it has to be written on a command line so that a program reads it back unchanged.
std::wstring quoteArg(const std::wstring& arg);

// ---- values, for whoever has a table of switches
// A whole number from `min` to `max`, written in digits alone. False: it is none.
bool numberTyped(const std::wstring& text, int min, int max, int& out);
bool isOneOf(const std::wstring& text, std::initializer_list<const wchar_t*> choices);   // in capitals or not

}   // namespace app
