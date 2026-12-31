// The one running copy per session: how a copy that is started finds the one that already runs,
// asks it to come forward, and learns whether it is alive.
//
// Copies find each other by the names of a few named pipes. Names can be taken by anybody: any
// program of the same user, or one with fewer rights, may have made an object of that name first.
// So a name proves nothing here. What counts is who is at the other end of the pipe, and that the
// kernel says: the process that made it is identified, opened, and its program file looked at (see
// isCopyOfUs). From that follow the rules this class keeps, whatever another program does with the
// names:
//
//   - a request counts as answered only when it was this program that answered it, for sure;
//   - a copy is only ever ended when it was reached through its own pipe, was asked, and its window
//     did not react for kAnswerMs: that nobody answers for a name is no reason;
//   - a name that is in other hands is passed over (there are several), and when all are, the
//     program comes up all the same, as a copy that later ones cannot find;
//   - what only says that it is Task Warden - a build run from some folder that anybody can write to -
//     is not trusted with the user's request. This copy comes up beside it, and says so (beside()).
//
// Pipes rather than window messages, because they work whatever desktop the copy is on and whatever
// state its window is in. Nothing here needs more than kernel32, advapi32 and user32 (comparing the
// signatures of two builds does, and is done without where that cannot be had).
#pragma once

#include "core/buildinfo.h"

namespace app {

// A part of the names of kernel objects and desktops, by which copies find each other: copies with another
// one are kept apart. Empty; test programs have one of their own (".name", see app/seams.h), so that they
// never find a copy that somebody works with, nor are found by one. Any thread may ask, at any time.
std::wstring instanceSuffix();

// Is the process behind this handle (opened with PROCESS_QUERY_LIMITED_INFORMATION) this program, for
// sure? That is so when it runs from
//   - the very file this copy runs from, or what that was called after an update moved it aside
//     while it was running ("<file>.old-<number>", see core/install_files.cpp);
//   - the installed copy: Task Warden by its version resource, in the installation folder, where only
//     an administrator can have put it;
//   - a file signed with the certificate this copy is signed with.
// And not when it runs with fewer rights than an ordinary program has. Looking at the signatures
// takes a moment (a second at most), and happens only between two signed builds in different places.
bool isCopyOfUs(HANDLE process);

// A process that has one of the names and says that it is Task Warden, by its version resource, but
// is not shown to be.
struct OtherCopy {
    std::wstring program;   // its file
    tw::BuildId build;      // which build it says it is
    tw::Handle process;     // to see when it has gone
};

class Instance {
public:
    // How long a copy that was asked to come forward gets to answer. A window that does not react
    // for that long is hung - exactly when somebody reaches for a task manager.
    static constexpr DWORD kAnswerMs = 4000;

    enum class Standing {
        Registered,     // this copy is the one the next start will find
        HandedOver,     // another copy answered and is coming forward: nothing is left to do here
        AlreadyThere,   // (a quiet start) another copy runs
        OnItsOwn,       // the names are in other hands: this copy runs, but later ones cannot find it
    };

    Instance() = default;
    ~Instance() { release(); }
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    // Finds out where this copy stands: asks a running copy to come forward, takes the place of one
    // that is hung, or takes a free name. `quiet` (a start nobody is waiting for, at sign-in): a
    // running copy is left alone. Call once.
    Standing enter(bool quiet);
    // enter() met a copy that does not respond and that Windows did not let this one end (it runs
    // as administrator, and this copy does not).
    bool stuckCopyLeft() const { return stuckCopyLeft_; }
    // The other copy that enter() has met and passed over, for as long as it runs; null: there is
    // none (any more). Quick: for the window's thread, as often as it likes.
    const OtherCopy* beside();

    // Where to deliver the requests of other copies once the window exists. One that came earlier
    // was answered ("starting") and is delivered now.
    void attach(HWND window, UINT message);
    // Called by the window's thread when it handles such a request: everybody who has asked is told
    // that this copy is alive and coming.
    void acknowledge();
    // Gives the place up: from now on a copy that is started finds nobody here and comes up itself.
    // Called before anything that takes time at the end of the program.
    void release();

private:
    struct Listener;
    struct Peer;
    enum class Claim { Yes, Taken, Unable };
    static Peer ask(int name, bool quiet, bool otherBuilds);
    void passOver(Peer& peer);
    Claim claim(int name);
    std::shared_ptr<Listener> listener_;   // shared with its thread
    bool stuckCopyLeft_ = false;
    OtherCopy beside_;
};

}   // namespace app
