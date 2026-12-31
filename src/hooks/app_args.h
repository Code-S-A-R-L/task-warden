// The switches that taskwarden-test.exe takes and the program that is handed out does not know.
#pragma once

#include "app/args.h"

namespace app::hooks {

// What they ask for.
struct TestArgs {
    std::wstring sandbox;        // a folder that stands in for Program Files, the registry and the settings folder
    std::wstring instanceName;   // copies with the same name find each other, and nobody else
    std::wstring installLog;     // the installer reports into this file
    std::wstring screenshot, script, log, timing;
    int width = 0, height = 0, delayMs = 2500;
    float scale = 0;
    bool readout = false;           // a sandboxed copy may show the taskbar readout and the overlay
    bool noRecover = false;         // a crash ends the program instead of restarting it
    int rescueMs = 0;               // leave the rescue screen by itself after this long
    std::wstring rescueLog;         // where the copy on the rescue screen reports what it saw
    std::wstring rescueChildArgs;   // more arguments for that copy
    int hangMs = 0;                 // stop responding after this long
    std::wstring crash;             // ui|thread|stack|throw|fastfail|heap[:ms]
    std::wstring exhaust;           // gdi|user[:early]: use up our handle quota for real
    int budget = -1;                // 0 survival .. 3 full
    // What Windows is to be unable to provide: gdi, edit, menu, window, core, dll:<name>.
    std::vector<std::wstring> fail;
    bool verifyPresent = false, verifyFrames = false, copyWhole = false, noMove = false, noQuietFrames = false;
    int runWidth = 0;

    bool fails(const wchar_t* what) const;   // it is among those
};

class TestSwitches final : public MoreSwitches {
public:
    // `elevated`: this copy has administrator rights. It takes none of these then: they would let whoever
    // started it steer it, and approving Windows' question for the program would approve whatever its
    // command line says.
    explicit TestSwitches(bool elevated) : elevated_(elevated) {}
    const TestArgs& args() const { return args_; }

    const SwitchSpec* find(std::wstring_view name) const override;
    std::wstring refusal(const SwitchSpec& s) const override;
    bool apply(const SwitchSpec& s, const std::wstring& value) override;

private:
    const bool elevated_;
    TestArgs args_;
};

// Their names, for whoever makes sure that another program does not have them.
std::vector<std::wstring> testSwitchNames();

}   // namespace app::hooks
