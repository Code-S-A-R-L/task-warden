// Run-time hardening: what the process asks of Windows, first thing, to make itself a harder
// target, and whether it got it. (The compiler and linker side - control-flow guard, shadow stacks,
// address randomisation - is in CMakeLists.txt.)
#pragma once

#include "core/common.h"
// What the rest of the program uses to stay that way:
#include "core/hardening_export.h"    // text on its way into a spreadsheet
#include "core/hardening_files.h"     // files of ours, opened so that nobody can swap them
#include "core/hardening_objects.h"   // names nobody can guess, and who may open a kernel object

namespace tw {

// Call before anything else in main. Uses kernel32 only, so it works on a system where nothing
// else loads. A protection that this Windows does not know, or refuses, is done without: the
// program starts all the same, and hardeningState() says which ones are in force.
//   - DLLs that are asked for by name are looked for in System32 only: never beside the program, in
//     the current folder or on the PATH (a copy run from a downloads folder must not pick up a
//     planted DLL - least of all when it runs as administrator). Nor is a DLL loaded from a network
//     share, or one that a low-integrity process wrote. What this does not cover: a DLL that a part
//     of Windows loads into this process by its full path, on our behalf. The libraries of
//     performance counters come in that way, and so do shell extensions, whenever the shell's own
//     code works in this process instead of in Explorer:
//       - the system's Save as dialog;
//       - a document, folder or web address opened from a copy that has only the user's ordinary rights;
//       - the question for administrator rights ("runas");
//       - in a copy with administrator rights, a document that the user asks to open with them;
//       - a file's properties, when Explorer is not running (only with the user's ordinary rights).
//     (Everything else that is opened goes through Explorer or straight to the kernel: see
//     core/process_launch.h);
//   - no extension points: AppInit DLLs and the hook DLLs of other programs are not loaded into this
//     process. That is hardening, and it is also what a task manager that must work on a damaged
//     system wants. The price: input methods of the old kind (IMM32; those that come with Windows
//     10 and 11 are of the newer kind and work), and screen readers or typing aids that work from
//     inside the programs they serve, do not reach this one. It cannot be switched off for the sake
//     of one of them, since it has to be in force before the settings can be read;
//   - only fonts that are installed for the whole system are used;
//   - a heap that is found corrupted ends the process at once instead of carrying on with damaged
//     memory. (No handler in the process sees that; the watcher outside it does, and starts the
//     program again: see core/resilience.h.)
void hardenProcess();
// The part that depends on this copy's rights, once the security library is known to be there: with
// administrator rights, junctions (links from one folder to another) that an unprivileged user
// created are not followed - following one is how a privileged program is tricked into reading or
// writing somewhere else than it meant to. Windows 11 has this ("redirection guard"), Windows 10
// only with later updates. It says nothing about symbolic links and second names of a file, so the
// files this program keeps are opened with checks of their own, which do not count on it (see
// openOwnFile).
void hardenForRights();

enum Protection : u32 {
    kHeapEndsOnCorruption = 1 << 0,
    kDllsFromSystem32Only = 1 << 1,
    kSafeSearchPath = 1 << 2,
    kNoRemoteDlls = 1 << 3,
    kNoExtensionPoints = 1 << 4,
    kSystemFontsOnly = 1 << 5,
    kNoForeignJunctions = 1 << 6,   // asked for only by a copy with administrator rights
};
struct HardeningState {
    u32 asked = 0;     // Protection bits
    u32 inForce = 0;   // of those, the ones Windows accepted
};
HardeningState hardeningState();
// The same in words, for `tw version` and the About box: "all 6 in force", or which ones are not.
std::wstring hardeningText();

}   // namespace tw
