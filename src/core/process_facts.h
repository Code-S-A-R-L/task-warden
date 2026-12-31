// Questions about one process, answered by the kernel alone, and the rules that follow from the
// answers: which file it runs, which processes Windows cannot do without, what counts as a part of
// Windows. Shared by the sampler (core/process_sampler.cpp), the actions (core/process_actions.cpp) and the
// window list (core/process_windows.cpp), so that all of them mean the same by the same word.
#pragma once

#include "core/process.h"
#include "core/process_vital.h"

namespace tw::nt {   // core/nt.h
class ProcessWalk;
struct SystemProcessInfo;
}   // namespace tw::nt

namespace tw::facts {

// how the kernel's lists carry process and thread ids
inline u32 idOf(HANDLE id) {
    return static_cast<u32>(reinterpret_cast<ULONG_PTR>(id));
}

// The image name the kernel has on record for a process id, in its own form (\Device\HarddiskVolume3\...).
// For a process that may not be opened; for one that is open: processImagePath (core/common_paths.h).
// False when there is no such process or no answer.
bool imageNameById(u32 pid, std::wstring& ntName);

std::wstring commandLineOf(HANDLE process);   // "" when it cannot be read
std::wstring protectionOf(HANDLE process);    // e.g. "PPL (WinTcb)"; "" when unprotected
Arch architectureOf(HANDLE process, bool& wow64);

// When a process was created (FILETIME); 0 when the handle may not ask.
u64 creationTime(HANDLE process);
// The same from the kernel's process list, for a handle that may not ask: only right while the
// caller holds the process open, so that its id cannot go to another one. Reads the whole list.
u64 creationTimeFromList(u32 pid);

// ---------------------------------------------------------------- parts of Windows
// The programs Windows is started with, by their file in System32. The file alone does not make a
// process one of them: anybody can start such a program, suspended, and put another one into its
// memory. Whatever is concluded from the file also needs isInItsPlace().
struct CoreProgram {
    enum class Owner : u8 { System, WindowManager, FontDriver };
    // one for the whole computer, or one in each session from its beginning
    enum class Place : u8 { SessionZero, EverySession };
    const wchar_t* name = nullptr;
    Owner owner = Owner::System;   // the account Windows runs it as
    Place place = Place::SessionZero;
    VitalFile vital = VitalFile::None;   // None: Windows goes on without it
};
const CoreProgram* coreProgram(std::wstring_view dosPath);   // null when it is not the file of one of them

// Is the process `one`, called `image`, where Windows runs that program, and was no other of its name
// there before it? `list`: a walk that has not begun, over the kernel's list that `one` is from. Asks
// Windows nothing.
bool isInItsPlace(const CoreProgram& program, nt::ProcessWalk list, const nt::SystemProcessInfo& one,
                  std::wstring_view image);

// The processes Windows runs without any program file. `name` and `session` are what the kernel's
// process list says, `ntName` what imageNameById gave ("" when it gave nothing). A program cannot
// pass for one by its name: every program has a file, which the kernel records with its folder, and
// a user's programs do not run in session 0.
bool isKernelProcess(std::wstring_view name, u32 session, std::wstring_view ntName);
bool isCompressionStoreName(std::wstring_view name);   // of those, the one that holds compressed memory

// Would Windows go down with this process, or the session with everything in it? The rule is
// isVitalProcess (core/process_vital.h), besides the kernel processes. These are what it goes by.
VitalMark vitalMark(HANDLE process);   // null, or a handle that may not ask: MayNotAsk
RunsAs runsAs(const UserOfToken& user);
// all of it for one process. Reads the kernel's list when the file is one of those in question
bool isVital(u32 pid);

// A program file that belongs to Windows: it lies in one of the folders under %SystemRoot% that only
// Windows itself and administrators can write to.
bool isWindowsFile(std::wstring_view dosPath);

}   // namespace tw::facts
