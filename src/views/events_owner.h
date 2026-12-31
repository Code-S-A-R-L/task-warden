// Is a process that runs now the one a record or an event is about? Windows gives the id of a process
// that has ended to a new one, so an id alone does not answer that.
#pragma once

#include "core/process.h"

namespace app {

// The name a kernel event carries can be cut off after 14 characters. Such a name stands for every
// name that begins with it.
bool sameProgramName(std::wstring_view recorded, std::wstring_view live);

// The process that has this id in the sample, if it already had it at `time` (FILETIME). Null
// otherwise: whoever had the id at that time has gone.
const tw::ProcRow* ownerAt(const tw::Snapshot& s, tw::u32 pid, tw::u64 time);

// The process that has this id in the sample, if it is the one that was recorded as started at
// `start` under that name (an empty name is not compared). See tw::sameStart.
const tw::ProcRow* stillRunning(const tw::Snapshot& s, tw::u32 pid, tw::u64 start, std::wstring_view name);

}   // namespace app
