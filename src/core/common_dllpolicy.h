// Which Windows libraries the program uses, and what happens when one cannot be used.
//
// Only ntdll and kernel32 are needed to start. Every other DLL is delay-loaded (see CMakeLists.txt),
// from the system folder and nowhere else. A feature asks haveDll() before it calls into one, and
// switches itself off when the answer is no.
#pragma once

namespace tw {

// True when a system DLL can be loaded and has every function this program imports from it. The
// answer is remembered. A no is final when the file is missing or damaged; when Windows was merely
// out of memory or handles, the question is put again after a few seconds, so that a feature comes
// back once the shortage is over. (Which is also why callers do not keep the answer in a static.)
bool haveDll(const wchar_t* name);
// The same question, under the name of what it is for on a background thread: having the DLL loaded
// and bound there, so that the hot path never performs a first load itself (which would wait for
// the loader lock if another thread happens to be loading something).
bool bindDll(const wchar_t* name);

// Essentials-only mode (a rung of the crash-recovery ladder): haveDll() answers no for every
// optional DLL, so that no feature touches one. Code that calls into an optional DLL without
// having asked is not stopped - the call would then fail, and with it the last rung but one - but
// it is written down in the startup timeline ("used without asking: x.dll"), in every mode.
void setEssentialsOnly(bool on);
bool essentialsOnly();

}   // namespace tw
