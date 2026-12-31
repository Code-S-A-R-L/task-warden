// A computer for tests: a folder in place of Program Files, the Start menu, the Startup folders and the
// settings folder, and a key under HKCU in place of the machine's and the user's registry. No rights are
// needed to change it, and nothing real is read or changed.
#pragma once

#include "core/common.h"

namespace tw::hooks {

// From here on this program works in a sandbox: the installer, the start-up entries, the capture from
// boot. Its registry is HKCU\Software\TaskWardenTest\<name>, <name> being that of the folder, a dot, and
// eight hex digits made of the folder's whole path. (The settings folder: setAppDataRoot.) Once at most,
// before anything has asked for a key or a folder of the machine: any other call ends the program
// (core/set_once.h).
void enterSandbox(const std::wstring& folder);
bool sandboxed();
const std::wstring& sandboxFolder();   // empty: there is none

// The other choice, for a test program that was given no sandbox: it reads what is registered with this
// computer, and changes nothing of it. The same rules.
void changeNothing();

// `root` stands in for %APPDATA% from here on. Once at most, and before anything has asked for appDataDir().
void setAppDataRoot(const std::wstring& root);

}   // namespace tw::hooks
