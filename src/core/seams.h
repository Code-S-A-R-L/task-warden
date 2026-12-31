// The places in src/core where a program made for tests puts something of its own in the place of the
// real thing: all of them, in one list.
//
// What does so is in src/hooks, which is linked into the test programs (taskwarden-test.exe,
// tw-test.exe, the console tests) and not into the two that are handed out. Those have what each of
// these starts out as, and no code that could change it: apart from src/hooks only the file that goes
// by a seam includes this header, which CMakeLists.txt checks.
#pragma once

#include <windows.h>

#include <atomic>
#include <string>

#include "core/set_once.h"

namespace tw {

class Machine;   // core/machine.h

namespace seam {

// core/machine.cpp: the computer whose registry, folders and trace sessions the installer and the other
// parts that register something with Windows work on. Null: this one. Not after it has been asked for.
extern SetOnce<const Machine*> machine;

// core/common_paths.cpp: the folder that stands in for %APPDATA%. Empty: none does. Not after
// appDataDir() has been asked for.
extern SetOnce<std::wstring> appDataRoot;

// core/common_dllpolicy.cpp: what is loaded in the place of this DLL (its name in lower case), which then
// counts as damaged. Null, the function or what it returns: the DLL itself is loaded. `foundation`: it is
// one of the three the windowed program is built on. Asked in the middle of any call of the program.
using DllStandIn = HMODULE (*)(const wchar_t* dll, bool foundation) noexcept;
extern std::atomic<DllStandIn> dllStandIn;
// What is known about every DLL is thrown away and asked anew: for whoever has just changed the above.
void forgetDllAnswers();

// core/resilience_budget.cpp: the level (a Budget) the program goes by, whatever state the computer is
// in. Negative: the state of the computer decides.
extern std::atomic<int> forcedBudget;

}   // namespace seam
}   // namespace tw
