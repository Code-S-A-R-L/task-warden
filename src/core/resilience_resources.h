// What the program claims for itself so that it works on a machine that is busy or out of memory: a
// place in front of other programs, its core kept in physical memory, and a block of memory held
// back so that running out of it is survivable.
#pragma once

#include "core/common.h"

namespace tw {

// Process-wide claims, made once at start-up. Safe to call when some of them are refused.
void claimResources();

// The first thing every thread this program starts does: takes its place in line, makes itself able to
// report its own failures (see guardThreadStack in core/resilience.h), and registers with the watch
// described below. (Not for the threads of Windows' own pool that callbacks run on: those are not ours.)
enum class ThreadRole { Interactive, Sampler, Background };
void setThreadRole(ThreadRole role);

// the window comes on screen: full speed, and stayInFront(). Hidden: stay out of the way
void setInteractive(bool visible);

// Running in front of everybody else is right only for a program that sleeps nearly all the time. When a
// thread is caught in a loop - it takes all the time of a processor and has not reported for several seconds
// - or has been at work without a pause for half a minute, or when all threads together take more than their
// share of the machine for several seconds, the whole process steps back to where ordinary programs run, so
// that it cannot be what makes the machine unusable. The window's own threads keep their place, unless one of
// them is the reason. The process takes its place again by itself: as soon as the thread in the loop reports,
// and in any case after half a minute at the most. It goes by what our own threads do, never by how busy the
// machine is. (Watched for from claimResources() on.) While it is back this is true, and the window says so.
bool steppedBack();
// The calling thread reports that it has finished a piece of work: a message of the window, a sample, a job
// of a lane. To be called each time round whatever loop the thread lives in, before it waits for more, and
// between the steps of anything that can take seconds. Costs next to nothing; does nothing on a thread
// without a role.
void heartbeat();
// The program is called (Ctrl+Shift+Esc, a second start, the tray icon), or its window comes on screen or to
// the front: if the process has stepped back it takes its place again at once, and in any case the watch
// begins to count anew. For any thread; first thing on the way of a call, before anything that could be kept
// waiting.
void stayInFront();

bool memoryEmergency();   // an allocation failed in the last half minute
// Hands back to Windows the memory this program holds and does not use: what its heaps keep ready for
// the next allocation. For when the machine is short of memory; what is in use stays.
void giveBackUnusedMemory();
void armMemoryReserve();   // sets the block of memory aside (again), if there is none
// Gives the block back to Windows, for whatever needs memory now and cannot have it. False: it has gone
// already. (An allocation with new that fails does this by itself; this is for the ones that are made
// by other means.)
bool releaseMemoryReserve() noexcept;
// Hands the block to the caller, who owns it from then on (null: it has been given back already). For
// the rescue console, which the program falls back to when it cannot go on as a window.
void* takeMemoryReserve(size_t& bytes);

}   // namespace tw
