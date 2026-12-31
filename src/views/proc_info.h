// Small rules about processes that several places on the pages have to agree on: what a process is
// called, who started it, how old it is, which ones went away between two samples. All of them are
// functions of what they are given; nothing here knows about windows or the running program.
#pragma once

#include "core/process.h"

namespace app {

// How the Processes page lists what is running. The numbers are kept in the settings file.
enum class ListMode : int { Tree = 0, Groups = 1, Users = 2, List = 3, Count = 4 };

// "DOMAIN\user"; the user alone when the domain is not known; nothing when the user is not.
std::wstring userLabel(const tw::ProcIdentity& id);
void putUserLabel(const tw::ProcIdentity& id, std::wstring& out);   // the same into memory that is there already
std::wstring joined(const std::vector<std::wstring>& names);        // "Dhcp, EventLog": the services of a process
const wchar_t* kindName(tw::ProcKind kind);                         // "Windows process"
const wchar_t* kindSectionName(tw::ProcKind kind);                  // "Windows processes"

// Seconds from the creation of a process to `now` (a FILETIME). Never negative: the clock may have
// been set back since the process was created.
double ageSeconds(const tw::ProcIdentity& id, tw::u64 now);

// The rule of Snapshot::parentOf() for two processes in hand, one of which may have gone: `parent`
// started `child` if it has the id the child remembers and is the older of the two; a younger
// process with that id is somebody else. (Two that were created in the same instant - a creation
// time of zero, where it is not known - go by their ids. So the order is always strict, and a tree
// built by this rule has no circles.)
bool startedBy(const tw::ProcIdentity& child, const tw::ProcIdentity& parent);

// The process a reference names, if it is in the sample and still that same process.
const tw::ProcRow* findProcess(const tw::Snapshot& s, const tw::ProcRef& ref);

// The given processes and everything they started that is still running: each once, oldest first,
// which also means a process before everything it started.
std::vector<const tw::ProcRow*> withDescendants(const tw::Snapshot& s, const std::vector<const tw::ProcRow*>& roots);

// What ended between two samples that need not follow each other directly. Where the later sample
// knows how a process ended (Snapshot::exited), that row is used: it carries the exit code.
std::vector<tw::ProcRow> exitedBetween(const tw::Snapshot& before, const tw::Snapshot& now);

// Text that another program chose (a command line, the name of a handle), cut to a length that a
// question on the screen can hold.
std::wstring shortened(const std::wstring& text, size_t max);

}   // namespace app
