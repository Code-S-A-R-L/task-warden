// The handle scan (one process, or all of them), and closing a handle in another process.
#include "core/procdetail_names.h"
#include "core/process_facts.h"

namespace tw {

namespace procdetail {
const nt::SystemHandleInfoEx* systemHandles(std::vector<u8>& buf, size_t& count, InspectResult& r) {
    size_t valid = 0;
    const NTSTATUS st = nt::querySystemInfo(nt::SystemExtendedHandleInformation, buf, &valid);
    if (!nt::ok(st)) {
        failStatus(r, st);
        return nullptr;
    }
    const auto* info = reinterpret_cast<const nt::SystemHandleInfoEx*>(buf.data());
    const size_t header = offsetof(nt::SystemHandleInfoEx, Handles);
    count = valid < header
                ? 0
                : std::min<size_t>(info->NumberOfHandles, (valid - header) / sizeof(nt::SystemHandleEntryEx));
    return info;
}
}   // namespace procdetail

namespace {
using namespace procdetail;

constexpr size_t kHandleTableBytes = 0x8000;   // room for about 800 handles
constexpr int kHandleTableAttempts = 10;       // each a quarter larger: the table can grow meanwhile

// The handle table of one process (needs PROCESS_QUERY_INFORMATION); far cheaper than the list of
// the whole system. Carries no object addresses.
const nt::ProcessHandleSnapshot* processHandles(HANDLE process, std::vector<u8>& buf, size_t& count) {
    if (buf.size() < kHandleTableBytes) buf.resize(kHandleTableBytes);
    for (int attempt = 0; attempt < kHandleTableAttempts; ++attempt) {
        ULONG need = 0;
        const NTSTATUS st =
            nt::NtQueryInformationProcess(process, nt::ProcessHandleInformation, buf.data(), (ULONG)buf.size(), &need);
        if (nt::bufferTooSmall(st)) {
            buf.resize(std::max<size_t>(need, buf.size()) + buf.size() / 4 + 0x1000);
            continue;
        }
        if (!nt::ok(st)) return nullptr;
        const auto* info = reinterpret_cast<const nt::ProcessHandleSnapshot*>(buf.data());
        const size_t valid = need && need <= buf.size() ? need : buf.size(),
                     header = offsetof(nt::ProcessHandleSnapshot, Handles);
        count = valid < header
                    ? 0
                    : std::min<size_t>(info->NumberOfHandles, (valid - header) / sizeof(nt::ProcessHandleEntry));
        return info;
    }
    return nullptr;
}

// ================================================================ the scan
enum class Kind : u8 { Unknown, Generic, Nameless, File, Key, Process, Thread, Token };

Kind kindOfType(std::wstring_view type) {
    if (type.empty()) return Kind::Unknown;
    if (type == L"File") return Kind::File;
    if (type == L"Key") return Kind::Key;
    if (type == L"Process") return Kind::Process;
    if (type == L"Thread") return Kind::Thread;
    if (type == L"Token") return Kind::Token;
    // Types that cannot carry a name (EtwRegistration cannot even be duplicated): skip the round trip.
    if (type == L"EtwRegistration" || type == L"WaitCompletionPacket" || type == L"TpWorkerFactory" ||
        type == L"IRTimer")
        return Kind::Nameless;
    return Kind::Generic;
}

// \REGISTRY\MACHINE\x -> HKLM\x, \REGISTRY\USER\<sid>\x -> HKCU\x (`ownSid`) or HKU\<sid>\x.
std::wstring registryPathToWin32(std::wstring_view ntPath, const std::wstring& ownSid) {
    constexpr std::wstring_view root = L"\\REGISTRY";
    if (!startsWithI(ntPath, root)) return std::wstring(ntPath);
    std::wstring_view rest = ntPath.substr(root.size());
    const auto take = [&](std::wstring_view prefix) {
        if (!startsWithI(rest, prefix) || (rest.size() > prefix.size() && rest[prefix.size()] != L'\\')) return false;
        rest.remove_prefix(prefix.size());
        return true;
    };
    if (take(L"\\MACHINE")) return L"HKLM" + std::wstring(rest);
    if (take(L"\\USER")) {
        if (!ownSid.empty() && rest.size() > ownSid.size() && rest[0] == L'\\' && startsWithI(rest.substr(1), ownSid)) {
            const std::wstring_view tail = rest.substr(1 + ownSid.size());
            constexpr std::wstring_view classes = L"_Classes";
            if (tail.empty() || tail[0] == L'\\') return L"HKCU" + std::wstring(tail);
            if (startsWithI(tail, classes) && (tail.size() == classes.size() || tail[classes.size()] == L'\\'))
                return L"HKCU\\Software\\Classes" + std::wstring(tail.substr(classes.size()));
        }
        return L"HKU" + std::wstring(rest);
    }
    return std::wstring(ntPath);
}

struct RawHandle {
    u64 handle = 0;
    u64 object = 0;
    u32 pid = 0;
    u32 access = 0;
    u32 typeIndex = 0;
};

class HandleScan {
public:
    explicit HandleScan(const HandleScanParts& parts)
        : table_(parts.types), resolver_(parts.hung, parts.timings, parts.query) {
        types_ = table_->names();
        types_.resize(kTypeLimit);
        types_[0].clear();   // index 0 stands for "not known"
        kinds_.reserve(kTypeLimit);
        for (const auto& t : types_)
            kinds_.push_back(kindOfType(t));
    }

    bool run(const HandleQuery& q, std::vector<HandleInfo>& out, InspectResult& r) {
        if (!(q.pid ? oneProcess(q, out, r) : everyProcess(q, out, r))) return false;
        if (unopened_) {
            r.incomplete =
                (unopened_ == 1 ? std::wstring(L"One process") : format(L"%zu processes", unopened_)) +
                L" may not be opened, so " +
                (wantsNames(q) ? L"nothing of what is open there is listed" : L"the handles there have no names here") +
                (isElevated() ? L"." : L". With administrator rights most of them can be.");
        }
        if (unanswered_)
            r.incomplete +=
                (r.incomplete.empty() ? L"" : L" ") +
                (unanswered_ == 1 ? std::wstring(L"The name of one handle")
                                  : format(L"The names of %zu handles", unanswered_)) +
                L" could not be read: a program is waiting for data on it, and Windows does not answer meanwhile.";
        return true;
    }

private:
    static bool wantsNames(const HandleQuery& q) { return q.namedOnly || !q.nameContains.empty(); }

    static RawHandle fromSystem(const nt::SystemHandleEntryEx& e) {
        return RawHandle{e.HandleValue, (u64)(ULONG_PTR)e.Object, (u32)e.UniqueProcessId, e.GrantedAccess,
                         e.ObjectTypeIndex};
    }

    // One process: its own handle table is far cheaper to fetch than the system-wide list. Only the
    // latter has object addresses though, and those are only disclosed to elevated callers.
    bool oneProcess(const HandleQuery& q, std::vector<HandleInfo>& out, InspectResult& r) {
        Handle process;
        if (q.pid != selfPid_) {
            process = openInspected(ProcRef(q.pid, q.created), PROCESS_DUP_HANDLE | PROCESS_QUERY_INFORMATION,
                                    PROCESS_DUP_HANDLE, r);
            if (!process) return false;
        }
        const HANDLE source = process ? process.get() : self_;
        sourceCreated_ = q.created ? q.created : facts::creationTime(source);
        if (!sourceCreated_ && loadProcesses()) {   // a handle that may not ask; the id stays its own while we hold it
            if (const auto it = processes_.find(q.pid); it != processes_.end()) sourceCreated_ = it->second.created;
        }
        const auto always = [&](u32) {
            return Source{source, true};
        };

        std::vector<u8> buffer;
        size_t count = 0;
        if (!haveSecurityDll() || !isElevated()) {
            if (const nt::ProcessHandleSnapshot* table = processHandles(source, buffer, count)) {
                return scan(q, out, r, count, always, [&](size_t i) {
                    const nt::ProcessHandleEntry& e = table->Handles[i];
                    return RawHandle{(u64)(ULONG_PTR)e.HandleValue, 0, q.pid, e.GrantedAccess, e.ObjectTypeIndex};
                });
            }
        }
        const nt::SystemHandleInfoEx* info = systemHandles(buffer, count, r);
        if (!info) return hasExited(source) ? failExited(r) : false;
        std::vector<size_t> mine;
        for (size_t i = 0; i < count; ++i)
            if (info->Handles[i].UniqueProcessId == q.pid) mine.push_back(i);
        return scan(q, out, r, mine.size(), always, [&](size_t i) { return fromSystem(info->Handles[mine[i]]); });
    }

    bool everyProcess(const HandleQuery& q, std::vector<HandleInfo>& out, InspectResult& r) {
        // The processes come before the handles. A process id in the handle list is then only
        // believed when the process that has it now is the one that had it before: so it had it in
        // between as well, and the handles are its own.
        if (!loadProcesses()) return fail(r, InspectFailure::Other, L"The list of processes could not be read.");
        std::vector<u8> buffer;
        size_t count = 0;
        const nt::SystemHandleInfoEx* info = systemHandles(buffer, count, r);
        if (!info) return false;
        // Group by process so each one is opened exactly once.
        std::vector<size_t> order(count);
        for (size_t i = 0; i < count; ++i)
            order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return info->Handles[a].UniqueProcessId < info->Handles[b].UniqueProcessId;
        });
        Handle opened;
        Source source;
        u32 sourcePid = 0;
        bool haveSource = false;
        return scan(
            q, out, r, count,
            [&](u32 pid) {
                if (!haveSource || pid != sourcePid) source = openSource(pid, opened);
                haveSource = true;
                sourcePid = pid;
                return source;
            },
            [&](size_t i) { return fromSystem(info->Handles[order[i]]); });
    }

    // Where the handles of a process are copied from.
    struct Source {
        HANDLE process = nullptr;   // null: it may not be opened, so its handles stay without names
        bool current = false;       // false: another process than the one listed; its handles are nobody's any more
    };
    Source openSource(u32 pid, Handle& opened) {
        opened.reset();
        const auto it = processes_.find(pid);
        // started while the lists were taken: whose handles these are cannot be told
        if (it == processes_.end()) return {};
        sourceCreated_ = it->second.created;
        if (pid == selfPid_) return {self_, true};
        opened.reset(OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!opened && GetLastError() == ERROR_ACCESS_DENIED) opened.reset(OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid));
        if (!opened) {
            const bool refused = GetLastError() == ERROR_ACCESS_DENIED;   // (otherwise it has ended since)
            if (refused) ++unopened_;
            return {nullptr, refused};
        }
        return {opened.get(), isSameProcess(opened.get(), ProcRef(pid, sourceCreated_))};
    }

    // `sourceOf(pid)` gives the process to copy from, `get(i)` the i-th handle, grouped by process.
    template <class SourceOf, class Get>
    bool scan(const HandleQuery& q, std::vector<HandleInfo>& out, InspectResult& r, size_t total, SourceOf&& sourceOf,
              Get&& get) {
        constexpr size_t kPollEvery = 128;   // handles between two looks at `cancelled`
        const bool needName = wantsNames(q);
        const auto cancelled = [&] {
            return q.cancelled && q.cancelled();
        };
        const auto giveUp = [&] {
            out.clear();
            return fail(r, InspectFailure::Cancelled, L"Cancelled.");
        };

        for (size_t i = 0; i < total; ++i) {
            if (i % kPollEvery == 0) {
                if (cancelled()) return giveUp();
                if (q.progress) q.progress(i, total);
            }
            const RawHandle h = get(i);
            const Source source = sourceOf(h.pid);
            if (!source.current || (!source.process && needName)) continue;

            HandleInfo hi;
            hi.pid = h.pid;
            hi.created = sourceCreated_;
            hi.handle = h.handle;
            hi.object = h.object;
            hi.access = h.access;
            u32 type = h.typeIndex < kTypeLimit ? h.typeIndex : 0;
            const bool parked = source.process && !nameInto(source.process, h, out.size(), type, hi);
            if (parked) {
                if (cancelled()) return giveUp();   // the grace period may add up; stay responsive
            } else {
                if (hi.name.empty() && needName) continue;
                if (!q.nameContains.empty() && !containsI(hi.name, q.nameContains)) continue;
            }
            hi.typeIndex = type;
            hi.type = types_[type].empty() ? format(L"Type %u", h.typeIndex) : types_[type];
            out.push_back(std::move(hi));   // for a parked query this is a placeholder, see below
        }

        // Late answers: fill in the placeholders, then drop those that still fail the filter.
        std::vector<size_t> drop;
        resolver_.settle([&](size_t index, std::optional<std::wstring> answer) {
            if (!answer) ++unanswered_;
            std::wstring name = answer && !answer->empty() ? ntPathToDos(*answer) : std::wstring();
            const bool keep =
                !(name.empty() && needName) && (q.nameContains.empty() || containsI(name, q.nameContains));
            if (keep)
                out[index].name = std::move(name);
            else
                drop.push_back(index);
        });
        if (!drop.empty()) {
            size_t write = drop[0], next = 0;
            for (size_t read = drop[0]; read < out.size(); ++read) {
                if (next < drop.size() && drop[next] == read)
                    ++next;
                else
                    out[write++] = std::move(out[read]);
            }
            out.resize(write);
        }
        if (cancelled()) return giveUp();
        if (q.progress) q.progress(total, total);
        return true;
    }

    bool loadProcesses() {
        if (!processes_.empty()) return true;
        forEachProcess([&](const nt::SystemProcessInfo& p, std::wstring_view image) {
            const u32 pid = pidOf(p);
            processes_[pid] =
                Listed{image.empty() ? systemProcessName(pid) : std::wstring(image), (u64)p.CreateTime.QuadPart};
        });
        return !processes_.empty();
    }

    std::wstring processLabel(u32 pid, HANDLE process) {
        loadProcesses();
        std::wstring image;
        if (const auto it = processes_.find(pid); it != processes_.end())
            image = it->second.name;
        else
            image = process ? processImageName(process) : processImageName(pid);   // started after the list was read
        if (image.empty()) image = process && !hasExited(process) ? L"<unknown>" : L"<exited>";
        return format(L"%s (%u)", image.c_str(), pid);
    }

    // What the object behind a duplicate really is; learns types the table did not have. 0 if unknown.
    u32 typeIndexOf(HANDLE handle) {
        const u32 index = objectTypeIndex(handle);
        if (!index || index >= kTypeLimit) return 0;
        if (kinds_[index] == Kind::Unknown) {
            std::wstring name;
            if (!objectTypeIndex(handle, &name) || name.empty()) return 0;
            kinds_[index] = kindOfType(name);
            table_->remember(index, name);
            types_[index] = std::move(name);
        }
        return index;
    }

    // Whether the name of what may be a file can be asked for now. Counts those it cannot be.
    bool mayAskFile(const HungKey& key) {
        if (resolver_.mayAsk(key) && resolver_.ensureWorker()) return true;
        ++unanswered_;
        return false;
    }

    // Fills in the name of one handle, and what else its kind has to say. `type` comes in as the
    // type index in the list and is corrected when the handle value has since been recycled for
    // another kind of object. False when the query has been parked: the name then arrives in
    // settle(), for the result at `outIndex`.
    bool nameInto(HANDLE source, const RawHandle& h, size_t outIndex, u32& type, HandleInfo& hi) {
        const Kind expected = kinds_[type];
        if (expected == Kind::Nameless) return true;
        const HungKey key{h.pid, h.access, sourceCreated_, h.handle};
        // (before there is a duplicate that would have to be closed)
        if (expected == Kind::File && !mayAskFile(key)) return true;

        // Ask for the access the label needs; a handle that cannot grant it still gets a bare duplicate.
        ACCESS_MASK wanted = 0;
        if (expected == Kind::Process)
            wanted = PROCESS_QUERY_LIMITED_INFORMATION;
        else if (expected == Kind::Thread)
            wanted = THREAD_QUERY_LIMITED_INFORMATION;
        else if (expected == Kind::Token)
            wanted = TOKEN_QUERY;
        Duplicate dup(source, h.handle, wanted);
        if (!dup && wanted) dup = Duplicate(source, h.handle, 0);
        if (!dup) return true;

        // The list is already history: the value may now stand for a different object. Only what the
        // duplicate really is decides whether its name may be queried on this thread; a file (or
        // anything we cannot identify) goes to the watchdog, which also closes it.
        const u32 actual = typeIndexOf(dup.get());
        if (actual) type = actual;
        const Kind kind = kinds_[actual];
        if (kind == Kind::File || kind == Kind::Unknown) {
            if (expected != Kind::File && !mayAskFile(key)) return true;
            if (resolver_.query(std::move(dup), key, outIndex, hi.name) == FileNameResolver::Result::Parked)
                return false;
            if (!hi.name.empty()) hi.name = ntPathToDos(hi.name);
            return true;
        }
        dup.setHarmless();

        switch (kind) {
            case Kind::Process:
                hi.targetPid = GetProcessId(dup.get());
                if (hi.targetPid) hi.name = processLabel(hi.targetPid, dup.get());
                break;
            case Kind::Thread:
                hi.targetTid = GetThreadId(dup.get());
                hi.targetPid = hi.targetTid ? GetProcessIdOfThread(dup.get()) : 0;
                if (hi.targetPid) hi.name = processLabel(hi.targetPid, nullptr) + format(L": %u", hi.targetTid);
                break;
            case Kind::Token: {
                if (!haveSecurityDll()) break;
                const UserOfToken user(dup.get());
                if (!user.get()) break;
                hi.name = accountName(user.get());
                TOKEN_STATISTICS stats{};
                if (tokenValue(dup.get(), TokenStatistics, stats)) {
                    hi.targetLogon = (u64)(u32)stats.AuthenticationId.HighPart << 32 | stats.AuthenticationId.LowPart;
                    hi.name += format(L":%llx", hi.targetLogon);
                }
                break;
            }
            case Kind::Key: hi.name = registryPathToWin32(rawName(dup.get()), ownSid_); break;
            case Kind::Nameless: break;
            default: hi.name = rawName(dup.get()); break;
        }
        return true;
    }

    std::wstring rawName(HANDLE h) {
        return nt::ok(queryObjectName(h, nameBuf_)) ? std::wstring(objectNameIn(nameBuf_)) : std::wstring();
    }

    struct Listed {
        std::wstring name;
        u64 created = 0;
    };
    const u32 selfPid_ = GetCurrentProcessId();
    const HANDLE self_ = GetCurrentProcess();
    const std::wstring ownSid_ = haveSecurityDll() ? ownUserSid() : std::wstring();
    const std::shared_ptr<TypeTable> table_;
    std::vector<std::wstring> types_;   // by type index, kTypeLimit of each
    std::vector<Kind> kinds_;
    std::vector<u8> nameBuf_;
    FileNameResolver resolver_;
    std::unordered_map<u32, Listed> processes_;
    u64 sourceCreated_ = 0;   // creation time of the process whose handles are being looked at
    size_t unanswered_ = 0;   // names that were not to be had because a file is busy
    size_t unopened_ = 0;     // processes that may not be opened (in a search through all of them)
};

// ================================================================ closing a handle elsewhere
// Closes a handle in another process on a thread of its own. Closing the last handle of a synchronous
// file object waits, uninterruptibly, for any I/O still pending on it (a blocked pipe read never ends),
// and no caller should be stuck in that.
struct RemoteClose {
    Handle process;   // empty: our own process
    u64 handle = 0;
    NTSTATUS status = 0;
    Handle sourceClosed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};   // `status` is valid
    Handle released{CreateEventW(nullptr, TRUE, FALSE, nullptr)};       // the object has been let go as well

    static void run(RemoteClose& c) {
        const HANDLE source = c.process ? c.process.get() : GetCurrentProcess();
        // Hold the object across the close so the target's handle is not the last one: the handle then
        // goes away at once and any waiting is left to our own final close below.
        HANDLE keep = nullptr;
        nt::NtDuplicateObject(source, (HANDLE)(ULONG_PTR)c.handle, GetCurrentProcess(), &keep, 0, 0, 0);
        c.status =
            nt::NtDuplicateObject(source, (HANDLE)(ULONG_PTR)c.handle, nullptr, nullptr, 0, 0, DUPLICATE_CLOSE_SOURCE);
        SetEvent(c.sourceClosed.get());
        if (keep) CloseHandle(keep);
        SetEvent(c.released.get());
    }
};

constexpr DWORD kCloseTimeoutMs = 3000;     // for the handle to disappear from the target
constexpr DWORD kReleaseTimeoutMs = 1000;   // extra patience for the object itself (so a file is unlocked on return)

// Whether the value still stands for the handle that was listed. The kernel reports success even
// when the source refuses to close a protected handle, so that is looked at here as well.
bool stillAsListed(HANDLE process, u32 pid, const HandleInfo& listed, InspectResult& r) {
    std::vector<u8> buffer;
    size_t count = 0;
    bool found = false, same = false;
    ULONG attributes = 0;
    const auto compare = [&](u32 access, u32 typeIndex, u64 object, ULONG handleAttributes) {
        found = true;
        attributes = handleAttributes;
        same = access == listed.access && (!listed.typeIndex || typeIndex == listed.typeIndex) &&
               (!listed.object || !object || object == listed.object);
    };
    if (const nt::ProcessHandleSnapshot* table = processHandles(process, buffer, count)) {
        for (size_t i = 0; i < count && !found; ++i) {
            const nt::ProcessHandleEntry& e = table->Handles[i];
            if ((u64)(ULONG_PTR)e.HandleValue == listed.handle)
                compare(e.GrantedAccess, e.ObjectTypeIndex, 0, e.HandleAttributes);
        }
    }
    // The table of the process has no object addresses. Where the list has one, the system-wide list must confirm it.
    if (!count || (found && same && listed.object)) {
        InspectResult ignored;
        const nt::SystemHandleInfoEx* info = systemHandles(buffer, count, ignored);
        if (!info)
            return fail(r, InspectFailure::NotAvailable,
                        L"The handles of that process could not be read, so there is no telling what the number stands "
                        L"for now. Nothing was closed.");
        found = false;
        for (size_t i = 0; i < count && !found; ++i) {
            const nt::SystemHandleEntryEx& e = info->Handles[i];
            if (e.UniqueProcessId == pid && e.HandleValue == listed.handle)
                compare(e.GrantedAccess, e.ObjectTypeIndex, (u64)(ULONG_PTR)e.Object, e.HandleAttributes);
        }
    }
    if (!found) return fail(r, InspectFailure::Exited, L"The handle is no longer open in that process.");
    if (!same)
        return fail(r, InspectFailure::Exited,
                    L"That handle has been closed, and its number now stands for something else. Nothing was closed.");
    if (attributes & nt::kObjProtectClose)
        return fail(r, InspectFailure::AccessDenied, L"The handle is protected from being closed.");
    return true;
}

bool closeListed(const ProcRef& target, const HandleInfo& listed, InspectResult& r) {
    const bool own = target.pid == GetCurrentProcessId();
    if (!own && facts::isVital(target.pid))
        return fail(r, InspectFailure::Refused,
                    L"Windows cannot run without this process, and closing one of its handles could stop the computer. "
                    L"Nothing was closed.");
    Handle opened;
    if (!own) {
        opened = openInspected(target, PROCESS_DUP_HANDLE | PROCESS_QUERY_INFORMATION, PROCESS_DUP_HANDLE, r);
        if (!opened) return false;
    } else if (!isSameProcess(GetCurrentProcess(), target)) {
        return failExited(r);   // the process that was listed had our number before us
    }
    if (!stillAsListed(own ? GetCurrentProcess() : opened.get(), target.pid, listed, r)) return false;

    auto job = std::make_shared<RemoteClose>();
    job->process = std::move(opened);
    job->handle = listed.handle;
    if (!job->sourceClosed || !job->released ||
        !startDetached<RemoteClose>(job, L"" TW_PRODUCT_NAME L" remote handle close", &RemoteClose::run))
        return fail(r, InspectFailure::OutOfMemory, L"Not enough resources to close the handle.");
    if (WaitForSingleObject(job->sourceClosed.get(), kCloseTimeoutMs) != WAIT_OBJECT_0)
        return fail(r, InspectFailure::Other,
                    L"The handle is busy with a pending I/O operation; it will close when that operation completes.");
    if (!nt::ok(job->status)) return failStatus(r, job->status);
    WaitForSingleObject(job->released.get(), kReleaseTimeoutMs);
    return true;
}

}   // namespace

InspectResult procdetail::enumHandlesWith(const HandleScanParts& parts, const HandleQuery& q,
                                          std::vector<HandleInfo>& out) {
    out.clear();
    InspectResult r = guarded([&](InspectResult& result) {
        HandleScan scan(parts);
        return scan.run(q, out, result);
    });
    if (!r) out.clear();
    return r;
}

InspectResult enumHandles(const HandleQuery& q, std::vector<HandleInfo>& out) {
    out.clear();
    return guarded([&](InspectResult& result) {
        result = procdetail::enumHandlesWith(procdetail::sharedScanParts(), q, out);
        return result.ok();
    });
}

InspectResult closeRemoteHandle(const ProcRef& target, const HandleInfo& listed) {
    return guarded([&](InspectResult& result) { return closeListed(target, listed, result); });
}

}   // namespace tw
