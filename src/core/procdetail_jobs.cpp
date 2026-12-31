// The name of the job object a process belongs to.
#include "core/procdetail_names.h"

namespace tw::procdetail {
namespace {

// There is no API that leads from a process to its job, so the name is found by probing the named job
// objects we can reach with IsProcessInJob. Where those live (process + handle value) comes from a
// system-wide handle list, which is expensive enough to share between calls for a while. Only the
// locations are kept: holding job handles open would change when kill-on-close jobs die.
//
// The lock is held only to look at or exchange what is shared, never while Windows is asked: the
// search takes a good part of a second, and two processes can be inspected at once.
class NamedJobs {
public:
    std::wstring nameFor(HANDLE process, const ProcRef& who) {
        const JobType jobs = jobType();
        if (!jobs.index) return {};
        const Key key{who.pid, who.created};
        std::shared_ptr<const List> list;
        {
            std::lock_guard lk(mu_);
            if (list_ && monotonicSeconds() - list_->made < kMaxAgeSeconds) {
                const auto it = answers_.find(key);
                if (it != answers_.end() && (!it->second.empty() || list_->jobCount == jobs.count)) return it->second;
                list = list_;
            }
        }
        std::wstring name = list ? probe(*list, process, jobs) : std::wstring();
        // Not in any job on the list. That settles it, unless there are other jobs by now.
        if (name.empty() && (!list || list->jobCount != jobs.count)) {
            list = newList(jobs);
            if (list) name = probe(*list, process, jobs);
        }
        std::lock_guard lk(mu_);
        if (list && list == list_ && answers_.size() < kMaxAnswers) answers_[key] = name;
        return name;
    }

private:
    struct Location {
        u32 pid;
        u64 handle;
    };
    struct List {
        std::vector<Location> locations;
        u32 jobCount = 0;   // job objects on the system when the list was made
        double made = 0;
    };
    struct JobType {
        u32 index = 0;   // how the kernel numbers the type; 0: it cannot be told
        u32 count = 0;   // job objects on the system
    };
    using Key = std::pair<u32, u64>;   // process id, creation time

    static constexpr double kMaxAgeSeconds = 30.0;
    static constexpr size_t kMaxLocations = 4096;   // any program can create named jobs, in any number
    static constexpr size_t kMaxAnswers = 4096;

    // A process whose handles are copied one after the other: opened once, also when that fails.
    class SourceProcess {
    public:
        HANDLE open(u32 pid) {
            if (!known_ || pid != pid_) handle_.reset(OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid));
            known_ = true;
            pid_ = pid;
            return handle_.get();
        }

    private:
        Handle handle_;
        u32 pid_ = 0;
        bool known_ = false;
    };

    // What the kernel says about a throwaway job object of our own.
    static JobType jobType() {
        const Handle sample(CreateJobObjectW(nullptr, nullptr));
        alignas(ULONG_PTR) u8 buf[sizeof(nt::ObjectTypeInfo) + 64];   // the structure and the name, "Job"
        ULONG len = 0;
        if (!sample || !nt::ok(nt::NtQueryObject(sample.get(), nt::ObjectTypeInformation, buf, sizeof(buf), &len)))
            return {};
        const auto* info = reinterpret_cast<const nt::ObjectTypeInfo*>(buf);
        return {info->TypeIndex, info->TotalNumberOfObjects};
    }

    // Our own handle to the job at a location. Empty when the value stands for something else by
    // now: a name query on what might be a file could block for good.
    static Duplicate openJob(SourceProcess& source, const Location& at, const JobType& jobs) {
        Duplicate job(source.open(at.pid), at.handle, JOB_OBJECT_QUERY);
        if (!job || objectTypeIndex(job.get()) != jobs.index) return {};
        job.setHarmless();
        return job;
    }

    // Searches the system and shares what is found. One caller at a time does that; the others make
    // do with the last list, if there is one. Null when there is none.
    std::shared_ptr<const List> newList(const JobType& jobs) {
        {
            std::lock_guard lk(mu_);
            if (searching_ && list_) return list_;
            searching_ = true;
        }
        const ScopeExit done{[&] {
            std::lock_guard lk(mu_);
            searching_ = false;
        }};
        const std::shared_ptr<const List> found = findNamedJobs(jobs);
        std::lock_guard lk(mu_);
        if (!found) return list_;
        list_ = found;
        answers_.clear();
        return found;
    }

    static std::shared_ptr<const List> findNamedJobs(const JobType& jobs) {
        std::vector<u8> buffer, nameBuf;
        size_t count = 0;
        InspectResult ignored;
        const nt::SystemHandleInfoEx* info = systemHandles(buffer, count, ignored);
        if (!info) return nullptr;
        auto found = std::make_shared<List>();
        found->jobCount = jobs.count;
        found->made = monotonicSeconds();
        std::unordered_set<std::wstring> seen;
        SourceProcess source;   // (the list has each process's handles together)
        for (size_t i = 0; i < count && found->locations.size() < kMaxLocations; ++i) {
            const nt::SystemHandleEntryEx& e = info->Handles[i];
            if (e.ObjectTypeIndex != jobs.index) continue;
            const Location at{(u32)e.UniqueProcessId, e.HandleValue};
            const Duplicate job = openJob(source, at, jobs);
            if (!job || !nt::ok(queryObjectName(job.get(), nameBuf))) continue;
            const std::wstring_view name = objectNameIn(nameBuf);
            if (!name.empty() && seen.emplace(name).second) found->locations.push_back(at);
        }
        return found;
    }

    static std::wstring probe(const List& list, HANDLE process, const JobType& jobs) {
        std::vector<u8> nameBuf;
        SourceProcess source;
        for (const Location& at : list.locations) {
            const Duplicate job = openJob(source, at, jobs);
            BOOL member = FALSE;
            // (The value may be another job's by now: the name is read afresh.)
            if (!job || !IsProcessInJob(process, job.get(), &member) || !member) continue;
            if (nt::ok(queryObjectName(job.get(), nameBuf)) && !objectNameIn(nameBuf).empty())
                return std::wstring(objectNameIn(nameBuf));
        }
        return {};
    }

    std::mutex mu_;
    std::shared_ptr<const List> list_;
    std::map<Key, std::wstring> answers_;   // found with `list_`; "" when none of its jobs is the process's
    bool searching_ = false;
};

}   // namespace

std::wstring jobNameOf(HANDLE process, const ProcRef& who) {
    // Never destroyed: threads that nobody waits for use it until the process ends.
    static NamedJobs* const jobs = new NamedJobs;
    return jobs->nameFor(process, who);
}

}   // namespace tw::procdetail
