#include "core/process_actions.h"

#include <dbghelp.h>
#include <psapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include "core/fileinfo_files.h"
#include "core/hardening.h"
#include "core/nt.h"
#include "core/procdetail.h"
#include "core/process_facts.h"
#include "core/process_launch.h"
#include "core/process_token.h"
#include "core/process_windows.h"

namespace tw {

const wchar_t* priorityClassName(u32 priorityClass) {
    switch (priorityClass) {
        case IDLE_PRIORITY_CLASS: return L"Low";
        case BELOW_NORMAL_PRIORITY_CLASS: return L"Below normal";
        case NORMAL_PRIORITY_CLASS: return L"Normal";
        case ABOVE_NORMAL_PRIORITY_CLASS: return L"Above normal";
        case HIGH_PRIORITY_CLASS: return L"High";
        case REALTIME_PRIORITY_CLASS: return L"Realtime";
        default: return L"";
    }
}

TargetKind targetKind(const ProcRow& row) {
    if (row.flags & PF_Pseudo) return TargetKind::NotAProgram;
    if (row.id->pid == GetCurrentProcessId()) return TargetKind::Self;
    if (row.flags & PF_Critical) return TargetKind::Critical;
    if (row.flags & PF_Protected) return TargetKind::Protected;
    return TargetKind::Ordinary;
}

namespace {
constexpr int kThreadRounds = 3;          // how often to look for threads that were started meanwhile
constexpr DWORD kThreadEndWaitMs = 500;   // per round: a thread ends only once it is out of the call it is in
constexpr DWORD kEndTaskWaitMs = 2500;    // the window manager gives a program a moment before it uses force
constexpr size_t kEndTaskWindows = 8;     // one window is enough to end its program; more are a second chance
constexpr DWORD kRestartWaitMs = 5000;    // for the old process to let go of its files
constexpr DWORD kPollMs = 50;

// ================================================================ results
ActionResult failure(ActionFailure why, std::wstring text, DWORD error = 0) {
    return {why, error, std::move(text)};
}

ActionResult gone(const ProcRef& target) {
    std::wstring text = L"It has already exited.";
    // (a number somebody typed)
    if (!target.created) text = format(L"There is no process with the number %u; it may have exited.", target.pid);
    return failure(ActionFailure::Gone, std::move(text), ERROR_INVALID_PARAMETER);
}

// For what a Windows function said once the process or thread was open.
ActionResult systemError(DWORD err) {
    const ActionFailure denied = isElevated() ? ActionFailure::Denied : ActionFailure::NeedsAdministrator;
    return failure(err == ERROR_ACCESS_DENIED ? denied : ActionFailure::Other, errorMessage(err), err);
}
ActionResult systemStatus(nt::NTSTATUS st) {
    return failure(ActionFailure::Other, ntStatusMessage(st));
}

bool isProtected(u32 pid) {
    const Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    return h && !facts::protectionOf(h.get()).empty();
}

// Why a process could not be opened, in words. `verb` is what was to be done to it ("end").
ActionResult refusal(const ProcRef& target, DWORD err, const wchar_t* verb) {
    if (err == ERROR_INVALID_PARAMETER) return gone(target);
    if (err != ERROR_ACCESS_DENIED) return systemError(err);
    if (isProtected(target.pid))
        return failure(ActionFailure::Protected,
                       format(L"Windows protects this process: no program is allowed to %s it.", verb), err);
    if (!isElevated())
        return failure(ActionFailure::NeedsAdministrator,
                       format(L"Access denied: it runs as administrator or as another user. Restart Task Warden as "
                              L"administrator to %s it.",
                              verb),
                       err);
    return failure(ActionFailure::Denied, L"Access denied, even with administrator rights.", err);
}

ActionResult criticalRefusal(const wchar_t* consequence) {
    return failure(ActionFailure::Critical, std::wstring(L"Windows cannot run without it. ") + consequence);
}
constexpr wchar_t kIfEnded[] = L"Ending it would crash the system, shut it down, or end your session at once.";

ActionResult desktopOutOfReach() {
    return failure(ActionFailure::Other, L"The windows on your desktop cannot be reached from here.");
}

// ================================================================ opening a target
// A process may deny its own user the right to end it (some do, to resist being closed). The owner
// of an object can always rewrite its access list, so: an entry that lets this user in goes in
// front of the others, the process is opened, and the list is put back as it was. Nobody loses
// access meanwhile, and an open handle keeps the rights it was given.
Handle openUnlocked(const ProcRef& target, DWORD access) {
    const Handle owner(OpenProcess(WRITE_DAC | READ_CONTROL, FALSE, target.pid));
    if (!owner || !isSameProcess(owner.get(), target)) return {};
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return {};
    const UserOfToken me(token.get());
    if (!me.get()) return {};

    DWORD size = 0;
    GetKernelObjectSecurity(owner.get(), DACL_SECURITY_INFORMATION, nullptr, 0, &size);
    if (!size) return {};
    std::vector<u64> original(size / sizeof(u64) + 1);   // (u64: a security descriptor has to be aligned)
    if (!GetKernelObjectSecurity(owner.get(), DACL_SECURITY_INFORMATION, original.data(), size, &size)) return {};
    BOOL present = FALSE, defaulted = FALSE;
    PACL old = nullptr;
    // no list: it is not what keeps us out
    if (!GetSecurityDescriptorDacl(original.data(), &present, &old, &defaulted) || !present || !old) return {};

    const DWORD entry = sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + GetLengthSid(me.get());
    std::vector<u32> bytes((old->AclSize + entry) / sizeof(u32) + 1);
    const PACL list = reinterpret_cast<PACL>(bytes.data());
    if (!InitializeAcl(list, static_cast<DWORD>(bytes.size() * sizeof(u32)), old->AclRevision) ||
        !AddAccessAllowedAce(list, old->AclRevision, access, me.get()))
        return {};
    if (old->AceCount) {   // the entries that were there, behind ours
        void* first = nullptr;
        ACL_SIZE_INFORMATION used{};
        if (!GetAce(old, 0, &first) || !GetAclInformation(old, &used, sizeof(used), AclSizeInformation)) return {};
        if (!AddAce(list, old->AclRevision, MAXDWORD, first, used.AclBytesInUse - static_cast<DWORD>(sizeof(ACL))))
            return {};
    }
    SECURITY_DESCRIPTOR unlocked{};
    if (!InitializeSecurityDescriptor(&unlocked, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&unlocked, TRUE, list, FALSE))
        return {};
    if (!SetKernelObjectSecurity(owner.get(), DACL_SECURITY_INFORMATION, &unlocked)) return {};
    Handle opened(OpenProcess(access, FALSE, target.pid));
    SetKernelObjectSecurity(owner.get(), DACL_SECURITY_INFORMATION, original.data());
    return opened;
}

// Besides what an action needs, a handle should be able to say which process it stands for and when
// that ends. A process that refuses these is opened without them.
constexpr DWORD kAsking = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;

HANDLE openPlainly(u32 pid, DWORD access) {
    const HANDLE h = OpenProcess(access | kAsking, FALSE, pid);
    return h || GetLastError() != ERROR_ACCESS_DENIED ? h : OpenProcess(access, FALSE, pid);
}

// The one way every action opens its process: plainly; then with the debug privilege (administrators:
// other users' and system processes); then, with `mayUnlock`, by unlocking its access list - only
// for a process that is about to be ended anyway. Nothing when it cannot be opened, or when it is
// not the process the ProcRef names, with `err` saying why (ERROR_INVALID_PARAMETER: it has gone, or
// its number belongs to another process by now). What the caller does through the returned handle, or
// by number while holding it, is done to that process and no other.
Handle openTarget(const ProcRef& target, DWORD access, DWORD& err, bool mayUnlock = false) {
    Handle h(openPlainly(target.pid, access));
    if (!h) {
        err = GetLastError();
        if (err == ERROR_ACCESS_DENIED && acquireDebugPrivilege()) {
            const HANDLE again = openPlainly(target.pid, access);
            if (!again) err = GetLastError();
            h.reset(again);
        }
        if (!h && err == ERROR_ACCESS_DENIED && mayUnlock) h = openUnlocked(target, access | kAsking);
        if (!h) return {};
    }
    if (isSameProcess(h.get(), target)) return h;
    err = ERROR_INVALID_PARAMETER;
    return {};
}

template <class F>
ActionResult withProcess(const ProcRef& target, DWORD access, const wchar_t* verb, F&& fn) {
    DWORD err = 0;
    const Handle h = openTarget(target, access, err);
    return h ? fn(h.get()) : refusal(target, err, verb);
}

// The thread a ThreadRef names, opened for `access`: it must still belong to that process and
// have been created when the list said. A thread of this program itself is refused for anything
// that would stop it (the caller says so with `stops`).
template <class F>
ActionResult withThread(const ThreadRef& target, DWORD access, const wchar_t* verb, bool stops, F&& fn) {
    if (stops && target.pid == GetCurrentProcessId())
        return failure(ActionFailure::Self,
                       L"That is a thread of Task Warden itself; stopping it would stop Task Warden.");
    const auto ended = [] {
        return failure(ActionFailure::Gone, L"The thread has already ended.", ERROR_INVALID_PARAMETER);
    };
    const DWORD wanted = access | THREAD_QUERY_LIMITED_INFORMATION;
    Handle h(OpenThread(wanted, FALSE, target.tid));
    if (!h) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED && acquireDebugPrivilege()) {
            h.reset(OpenThread(wanted, FALSE, target.tid));
            if (!h) err = GetLastError();
        }
        if (!h) return err == ERROR_INVALID_PARAMETER ? ended() : refusal(ProcRef::byNumber(target.pid), err, verb);
    }
    if (target.pid && GetProcessIdOfThread(h.get()) != target.pid) return ended();
    if (target.created) {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetThreadTimes(h.get(), &created, &exited, &kernel, &user) || fileTimeToU64(created) != target.created)
            return ended();
    }
    return fn(h.get());
}

// ================================================================ has it ended?
// `h` is a handle from openTarget(). One that may not wait can still ask.
bool endedWithin(HANDLE h, DWORD ms) {
    const DWORD waited = WaitForSingleObject(h, ms);
    if (waited != WAIT_FAILED) return waited == WAIT_OBJECT_0;
    for (const u64 until = GetTickCount64() + ms;;) {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(h, &created, &exited, &kernel, &user) && fileTimeToU64(exited)) return true;
        if (GetTickCount64() >= until) return false;
        Sleep(kPollMs);
    }
}

// Ends a thread of another program where it stands. (The static analysis warns of that, because the
// thread cannot clean up behind itself: here it is what somebody has asked for.)
bool endThread(HANDLE thread, DWORD exitCode) {
#pragma warning(suppress : 6258)
    return TerminateThread(thread, exitCode) != 0;
}

// ================================================================ the indirect ways of ending a process
enum class ThreadsEnded { No, Yes, Some };

// Ends a process by ending its threads: with none left it is gone. All of them or none: a program
// that loses only some of its threads goes on damaged, which is worse than one that will not end.
// `hold` is the process, held open: its number stays its own.
ThreadsEnded endByThreads(HANDLE hold, u32 pid, u32 exitCode) {
    std::unordered_set<u32> done;
    for (int round = 0; round < kThreadRounds; ++round) {
        const Handle list(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
        if (!list) break;
        std::vector<Handle> threads;
        bool all = true;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(list.get(), &entry); more && all; more = Thread32Next(list.get(), &entry)) {
            if (entry.th32OwnerProcessID != pid || done.count(entry.th32ThreadID)) continue;
            Handle thread(OpenThread(THREAD_TERMINATE | THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID));
            // it ended by itself since the list was made
            if (!thread && GetLastError() == ERROR_INVALID_PARAMETER) continue;
            // ... and its number is another program's thread now
            if (thread && GetProcessIdOfThread(thread.get()) != pid) continue;
            if (!thread)
                all = false;
            else
                threads.push_back(std::move(thread));
            done.insert(entry.th32ThreadID);
        }
        if (!all) return round ? ThreadsEnded::Some : ThreadsEnded::No;
        bool any = false;
        for (const Handle& thread : threads)
            any = endThread(thread.get(), exitCode) || any;
        if (!round && !any) return ThreadsEnded::No;
        if (endedWithin(hold, kThreadEndWaitMs)) return ThreadsEnded::Yes;
    }
    return done.empty() ? ThreadsEnded::No : ThreadsEnded::Some;
}

// Asks the window manager to end the program that owns a window: it does the ending itself, with
// its own rights, which works for some processes we may not touch directly.
bool endByWindows(HANDLE hold, u32 pid) {
    if (!haveDll(L"user32.dll")) return false;
    bool asked = false;
    onWindowDesktop([&] {
        for (HWND w : windowsOfProcess(pid, WindowSet::AnyVisible, kEndTaskWindows))
            asked |= endTaskOfWindow(w);
    });
    return asked && endedWithin(hold, kEndTaskWaitMs);
}
}   // namespace

bool isSameProcess(HANDLE process, const ProcRef& target) {
    if (!target.created) return true;   // by number alone: nothing to compare with
    u64 created = facts::creationTime(process);
    if (!created) {
        // This handle may not ask. One that may, opened while the first is held, is the same process;
        // and if there is none, the kernel's list still knows.
        if (const Handle query(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target.pid)); query)
            created = facts::creationTime(query.get());
        if (!created) created = facts::creationTimeFromList(target.pid);
    }
    return created == target.created;
}

namespace action {

// ================================================================ ending
ActionResult terminate(const ProcRef& target, IfCritical critical, u32 exitCode) {
    if (critical == IfCritical::Refuse && facts::isVital(target.pid)) return criticalRefusal(kIfEnded);
    DWORD err = 0;
    if (const Handle h = openTarget(target, PROCESS_TERMINATE, err, true)) {
        if (TerminateProcess(h.get(), exitCode)) return {};
        err = GetLastError();
        if (endedWithin(h.get(), 0)) return {};   // it was already on its way out
    }
    if (err == ERROR_INVALID_PARAMETER) return gone(target);
    // The direct way is closed. The indirect ones go by number, so the process is held open (and
    // checked to be the right one) for as long as they run: its number cannot change hands meanwhile.
    DWORD holdErr = 0;
    Handle hold = openTarget(target, SYNCHRONIZE, holdErr);
    if (!hold && holdErr == ERROR_ACCESS_DENIED) hold = openTarget(target, PROCESS_QUERY_LIMITED_INFORMATION, holdErr);
    if (!hold) return refusal(target, holdErr == ERROR_INVALID_PARAMETER ? holdErr : err, L"end");
    const ThreadsEnded threads = endByThreads(hold.get(), target.pid, exitCode);
    if (threads == ThreadsEnded::Yes || endByWindows(hold.get(), target.pid) || endedWithin(hold.get(), 0)) return {};
    if (threads == ThreadsEnded::Some)
        return failure(ActionFailure::HalfDone,
                       L"Some of its threads were ended, but it is still there and probably damaged. It goes away when "
                       L"you sign out.",
                       err);
    return refusal(target, err, L"end");
}

int terminateAll(const std::vector<ProcRef>& targets, IfCritical critical, std::vector<ActionResult>* results) {
    const u32 self = GetCurrentProcessId();
    // Freeze the whole set first: programs that restart each other (or keep spawning children)
    // cannot do so while suspended, and then every one of them is ended. Never ourselves: a
    // frozen Task Warden ends nothing and thaws nothing.
    std::vector<Handle> frozen;
    const auto thaw = [&] {
        for (const Handle& h : frozen)
            nt::NtResumeProcess(h.get());
        frozen.clear();
    };
    // whatever survives must not stay frozen for ever, also when memory runs out half way
    const ScopeExit always{thaw};
    if (targets.size() > 1) {
        frozen.reserve(targets.size());
        for (const ProcRef& t : targets) {
            if (t.pid == self || (critical == IfCritical::Refuse && facts::isVital(t.pid))) continue;
            DWORD err = 0;
            Handle h = openTarget(t, PROCESS_SUSPEND_RESUME, err);
            if (h && nt::ok(nt::NtSuspendProcess(h.get()))) frozen.push_back(std::move(h));
        }
    }
    int ended = 0;
    if (results) results->assign(targets.size(), ActionResult());
    const auto end = [&](size_t i) {
        ActionResult r = terminate(targets[i], critical);
        if (r.ok())
            ++ended;
        else if (results)
            (*results)[i] = std::move(r);
    };
    size_t own = targets.size();   // our own place in the list, if we are in it
    for (size_t i = 0; i < targets.size(); ++i) {
        if (targets[i].pid == self)
            own = i;
        else
            end(i);
    }
    thaw();
    if (own < targets.size()) end(own);   // last, with everything else done: this does not return
    return ended;
}

// ================================================================ suspending
ActionResult suspend(const ProcRef& target, IfCritical critical) {
    if (target.pid == GetCurrentProcessId())
        return failure(ActionFailure::Self, L"Task Warden cannot suspend itself: nothing would be left to resume it.");
    if (critical == IfCritical::Refuse && facts::isVital(target.pid))
        return criticalRefusal(L"Suspending it would freeze the system.");
    return withProcess(target, PROCESS_SUSPEND_RESUME, L"suspend", [](HANDLE h) {
        const nt::NTSTATUS st = nt::NtSuspendProcess(h);
        return nt::ok(st) ? ActionResult() : systemStatus(st);
    });
}

ActionResult resume(const ProcRef& target) {
    return withProcess(target, PROCESS_SUSPEND_RESUME, L"resume", [](HANDLE h) {
        const nt::NTSTATUS st = nt::NtResumeProcess(h);
        return nt::ok(st) ? ActionResult() : systemStatus(st);
    });
}

}   // namespace action

// ================================================================ restarting
namespace {
// What decides the rights a process runs with: who it is, how far it is trusted, where it runs.
struct TokenIdentity {
    std::wstring user;
    DWORD integrity = 0, session = 0;
    bool elevated = false;
    bool known = false;
    bool operator==(const TokenIdentity& o) const {
        return known && o.known && user == o.user && integrity == o.integrity && session == o.session &&
               elevated == o.elevated;
    }
};

TokenIdentity identityOf(HANDLE token) {
    TokenIdentity id;
    id.user = UserOfToken(token).text();
    DWORD len = 0;
    TOKEN_ELEVATION elevation{};
    id.known = !id.user.empty() && tokenIntegrity(token, &id.integrity) != Integrity::Unknown &&
               GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &len) &&
               GetTokenInformation(token, TokenSessionId, &id.session, sizeof(id.session), &len);
    id.elevated = elevation.TokenIsElevated != 0;
    return id;
}

// name=value pairs as the block CreateProcess takes (each ended by a zero, the block by another). Never
// empty: without a block the new process would get this program's environment.
std::wstring environmentBlock(const std::vector<EnvVar>& vars) {
    std::wstring block;
    for (const EnvVar& v : vars) {
        block += v.name + L"=" + v.value;   // (as readEnvironment gives them: a name each, and no zero in either)
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}
}   // namespace

namespace action {

ActionResult restart(const ProcRef& target, const std::wstring& program, const std::wstring& commandLine) {
    if (target.pid == GetCurrentProcessId()) return failure(ActionFailure::Self, L"That is Task Warden itself.");
    if (program.empty()) return failure(ActionFailure::Unsupported, L"Its program file is not known.");
    if (facts::isVital(target.pid)) return criticalRefusal(kIfEnded);
    // Held to the end, so that its number stays its own through all of this.
    DWORD err = 0;
    const Handle process = openTarget(target, PROCESS_QUERY_LIMITED_INFORMATION, err, true);
    if (!process) return refusal(target, err, L"restart");

    // Everything the new process needs is taken from the old one before that is ended. With a part of
    // the environment, or with this program's own, it would be another program under the same name.
    std::vector<EnvVar> env;
    std::wstring folder;
    const InspectResult read = readEnvironment(target, env, folder);
    if (read.failure == InspectFailure::Exited) return gone(target);
    if (read.failure == InspectFailure::AccessDenied) return refusal(target, ERROR_ACCESS_DENIED, L"restart");
    if (!read.ok() || !read.incomplete.empty()) {
        const std::wstring& why = read.ok() ? read.incomplete : read.message;
        return failure(ActionFailure::Other,
                       L"It was left running, because it could not be started again with the environment it has. " +
                           why,
                       read.systemError);
    }
    if (folder.empty()) folder = dirName(program);
    std::wstring environment = environmentBlock(env);

    Handle theirs, ours, copy;
    if (!OpenProcessToken(process.get(), TOKEN_QUERY | TOKEN_DUPLICATE, theirs.put())) {
        err = GetLastError();
        return failure(ActionFailure::Denied,
                       L"Its rights could not be read, so it cannot be started again with the same ones: " +
                           errorMessage(err),
                       err);
    }
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, ours.put())) return systemError(GetLastError());
    const bool sameRights = identityOf(theirs.get()) == identityOf(ours.get());
    if (!sameRights) {
        // It runs as someone else, or with more or less trust than Task Warden: the new process is
        // started with a copy of its token, which takes rights an administrator has.
        if (!DuplicateTokenEx(theirs.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary,
                              copy.put())) {
            err = GetLastError();
            return failure(
                ActionFailure::Denied,
                L"It runs with other rights than Task Warden, and they could not be copied to start it again: " +
                    errorMessage(err),
                err);
        }
        if (!enablePrivilege(SE_IMPERSONATE_NAME))
            return failure(ActionFailure::NeedsAdministrator, L"It runs with other rights than Task Warden; starting a "
                                                              L"program with those takes administrator rights.");
    }

    if (ActionResult ended = terminate(target, IfCritical::Refuse); !ended.ok()) return ended;
    // Two of them at once is not a restart: many programs allow one copy only, and the new one would go.
    if (!endedWithin(process.get(), kRestartWaitMs))
        return failure(ActionFailure::HalfDone,
                       format(L"It was ended, but had not gone after %u seconds, so it was not started again.",
                              kRestartWaitMs / 1000));

    // The program file is named separately: whatever the command line claims, this file is what runs.
    std::wstring line = commandLine.empty() ? L"\"" + program + L"\"" : commandLine, desktop = desktopForPrograms();
    ProgramStart how;
    how.program = program.c_str();
    how.commandLine = line.data();
    how.folder = folder.empty() ? nullptr : folder.c_str();
    how.environment = environment.data();
    how.desktop = desktop.empty() ? nullptr : desktop.data();
    err = startProgramAs(copy.get(), how);
    if (err != ERROR_SUCCESS)
        return failure(ActionFailure::HalfDone, L"It was ended, but could not be started again: " + errorMessage(err),
                       err);
    return {};
}

// ================================================================ priority, processors, efficiency, memory
ActionResult setPriority(const ProcRef& target, u32 priorityClass) {
    return withProcess(target, PROCESS_SET_INFORMATION, L"change", [&](HANDLE h) {
        return SetPriorityClass(h, priorityClass) ? ActionResult() : systemError(GetLastError());
    });
}

namespace {
bool processorsAreGrouped(ActionResult& why) {
    if (GetActiveProcessorGroupCount() <= 1) return false;
    why = failure(ActionFailure::Unsupported,
                  L"Windows divides the processors of this computer into groups; Task Warden cannot choose among them "
                  L"for one program.",
                  ERROR_NOT_SUPPORTED);
    return true;
}
}   // namespace

ActionResult affinity(const ProcRef& target, u64& processMask, u64& systemMask) {
    ActionResult grouped;
    if (processorsAreGrouped(grouped)) return grouped;
    return withProcess(target, PROCESS_QUERY_LIMITED_INFORMATION, L"inspect", [&](HANDLE h) {
        DWORD_PTR process = 0, system = 0;
        if (!GetProcessAffinityMask(h, &process, &system)) return systemError(GetLastError());
        processMask = process;
        systemMask = system;
        return ActionResult();
    });
}

ActionResult setAffinity(const ProcRef& target, u64 mask) {
    ActionResult grouped;
    if (processorsAreGrouped(grouped)) return grouped;
    return withProcess(target, PROCESS_SET_INFORMATION, L"change", [&](HANDLE h) {
        return SetProcessAffinityMask(h, static_cast<DWORD_PTR>(mask)) ? ActionResult() : systemError(GetLastError());
    });
}

namespace {
// The priority a program had before efficiency mode was switched on from here, so that switching it off
// can give it back. The last few dozen are remembered, for as long as this program runs.
class PriorityMemory {
public:
    void remember(const ProcRef& who, u32 priorityClass) {
        std::lock_guard lk(mu_);
        std::erase_if(entries_, [&](const Entry& e) { return e.who.pid == who.pid; });
        if (entries_.size() >= kMost) entries_.erase(entries_.begin());
        entries_.push_back({who, priorityClass});
    }
    u32 take(const ProcRef& who) {   // 0: not known
        std::lock_guard lk(mu_);
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.who == who; });
        if (it == entries_.end()) return 0;
        const u32 priorityClass = it->priorityClass;
        entries_.erase(it);
        return priorityClass;
    }

private:
    static constexpr size_t kMost = 64;
    struct Entry {
        ProcRef who;
        u32 priorityClass;
    };
    std::mutex mu_;
    std::vector<Entry> entries_;
};
PriorityMemory g_beforeEfficiency;
}   // namespace

ActionResult setEfficiencyMode(const ProcRef& target, bool on) {
    return withProcess(target, PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, L"change", [&](HANDLE h) {
        PROCESS_POWER_THROTTLING_STATE before{};
        before.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        const bool canGoBack = GetProcessInformation(h, ProcessPowerThrottling, &before, sizeof(before)) != 0;
        // On: slow processor time, whatever Windows would choose. Off: Windows chooses again (naming
        // the setting without asking for it would forbid slow processor time instead).
        PROCESS_POWER_THROTTLING_STATE wanted{};
        wanted.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        wanted.ControlMask = wanted.StateMask = on ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
        if (!SetProcessInformation(h, ProcessPowerThrottling, &wanted, sizeof(wanted)))
            return systemError(GetLastError());

        // Task Manager pairs this with idle priority; do the same so both tools agree. Off gives
        // back what was there before - unless the priority has been changed since: then it stays.
        const u32 current = GetPriorityClass(h);
        u32 priority = 0;
        if (on)
            priority = IDLE_PRIORITY_CLASS;
        else if (const u32 remembered = g_beforeEfficiency.take(target); current == IDLE_PRIORITY_CLASS)
            priority = remembered ? remembered : NORMAL_PRIORITY_CLASS;
        if (priority && priority != current && !SetPriorityClass(h, priority)) {
            const DWORD err = GetLastError();
            if (!canGoBack || !SetProcessInformation(h, ProcessPowerThrottling, &before, sizeof(before)))
                return failure(ActionFailure::HalfDone,
                               L"Its processor time was changed, but not its priority: " + errorMessage(err), err);
            return systemError(err);
        }
        if (on && current && current != IDLE_PRIORITY_CLASS) g_beforeEfficiency.remember(target, current);
        return ActionResult();
    });
}

ActionResult trimWorkingSet(const ProcRef& target) {
    return withProcess(target, PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, L"trim",
                       [](HANDLE h) { return K32EmptyWorkingSet(h) ? ActionResult() : systemError(GetLastError()); });
}

// ================================================================ memory dumps
namespace {
// Whether a process has more rights than the user's own ordinary programs, or belongs to somebody else.
bool holdsMoreThanTheUser(HANDLE process) {
    Handle token, own;
    if (!OpenProcessToken(process, TOKEN_QUERY, token.put()) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, own.put()))
        return true;
    const UserOfToken they(token.get()), me(own.get());
    const Integrity level = tokenIntegrity(token.get());
    return !they.get() || !me.get() || !EqualSid(they.get(), me.get()) || level == Integrity::Unknown ||
           level > Integrity::Medium;
}

// The error MiniDumpWriteDump leaves is an HRESULT, usually one that wraps a Windows error.
DWORD dumpError() {
    const DWORD err = GetLastError();
    return HRESULT_FACILITY(err) == FACILITY_WIN32 && FAILED(static_cast<HRESULT>(err)) ? HRESULT_CODE(err) : err;
}
}   // namespace

ActionResult writeDump(const ProcRef& target, const std::wstring& file, bool fullMemory, std::wstring* note) {
    if (note) note->clear();
    // A dump is written while the process is stopped; this one would have to write it itself.
    if (target.pid == GetCurrentProcessId())
        return failure(ActionFailure::Self, L"Task Warden cannot write a dump of itself. Another copy of it can.");
    if (!haveDll(L"dbghelp.dll"))
        return failure(ActionFailure::Unsupported,
                       L"The Windows debugging library (dbghelp.dll) is not available, so dumps cannot be written.");
    return withProcess(
        target, PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, L"read", [&](HANDLE h) {
            // Written beside its destination under a name nobody else has, and moved there when complete.
            const std::wstring unique = randomName();
            const std::wstring part = longPath(
                file + L"." + (unique.empty() ? format(L"%u-%llu", GetCurrentProcessId(), GetTickCount64()) : unique) +
                L".tmp");
            SECURITY_ATTRIBUTES security{};
            security.nLength = sizeof(security);
            PSECURITY_DESCRIPTOR closed = nullptr;
            const ScopeExit freeDescriptor{[&] {
                if (closed) LocalFree(closed);
            }};
            const bool guarded = isElevated() && holdsMoreThanTheUser(h);
            if (guarded) {
                // Owned by and open to administrators, and open to Windows: to nobody else.
                if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)",
                                                                          SDDL_REVISION_1, &closed, nullptr))
                    return systemError(GetLastError());
                security.lpSecurityDescriptor = closed;
            }
            Handle out(CreateFileW(part.c_str(), GENERIC_WRITE, 0, guarded ? &security : nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!out) return systemError(GetLastError());

            const int type =
                fullMemory ? (MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithUnloadedModules |
                              MiniDumpWithFullMemoryInfo | MiniDumpWithThreadInfo | MiniDumpWithTokenInformation)
                           : (MiniDumpNormal | MiniDumpWithDataSegs | MiniDumpWithHandleData |
                              MiniDumpWithUnloadedModules | MiniDumpWithThreadInfo | MiniDumpWithProcessThreadData);
            DWORD err = ERROR_SUCCESS;
            {
                static std::mutex oneAtATime;   // the debugging library is not made for two threads
                std::lock_guard lk(oneAtATime);
                if (!MiniDumpWriteDump(h, target.pid, out.get(), static_cast<MINIDUMP_TYPE>(type), nullptr, nullptr,
                                       nullptr)) {
                    err = dumpError();
                    if (!err) err = ERROR_GEN_FAILURE;
                }
            }
            out.reset();
            if (!err && !MoveFileExW(part.c_str(), longPath(file).c_str(), MOVEFILE_REPLACE_EXISTING))
                err = GetLastError();
            if (err) {
                DeleteFileW(part.c_str());
                return systemError(err);
            }
            if (note) {
                bool wow64 = false;
                facts::architectureOf(h, wow64);
                if (wow64)
                    *note = L"This is a 32-bit program, and the dump shows it the way 64-bit Windows sees it. "
                            L"In WinDbg, \"!wow64exts.sw\" switches to the program's own code and stacks.";
                if (guarded)
                    *note +=
                        std::wstring(note->empty() ? L"" : L" ") +
                        L"The file can be read by administrators only, because the program has more rights than yours.";
            }
            return ActionResult();
        });
}

// ================================================================ windows
CloseRequest closeWindows(const ProcRef& target) {
    CloseRequest request;
    // Held open for the duration: the windows found below by process number are this process's.
    DWORD err = 0;
    const Handle hold = openTarget(target, PROCESS_QUERY_LIMITED_INFORMATION, err);
    if (!hold) {
        request.result = refusal(target, err, L"close");
        return request;
    }
    DWORD refusedWith = 0;
    const WindowReach reach = onWindowDesktop([&] {
        for (HWND w : windowsOfProcess(target.pid, WindowSet::App)) {
            if (PostMessageW(w, WM_CLOSE, 0, 0)) {
                ++request.asked;
            } else {
                refusedWith = GetLastError();
                ++request.refused;
            }
        }
    });
    if (reach != WindowReach::Ran) {
        request.result = desktopOutOfReach();
    } else if (request.refused && !request.asked) {
        request.result =
            refusedWith == ERROR_ACCESS_DENIED
                ? failure(ActionFailure::NeedsAdministrator,
                          L"Windows did not pass the request on: the program has more rights than Task Warden.",
                          refusedWith)
                : systemError(refusedWith);
    }
    return request;
}

namespace {
// On a thread that sees the user's windows, with the process `pid` stands for held open.
ActionResult actOnWindow(HWND hwnd, u32 pid, WindowAction what) {
    DWORD owner = 0;
    if (!IsWindow(hwnd) || !GetWindowThreadProcessId(hwnd, &owner) || owner != pid)
        return failure(ActionFailure::Gone, L"That window has closed.", ERROR_INVALID_WINDOW_HANDLE);
    BOOL done = FALSE;
    SetLastError(ERROR_SUCCESS);
    switch (what) {
        case WindowAction::ToFront:
            if (IsIconic(hwnd)) ShowWindowAsync(hwnd, SW_RESTORE);
            done = SetForegroundWindow(hwnd);
            break;
        case WindowAction::Minimize: done = ShowWindowAsync(hwnd, SW_MINIMIZE); break;
        case WindowAction::Close: done = PostMessageW(hwnd, WM_CLOSE, 0, 0); break;
    }
    if (done) return {};
    const DWORD err = GetLastError();
    // Windows does not let a program send anything to the windows of one with more rights.
    if (err == ERROR_ACCESS_DENIED && !isElevated())
        return failure(
            ActionFailure::NeedsAdministrator,
            L"It belongs to a program that runs as administrator. Restart Task Warden as administrator to do this.",
            err);
    return err ? systemError(err) : failure(ActionFailure::Other, L"Windows did not allow it.");
}
}   // namespace

ActionResult window(HWND hwnd, const ProcRef& owner, WindowAction what) {
    if (!haveDll(L"user32.dll"))
        return failure(ActionFailure::Unsupported, L"Windows' window manager is not available.", ERROR_MOD_NOT_FOUND);
    // Held open for the duration, so that its number stays its own. One that may not be opened at all is
    // at least compared with the kernel's list.
    DWORD err = 0;
    const Handle hold = openTarget(owner, PROCESS_QUERY_LIMITED_INFORMATION, err);
    if (!hold &&
        (err != ERROR_ACCESS_DENIED || (owner.created && facts::creationTimeFromList(owner.pid) != owner.created)))
        return gone(owner);
    ActionResult result;
    if (onWindowDesktop([&] { result = actOnWindow(hwnd, owner.pid, what); }) != WindowReach::Ran)
        return desktopOutOfReach();
    return result;
}

bool bringToFront(const ProcRef& target) {
    if (!windowDesktop().empty()) return false;   // on the rescue screen there is no front to bring it to
    DWORD err = 0;
    // (its number stays its own meanwhile)
    const Handle hold = openTarget(target, PROCESS_QUERY_LIMITED_INFORMATION, err);
    if (!hold) return false;
    const std::vector<HWND> windows = windowsOfProcess(target.pid, WindowSet::App, 1);
    if (windows.empty()) return false;
    const HWND top = GetAncestor(windows.front(), GA_ROOT);
    if (IsIconic(top)) ShowWindowAsync(top, SW_RESTORE);
    return SetForegroundWindow(top) != 0;
}

// ================================================================ threads
ActionResult terminateThread(const ThreadRef& target) {
    return withThread(target, THREAD_TERMINATE, L"end", true,
                      [](HANDLE h) { return endThread(h, 1) ? ActionResult() : systemError(GetLastError()); });
}

ActionResult suspendThread(const ThreadRef& target) {
    return withThread(target, THREAD_SUSPEND_RESUME, L"suspend", true, [](HANDLE h) {
        return SuspendThread(h) != static_cast<DWORD>(-1) ? ActionResult() : systemError(GetLastError());
    });
}

ActionResult resumeThread(const ThreadRef& target) {
    return withThread(target, THREAD_SUSPEND_RESUME, L"resume", false, [](HANDLE h) {
        return ResumeThread(h) != static_cast<DWORD>(-1) ? ActionResult() : systemError(GetLastError());
    });
}

}   // namespace action

// ================================================================ text only
int terminateProcesses(const std::vector<ProcRef>& targets, std::vector<std::wstring>* errors) {
    std::vector<ActionResult> results;
    const int ended = action::terminateAll(targets, action::IfCritical::GoAhead, errors ? &results : nullptr);
    if (errors) {
        errors->clear();
        for (ActionResult& r : results)
            errors->push_back(std::move(r.text));
    }
    return ended;
}

bool getProcessAffinity(const ProcRef& target, u64& processMask, u64& systemMask) {
    const ActionResult r = action::affinity(target, processMask, systemMask);
    if (!r.ok()) SetLastError(r.error);
    return r.ok();
}

}   // namespace tw
