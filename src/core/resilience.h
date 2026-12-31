// Crash recovery: a failure anywhere restarts the program one step further down a ladder of ever
// more conservative modes, ending in the rescue console, instead of leaving nothing on screen. It
// is seen from two sides. Inside the process, handlers catch what can be caught (an unhandled
// exception, an abort) and note where it happened. Outside it, a second tiny copy of the program -
// the watcher - waits on the first and starts the next copy when the first ends with a failure
// code: that also covers the failures that end a process without running another line of its code
// (a corrupted heap, a failed stack or control-flow check). What neither covers: a process that
// somebody ends from outside (taken as their choice), and a hang (the copy started by
// Ctrl+Shift+Esc deals with that: see app/rescue.h).
//
// The two other things that keep the program useful when Windows is not have headers of their own,
// included here for the files that want all of it.
#pragma once

#include "core/common.h"
#include "core/resilience_budget.h"      // how much the program allows itself, by the state of the machine
#include "core/resilience_resources.h"   // its place in front of other programs, and memory held back

namespace tw {

// The rungs of the ladder, from the top.
enum class RecoveryRung : int {
    Everything = 0,
    Essentials = 1,     // no optional system component is touched
    SafeGraphics = 2,   // essentials, drawn without GDI objects
    Console = 3,        // the rescue console
};

// Arms crash recovery for this process. `args` is the command line to restart with, without the
// program name and without any --recover option. With `restart` false a crash leaves its note and
// ends the process with the failure code, and no copy follows (test runs, and the copy on the rescue
// screen). When recovery cannot be armed the program runs without it, and the startup timeline says why.
// Called once, from main, before there is another thread: a second call is a mistake in the program and
// ends it. (The rung, like everything else decided here, stays what it is for the life of the process.)
void armCrashRecovery(RecoveryRung rung, const std::wstring& args, bool restart = true);
// Starts the outside half of crash recovery, the watcher process, once: call when this copy knows
// that it is going to stay (it has taken its place as the one copy of the session). Until then a
// failure that the handlers inside the process see is recovered from by them alone. Does nothing
// when recovery is not armed.
void startCrashWatcher();
// Orderly exit: nothing to recover from (the watcher is told, too). A crash after this ends the
// process with its failure code and no more: no note, no next copy.
void disarmCrashRecovery();
RecoveryRung recoveryRung();

// The program file that another copy may be started from while this one runs, or after it. For a
// copy with administrator rights that is started from a folder which does not take those rights to
// change, "the file at my own path" could be anybody's by now, and would inherit the rights: such a
// copy holds its file open for as long as it lives, so that it stays what it is, and this is where
// that file is. Empty when that cannot be done: another copy must then not be started from here.
const std::wstring& relaunchFile();

// The watcher's whole life (`taskwarden --watch <n>`, started by startCrashWatcher): waits for the
// process it was started for and starts the next copy if that one ended by a failure. Then, unless it
// ended on purpose, stops the trace sessions it left running. Returns the exit code.
int runCrashWatcher(const wchar_t* orderHandle);
// The orderly end of the program: ends the process here and now, without unwinding it - no
// destructors of global objects, no waiting for threads. Threads may be inside a call into a
// Windows component that never returns (that is what they are for), and they use objects that an
// unwinding would destroy under them. Whatever is worth keeping must be written down before.
[[noreturn]] void endProcess(int exitCode);
// What happened to the previous instance, when this one was started by crash recovery ("" otherwise).
std::wstring takeCrashNote();
// Makes the calling thread able to report its own failures: a stack overflow (room is kept for the
// handler to run in), and an exception nobody catches, for which the C++ runtime keeps a handler for
// each thread. It also has the runtime set aside, now, what it needs to throw an exception on this
// thread at all: the first one may well be "out of memory". setThreadRole() does this for every
// thread that has a role.
void guardThreadStack();

}   // namespace tw
