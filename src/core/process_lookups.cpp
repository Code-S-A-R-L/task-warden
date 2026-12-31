#include "core/process_lookups.h"

#include <condition_variable>

#include "core/resilience.h"
#include "core/services.h"

namespace tw {

namespace {
constexpr DWORD kStopWaitMs = 1000;   // how long the destructor waits for a thread that may be stuck
constexpr u8 kMaxAttempts = 5;        // rounds a question may fail in before it is given up
// The list of running services: large enough for nearly every machine, so that one round trip to the
// Service Control Manager does (the slowest lookup we make; a longer list takes another one).
constexpr size_t kServiceBuffer = 96 * 1024;

// Moves everything in `from` to the end of `to`, or - when there is no memory for it - nothing.
template <class T>
void append(std::vector<T>& to, std::vector<T>& from) {
    if (to.empty()) {
        to.swap(from);
    } else {
        to.reserve(to.size() + from.size());
        for (T& item : from)
            to.push_back(std::move(item));
    }
    from.clear();
}
}   // namespace

struct LookupLane::State {
    std::mutex mu;
    std::condition_variable wakeCv, doneCv;
    // ---- guarded by mu
    bool stop = false, wake = true, busy = false, wantServices = true;
    bool servicesAnswered = false;   // fetched or refused, at least once
    std::vector<OwnerQuestion> questions;
    std::vector<OwnerQuestion> again;   // from a round that failed: asked with the next one
    Answers answers;
    // ---- used by the lane's thread only
    ServiceMap services;
    std::unordered_map<std::wstring, std::wstring> accounts;   // service -> the account it is configured to run as
    std::vector<u8> buffer;

    void run();
    void round(const std::vector<OwnerQuestion>& asked, bool fetchServices);
    void putBack(std::vector<OwnerQuestion>& asked, bool fetchServices);
    bool stopping();
    bool enumerateServices();
    std::wstring serviceAccount(const std::wstring& service);
    bool answer(const OwnerQuestion& q, OwnerAnswer& a);
};

LookupLane::~LookupLane() {
    if (!state_) return;
    {
        std::lock_guard lk(state_->mu);
        state_->stop = true;
    }
    state_->wakeCv.notify_all();
    if (WaitForSingleObject(thread_.native_handle(), kStopWaitMs) == WAIT_OBJECT_0)
        thread_.join();
    else
        thread_.detach();
}

bool LookupLane::start() {
    if (state_) return true;
    auto state = std::make_shared<State>();
    try {
        thread_ = std::thread([state] { state->run(); });
    } catch (const std::system_error&) {
        return false;
    }
    state_ = std::move(state);
    return true;
}

void LookupLane::askServices() {
    {
        std::lock_guard lk(state_->mu);
        state_->wantServices = state_->wake = true;
    }
    state_->wakeCv.notify_one();
}

void LookupLane::askOwners(std::vector<OwnerQuestion>&& questions) {
    {
        std::lock_guard lk(state_->mu);
        append(state_->questions, questions);
        state_->wake = true;
    }
    state_->wakeCv.notify_one();
}

void LookupLane::take(Answers& out) {
    std::lock_guard lk(state_->mu);
    append(out.owners, state_->answers.owners);
    out.services = state_->answers.services;
}

void LookupLane::waitForAnswers(u32 ms, bool services) {
    std::unique_lock lk(state_->mu);
    state_->doneCv.wait_for(lk, std::chrono::milliseconds(ms), [&] {
        return state_->questions.empty() && !state_->busy && (!services || state_->servicesAnswered);
    });
}

// ================================================================ the thread
void LookupLane::State::run() {
    SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" lookups");
    setThreadRole(ThreadRole::Background);
    for (;;) {
        std::vector<OwnerQuestion> asked;
        bool fetchServices = false;
        {
            std::unique_lock lk(mu);
            wakeCv.wait(lk, [&] { return stop || wake; });
            if (stop) return;
            wake = false;
            asked.swap(questions);
            fetchServices = std::exchange(wantServices, false);
            busy = true;
        }
        try {
            {
                std::lock_guard lk(mu);
                append(asked, again);
            }
            round(asked, fetchServices);
        } catch (...) {
            // Out of memory, in all likelihood. Names and services are a nicety: leave it for now and
            // ask again with the next round, which comes with the next service map at the latest.
            putBack(asked, fetchServices);
        }
        heartbeat();   // (a round is done)
        {
            std::lock_guard lk(mu);
            busy = false;
        }
        doneCv.notify_all();
    }
}

bool LookupLane::State::stopping() {
    std::lock_guard lk(mu);
    return stop;
}

void LookupLane::State::putBack(std::vector<OwnerQuestion>& asked, bool fetchServices) {
    for (OwnerQuestion& q : asked)
        ++q.attempts;
    std::erase_if(asked, [](const OwnerQuestion& q) { return q.attempts >= kMaxAttempts; });
    std::lock_guard lk(mu);
    wantServices |= fetchServices;
    if (again.empty()) {
        again.swap(asked);   // (takes no memory, of which there may be none)
        return;
    }
    try {
        append(again, asked);
    } catch (const std::bad_alloc&) {
        // No memory even for the list of them: the owners of these processes stay blank.
    }
}

void LookupLane::State::round(const std::vector<OwnerQuestion>& asked, bool fetchServices) {
    if (fetchServices) {
        // The map is published before the (possibly slower) account names are looked up.
        std::shared_ptr<const ServiceMap> map;
        if (enumerateServices()) map = std::make_shared<const ServiceMap>(services);
        {
            std::lock_guard lk(mu);
            if (map) answers.services = std::move(map);
            servicesAnswered = true;
        }
        doneCv.notify_all();
    }
    std::vector<OwnerAnswer> found;
    for (const OwnerQuestion& q : asked) {
        if (stopping()) return;
        OwnerAnswer a;
        if (answer(q, a)) found.push_back(std::move(a));
    }
    if (found.empty()) return;
    std::lock_guard lk(mu);
    append(answers.owners, found);
}

bool LookupLane::State::enumerateServices() {
    struct Closer {
        void operator()(SC_HANDLE h) const noexcept { CloseServiceHandle(h); }
    };
    if (!haveDll(L"advapi32.dll")) return false;
    const std::unique_ptr<SC_HANDLE__, Closer> manager(
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE));
    if (!manager) return false;
    if (buffer.size() < kServiceBuffer) buffer.resize(kServiceBuffer);   // (kept between calls)
    std::unordered_map<u32, std::vector<std::wstring>> hosted;
    const u32 error = forEachService(manager.get(), SERVICE_WIN32, SERVICE_ACTIVE, buffer,
                                     [&hosted](const ENUM_SERVICE_STATUS_PROCESSW& service) {
                                         if (const u32 pid = service.ServiceStatusProcess.dwProcessId)
                                             hosted[pid].push_back(service.lpServiceName);
                                     });
    if (error != ERROR_SUCCESS) return false;   // (a part of the list would make the other services look stopped)
    ServiceMap next;
    for (auto& [pid, names] : hosted) {
        std::sort(names.begin(), names.end(),
                  [](const std::wstring& a, const std::wstring& b) { return compareI(a, b) < 0; });
        // A list that has not changed stays the same object, which every row and view shares.
        const auto old = services.find(pid);
        if (old != services.end() && *old->second == names)
            next[pid] = old->second;
        else
            next[pid] = std::make_shared<const std::vector<std::wstring>>(std::move(names));
    }
    services.swap(next);
    return true;
}

// The account a service is configured to run as ("LocalSystem", "NT AUTHORITY\LocalService", ...).
// Read from the service's registry key: the same data QueryServiceConfig returns, without a round
// trip to the Service Control Manager per service (about fifty times faster, and nothing to hang on).
std::wstring LookupLane::State::serviceAccount(const std::wstring& service) {
    const auto known = accounts.find(service);
    if (known != accounts.end()) return known->second;
    std::wstring account;
    regReadString(HKEY_LOCAL_MACHINE, (L"SYSTEM\\CurrentControlSet\\Services\\" + service).c_str(), L"ObjectName",
                  account);
    accounts[service] = account;
    return account;
}

// The owner of a process. With the SID of its token this is a plain account lookup. Without one (a
// process we may not open, which mostly happens without administrator rights) there are two sources
// left. A process that hosts a service runs as the account that service is configured with. The
// programs Windows itself is started with run as fixed accounts; they are known by their file and by
// where they run (the sampler has seen to that), and the answer is marked as inferred, because it is
// what Windows does and not what Windows said.
// Anything else stays blank. (Terminal Services is not asked: it only returns owners for processes
// we could have opened ourselves.)
bool LookupLane::State::answer(const OwnerQuestion& q, OwnerAnswer& a) {
    static constexpr wchar_t kAuthority[] = L"NT AUTHORITY";
    a.pid = q.pid;
    a.createTime = q.createTime;
    if (!q.sid.empty()) {
        const PSID sid = const_cast<u8*>(q.sid.data());   // (Windows' functions take SIDs as writable and do not write)
        // The answer goes with the SID, for the sampler to remember, only when it is a real name: what
        // stands in for one (the SID as text) may be replaced by the name next time.
        if (lookupSid(sid, a.user, a.domain)) a.sid = sidToString(sid);
        return true;
    }
    if (const auto hosted = services.find(q.pid); hosted != services.end() && !hosted->second->empty()) {
        std::wstring account = serviceAccount(hosted->second->front());
        if (equalsI(account, L"LocalSystem"))
            account = L"NT AUTHORITY\\SYSTEM";
        else if (equalsI(account, L"NT AUTHORITY\\LocalService"))
            account = L"NT AUTHORITY\\LOCAL SERVICE";
        else if (equalsI(account, L"NT AUTHORITY\\NetworkService"))
            account = L"NT AUTHORITY\\NETWORK SERVICE";
        if (!account.empty()) {
            const size_t slash = account.find(L'\\');
            a.domain = slash == std::wstring::npos ? L"" : account.substr(0, slash);
            a.user = slash == std::wstring::npos ? account : account.substr(slash + 1);
            a.systemAccount = equalsI(a.domain, kAuthority);
            return true;
        }
    }
    if (!q.core) return false;
    a.inferred = true;
    switch (q.core->owner) {
        case facts::CoreProgram::Owner::System:
            a.user = L"SYSTEM";   // (a name to show; `systemAccount` is for what Windows said)
            a.domain = kAuthority;
            break;
        case facts::CoreProgram::Owner::WindowManager:
            a.user = format(L"DWM-%u", q.session);
            a.domain = L"Window Manager";
            break;
        case facts::CoreProgram::Owner::FontDriver:
            a.user = format(L"UMFD-%u", q.session);
            a.domain = L"Font Driver Host";
            break;
    }
    return true;
}

}   // namespace tw
