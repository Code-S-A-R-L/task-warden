// PDH wrappers: browsing the performance-counter namespace and sampling a set of counters.
#include "core/counters.h"

#include "core/counters_source.h"

#include <pdh.h>
#include <pdhmsg.h>

#include <climits>
#include <cmath>
#include <cwctype>

namespace tw {

namespace {

// Lists grow between the call that asks for their size and the one that fetches them, so each try leaves
// room for some more: characters, on top of what the library asked for.
constexpr int kObjectListTries = 4;
constexpr DWORD kObjectListSlack = 256;
constexpr int kItemListTries = 6;   // instances (processes, threads) come and go all the time
constexpr DWORD kCounterListSlack = 64;
constexpr DWORD kInstanceListSlack = 1024;
constexpr size_t kPathPartsWords = 512;   // u64s: the parts of any ordinary path fit
constexpr DWORD kValueFormat = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;

constexpr wchar_t kAllObjects[] = L"all performance objects";

// ---------------------------------------------------------------- calls that have not returned yet
// Kept without the heap and under a lock that needs no cleaning up: a call that never returns also
// outlives everything else.
struct CallInFlight {
    double since = 0;   // monotonicSeconds(); 0 = free
    wchar_t object[96]{};
};
constexpr int kMaxCalls = 16;
SRWLOCK g_callsLock = SRWLOCK_INIT;
CallInFlight g_calls[kMaxCalls];

class CallWatch {
public:
    explicit CallWatch(std::wstring_view object) {
        AcquireSRWLockExclusive(&g_callsLock);
        for (int i = 0; i < kMaxCalls && slot_ < 0; ++i) {
            if (g_calls[i].since != 0) continue;
            slot_ = i;
            g_calls[i].since = monotonicSeconds();
            const size_t n = std::min(object.size(), std::size(g_calls[i].object) - 1);
            std::copy_n(object.data(), n, g_calls[i].object);
            g_calls[i].object[n] = 0;
        }
        ReleaseSRWLockExclusive(&g_callsLock);
    }
    ~CallWatch() {
        if (slot_ < 0) return;   // more calls at once than there are places: this one was not watched
        AcquireSRWLockExclusive(&g_callsLock);
        g_calls[slot_].since = 0;
        ReleaseSRWLockExclusive(&g_callsLock);
    }
    CallWatch(const CallWatch&) = delete;
    CallWatch& operator=(const CallWatch&) = delete;

private:
    int slot_ = -1;
};

// ---------------------------------------------------------------- status and text
std::wstring pdhMessage(DWORD status) {
    // PDH codes live in pdh.dll's message table, not in the system one errorMessage() reads.
    wchar_t* text = nullptr;
    const HMODULE pdh = GetModuleHandleW(L"pdh.dll");
    const DWORD n = pdh ? FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE |
                                             FORMAT_MESSAGE_IGNORE_INSERTS,
                                         pdh, status, 0, reinterpret_cast<LPWSTR>(&text), 0, nullptr)
                        : 0;
    ScopeExit freeText{[&] {
        if (text) LocalFree(text);
    }};
    std::wstring out;
    // The table's messages carry line breaks and doubled spaces: flatten them.
    for (DWORD i = 0; i < n; ++i) {
        const bool space = iswspace(text[i]) != 0;
        if (!space)
            out.push_back(text[i]);
        else if (!out.empty() && out.back() != L' ')
            out.push_back(L' ');
    }
    out = trim(out);
    if (!out.empty()) return out;
    if (status < 0x10000) return errorMessage(status);
    return format(L"PDH error 0x%08X", static_cast<unsigned>(status));
}

// Notes how a request ended, for whoever wants to know. Returns whether it worked.
bool report(CounterStatus* status, DWORD code) {
    if (status) status->code = code;
    return code == ERROR_SUCCESS;
}
// (The library's own statuses are declared as signed numbers, and compared and shown as unsigned ones.)
bool report(CounterStatus* status, PDH_STATUS code) {
    return report(status, static_cast<DWORD>(code));
}

// Appends the strings of a MULTI_SZ block (NUL-separated, terminated by an empty string).
void appendMultiSz(const std::wstring& block, std::vector<std::wstring>& out) {
    const wchar_t* p = block.c_str();
    const wchar_t* end = p + block.size();
    while (p < end && *p) {
        const size_t len = wcsnlen(p, static_cast<size_t>(end - p));
        out.emplace_back(p, len);
        p += len + 1;
    }
}

// Natural, case-insensitive order; ordinal as the tie-break so the result is deterministic.
bool lessNatural(const std::wstring& a, const std::wstring& b) {
    const int c = compareI(a, b);
    return c != 0 ? c < 0 : a < b;
}

// ---------------------------------------------------------------- paths
// The path as PDH builds it, put together by hand.
std::wstring plainPath(const std::wstring& object, const std::wstring& instance, const std::wstring& counter) {
    return L"\\" + object + (instance.empty() ? std::wstring() : L"(" + instance + L")") + L"\\" + counter;
}

// The text between the parentheses of a path whose object and counter names are known. Nothing when
// the path is not laid out as "\Object(Instance)\Counter".
std::optional<std::wstring> instanceText(std::wstring_view path, const std::wstring& object,
                                         const std::wstring& counter) {
    size_t head = 0;   // the backslash in front of the object, after an optional "\\machine"
    if (path.size() > 2 && path[0] == L'\\' && path[1] == L'\\') head = path.find(L'\\', 2);
    if (head == std::wstring_view::npos) return std::nullopt;
    const size_t open = head + 1 + object.size();
    const size_t tail = counter.size() + 2;   // ")\" + counter
    if (path.size() <= open + tail) return std::nullopt;
    const size_t close = path.size() - tail;
    if (close <= open + 1 || path[open] != L'(' || path[close] != L')' || path[close + 1] != L'\\') return std::nullopt;
    if (!equalsI(path.substr(head + 1, object.size()), object) || !equalsI(path.substr(close + 2), counter))
        return std::nullopt;
    return std::wstring(path.substr(open + 1, close - open - 1));
}

// "\Process(svchost\x" is taken by PDH as an object named "Process(svchost". Real object names can
// contain parentheses, but always balanced ones.
bool balanced(const std::wstring& name) {
    int depth = 0;
    for (wchar_t ch : name) {
        if (ch == L'(')
            ++depth;
        else if (ch == L')' && --depth < 0)
            return false;
    }
    return depth == 0;
}

bool isThisComputer(std::wstring_view name) {
    if (name == L".") return true;
    for (const COMPUTER_NAME_FORMAT kind :
         {ComputerNameNetBIOS, ComputerNameDnsHostname, ComputerNameDnsFullyQualified}) {
        wchar_t own[256];
        DWORD n = _countof(own);
        if (GetComputerNameExW(kind, own, &n) && equalsI(name, std::wstring_view(own, n))) return true;
    }
    return false;
}

// What may be handed to the library to be sampled: a counter of this computer. A path of the form
// "\\host\Object\Counter" makes it connect to that computer, as the user this program runs as; for this
// computer the name is taken off. Returns why the path is refused, or "".
std::wstring localPath(const std::wstring& path, std::wstring& local) {
    if (path.empty()) return L"The counter path is empty.";
    if (path.size() >= PDH_MAX_COUNTER_PATH) return L"The counter path is too long.";
    if (std::any_of(path.begin(), path.end(), [](wchar_t c) { return c < L' '; }))
        return L"The counter path contains characters that are not text.";
    local = path;
    if (path.size() > 2 && path[0] == L'\\' && path[1] == L'\\') {
        const size_t end = path.find(L'\\', 2);
        const std::wstring host = path.substr(2, end == std::wstring::npos ? end : end - 2);
        if (!isThisComputer(host))
            return L"This counter is on another computer (" + host.substr(0, 64) +
                   L"). Only counters of this computer can be sampled.";
        local = end == std::wstring::npos ? std::wstring() : path.substr(end);
    }
    if (local.size() < 2 || local[0] != L'\\' || local[1] == L'\\')
        return L"This is not a counter path. It has to look like \\Object(Instance)\\Counter.";
    return {};
}

// Adds a path to a query, localized name first, then the English one.
PDH_STATUS addToQuery(PDH_HQUERY query, const std::wstring& path, PDH_HCOUNTER& counter) {
    const PDH_STATUS st = PdhAddCounterW(query, path.c_str(), 0, &counter);
    if (st == ERROR_SUCCESS) return st;
    if (PdhAddEnglishCounterW(query, path.c_str(), 0, &counter) == ERROR_SUCCESS) return ERROR_SUCCESS;
    counter = nullptr;
    return st;   // the localized attempt gives the more relevant error
}

}   // namespace

std::wstring CounterStatus::text() const {
    if (ok()) return {};
    if (code == ERROR_MOD_NOT_FOUND) return L"Performance counters are not available on this computer.";
    return pdhMessage(code);
}

std::optional<CounterStall> countersNotAnswering(double seconds) {
    const double now = monotonicSeconds();
    CallInFlight oldest;
    AcquireSRWLockShared(&g_callsLock);
    for (const CallInFlight& c : g_calls)
        if (c.since != 0 && (oldest.since == 0 || c.since < oldest.since)) oldest = c;
    ReleaseSRWLockShared(&g_callsLock);
    if (oldest.since == 0 || now - oldest.since < seconds) return std::nullopt;
    return CounterStall{oldest.object, now - oldest.since};
}

// ================================================================ browsing
std::vector<std::wstring> pdhEnumObjects(bool refresh, CounterStatus* status) {
    if (!haveDll(L"pdh.dll")) {   // performance counters are not available: nothing to browse
        report(status, ERROR_MOD_NOT_FOUND);
        return {};
    }
    try {
        CallWatch watch(kAllObjects);
        // PDH wants the refresh on the sizing call only: refreshing again on the second call
        // could change the size once more.
        DWORD size = 0;
        PDH_STATUS st = PdhEnumObjectsW(nullptr, nullptr, nullptr, &size, PERF_DETAIL_WIZARD, refresh ? TRUE : FALSE);
        std::wstring block;
        for (int attempt = 0; attempt < kObjectListTries && st == PDH_MORE_DATA; ++attempt) {
            size += kObjectListSlack;
            block.assign(size, L'\0');
            st = PdhEnumObjectsW(nullptr, nullptr, block.data(), &size, PERF_DETAIL_WIZARD, FALSE);
        }
        std::vector<std::wstring> list;
        if (!report(status, st)) return list;
        appendMultiSz(block, list);
        std::sort(list.begin(), list.end(), lessNatural);
        list.erase(std::unique(list.begin(), list.end()), list.end());
        return list;
    } catch (const std::bad_alloc&) {
        report(status, ERROR_NOT_ENOUGH_MEMORY);
        return {};
    }
}

bool pdhEnumObjectItems(const std::wstring& object, std::vector<std::wstring>& counters,
                        std::vector<std::wstring>& instances, CounterStatus* status, bool refresh) {
    counters.clear();
    instances.clear();
    if (object.empty()) return report(status, ERROR_INVALID_PARAMETER);
    if (!haveDll(L"pdh.dll")) return report(status, ERROR_MOD_NOT_FOUND);
    try {
        if (refresh) {
            // The library answers from the data it fetched last: without this, a process started since
            // is missing from the instances. A refresh is asked for through the list of objects.
            CallWatch watch(kAllObjects);
            DWORD size = 0;
            // (should it fail, the next call says so)
            PdhEnumObjectsW(nullptr, nullptr, nullptr, &size, PERF_DETAIL_WIZARD, TRUE);
        }
        CallWatch watch(object);
        DWORD counterSize = 0, instanceSize = 0;
        PDH_STATUS st = PdhEnumObjectItemsW(nullptr, nullptr, object.c_str(), nullptr, &counterSize, nullptr,
                                            &instanceSize, PERF_DETAIL_WIZARD, 0);
        std::wstring counterBlock, instanceBlock;
        for (int attempt = 0; attempt < kItemListTries && st == PDH_MORE_DATA; ++attempt) {
            counterSize += kCounterListSlack;
            instanceSize += kInstanceListSlack;
            counterBlock.assign(counterSize, L'\0');
            instanceBlock.assign(instanceSize, L'\0');
            st = PdhEnumObjectItemsW(nullptr, nullptr, object.c_str(), counterBlock.data(), &counterSize,
                                     instanceBlock.data(), &instanceSize, PERF_DETAIL_WIZARD, 0);
        }
        if (!report(status, st)) return false;

        appendMultiSz(counterBlock, counters);
        std::sort(counters.begin(), counters.end(), lessNatural);
        counters.erase(std::unique(counters.begin(), counters.end()), counters.end());

        // The same name is listed once per instance carrying it ("svchost" many times): keep one.
        std::vector<std::wstring> all;
        appendMultiSz(instanceBlock, all);
        std::unordered_set<std::wstring> seen;
        for (auto& name : all)
            if (seen.insert(toLower(name)).second) instances.push_back(std::move(name));
        std::sort(instances.begin(), instances.end(), lessNatural);
        auto total = std::find_if(instances.begin(), instances.end(),
                                  [](const std::wstring& s) { return equalsI(s, L"_Total"); });
        if (total != instances.end()) std::rotate(instances.begin(), total, total + 1);
        return true;
    } catch (const std::bad_alloc&) {
        counters.clear();
        instances.clear();
        return report(status, ERROR_NOT_ENOUGH_MEMORY);
    }
}

std::wstring pdhMakePath(const std::wstring& object, const std::wstring& instance, const std::wstring& counter,
                         CounterStatus* status) {
    if (object.empty() || counter.empty()) {
        report(status, ERROR_INVALID_PARAMETER);
        return {};
    }
    report(status, ERROR_SUCCESS);
    try {
        // Without the counter library the path is still well defined; it just cannot be sampled.
        if (!haveDll(L"pdh.dll")) return plainPath(object, instance, counter);
        PDH_COUNTER_PATH_ELEMENTS_W parts{};
        parts.szObjectName = const_cast<LPWSTR>(object.c_str());
        // PDH rejects an empty instance string; "none" must be a null pointer.
        parts.szInstanceName = instance.empty() ? nullptr : const_cast<LPWSTR>(instance.c_str());
        parts.dwInstanceIndex = static_cast<DWORD>(-1);   // a "#n" suffix, if any, is already part of the name
        parts.szCounterName = const_cast<LPWSTR>(counter.c_str());
        std::wstring out(PDH_MAX_COUNTER_PATH, L'\0');
        DWORD size = static_cast<DWORD>(out.size());
        PDH_STATUS st = PdhMakeCounterPathW(&parts, out.data(), &size, 0);
        if (st == PDH_MORE_DATA) {
            out.assign(size + 1, L'\0');
            size = static_cast<DWORD>(out.size());
            st = PdhMakeCounterPathW(&parts, out.data(), &size, 0);
        }
        if (st != ERROR_SUCCESS) return plainPath(object, instance, counter);
        out.resize(wcsnlen(out.c_str(), out.size()));
        return out;
    } catch (const std::bad_alloc&) {
        report(status, ERROR_NOT_ENOUGH_MEMORY);
        return {};
    }
}

bool pdhParsePath(const std::wstring& path, std::wstring& object, std::wstring& instance, std::wstring& counter,
                  CounterStatus* status) {
    object.clear();
    instance.clear();
    counter.clear();
    if (path.empty()) return report(status, ERROR_INVALID_PARAMETER);
    if (!haveDll(L"pdh.dll")) return report(status, ERROR_MOD_NOT_FOUND);
    try {
        std::vector<u64> buf(kPathPartsWords);   // u64 for the alignment of the element struct that leads the block
        DWORD size = static_cast<DWORD>(buf.size() * sizeof(u64));
        auto* parts = reinterpret_cast<PDH_COUNTER_PATH_ELEMENTS_W*>(buf.data());
        PDH_STATUS st = PdhParseCounterPathW(path.c_str(), parts, &size, 0);
        if (st == PDH_MORE_DATA) {
            buf.assign(size / sizeof(u64) + 2, 0);
            size = static_cast<DWORD>(buf.size() * sizeof(u64));
            parts = reinterpret_cast<PDH_COUNTER_PATH_ELEMENTS_W*>(buf.data());
            st = PdhParseCounterPathW(path.c_str(), parts, &size, 0);
        }
        if (st != ERROR_SUCCESS) return report(status, st);
        const std::wstring objectName = parts->szObjectName ? parts->szObjectName : L"";
        const std::wstring counterName = parts->szCounterName ? parts->szCounterName : L"";
        if (objectName.empty() || counterName.empty() || !balanced(objectName))
            return report(status, static_cast<DWORD>(PDH_INVALID_PATH));

        std::wstring instanceName;
        if (parts->szInstanceName) {
            // PDH splits the instance into parent / name / #index and drops what it cannot classify
            // ("a#1b" comes back as "a" + index 1). Take the text between the parentheses verbatim
            // instead, located by the object and counter names PDH just validated.
            if (auto text = instanceText(path, objectName, counterName)) {
                instanceName = std::move(*text);
            } else {   // unexpected layout: rebuild from PDH's pieces
                if (parts->szParentInstance && parts->szParentInstance[0])
                    instanceName = std::wstring(parts->szParentInstance) + L"/";
                instanceName += parts->szInstanceName;
                if (parts->dwInstanceIndex != 0 && parts->dwInstanceIndex != static_cast<DWORD>(-1))
                    instanceName += L"#" + std::to_wstring(parts->dwInstanceIndex);
            }
        }
        object = objectName;
        instance = std::move(instanceName);
        counter = counterName;
        return report(status, ERROR_SUCCESS);
    } catch (const std::bad_alloc&) {
        object.clear();
        instance.clear();
        counter.clear();
        return report(status, ERROR_NOT_ENOUGH_MEMORY);
    }
}

std::wstring pdhExplain(const std::wstring& path, CounterStatus* status) {
    if (!haveDll(L"pdh.dll")) {
        report(status, ERROR_MOD_NOT_FOUND);
        return {};
    }
    try {
        std::wstring local, object, instance, name;
        if (!localPath(path, local).empty()) {
            report(status, static_cast<DWORD>(PDH_INVALID_PATH));
            return {};
        }
        pdhParsePath(local, object, instance, name);   // (for the watch only: the library judges the path itself)
        CallWatch watch(object);
        PDH_HQUERY query = nullptr;
        if (!report(status, PdhOpenQueryW(nullptr, 0, &query))) return {};
        ScopeExit closeQuery{[&] {
            PdhCloseQuery(query);
        }};
        PDH_HCOUNTER counter = nullptr;
        if (!report(status, addToQuery(query, local, counter))) return {};

        DWORD size = 0;
        const PDH_STATUS sized = PdhGetCounterInfoW(counter, TRUE, &size, nullptr);
        if (sized != PDH_MORE_DATA || size < sizeof(PDH_COUNTER_INFO_W)) {
            report(status, sized);
            return {};
        }
        std::vector<u64> buf(size / sizeof(u64) + 1);
        auto* info = reinterpret_cast<PDH_COUNTER_INFO_W*>(buf.data());
        if (!report(status, PdhGetCounterInfoW(counter, TRUE, &size, info)) || !info->szExplainText) return {};
        return trim(info->szExplainText);
    } catch (const std::bad_alloc&) {
        report(status, ERROR_NOT_ENOUGH_MEMORY);
        return {};
    }
}

// ================================================================ CounterSet
namespace {

// The performance library.
class PerformanceLibrary final : public CounterSource {
public:
    double seconds() override { return monotonicSeconds(); }
    bool available() override { return haveDll(L"pdh.dll"); }
    std::wstring objectOf(const std::wstring& path) override {
        std::wstring object, instance, counter;
        return pdhParsePath(path, object, instance, counter) ? object : std::wstring();
    }

    u32 open(Query& query) override {
        query = nullptr;
        const PDH_STATUS st = PdhOpenQueryW(nullptr, 0, &query);
        if (st != ERROR_SUCCESS) query = nullptr;
        return static_cast<u32>(st);
    }
    void close(Query query) override { PdhCloseQuery(query); }
    u32 collect(Query query) override { return static_cast<u32>(PdhCollectQueryData(query)); }

    u32 add(Query query, const std::wstring& path, Counter& counter) override {
        return static_cast<u32>(addToQuery(query, path, counter));
    }
    // (it fails only for a handle that is not one: nothing is left to do then)
    void remove(Counter counter) override { PdhRemoveCounter(counter); }
    u32 value(Counter counter, double& out) override {
        PDH_FMT_COUNTERVALUE v{};
        const PDH_STATUS st = PdhGetFormattedCounterValue(counter, kValueFormat, nullptr, &v);
        if (st != ERROR_SUCCESS) return static_cast<u32>(st);
        if (!isValue(v.CStatus)) return v.CStatus;
        out = v.doubleValue;
        return ERROR_SUCCESS;
    }
    bool values(Counter counter, const std::function<void(std::wstring_view, double)>& each) override {
        DWORD size = 0, count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, kValueFormat, &size, &count, nullptr);
        if (st == ERROR_SUCCESS) return true;   // no instances at the moment
        if (st != PDH_MORE_DATA) return false;
        if (scratch_.size() * sizeof(u64) < size) scratch_.resize(size / sizeof(u64) + 512);
        size = static_cast<DWORD>(scratch_.size() * sizeof(u64));
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(scratch_.data());
        st = PdhGetFormattedCounterArrayW(counter, kValueFormat, &size, &count, items);
        if (st != ERROR_SUCCESS) return false;
        for (DWORD i = 0; i < count; ++i)
            if (items[i].szName && isValue(items[i].FmtValue.CStatus))
                each(items[i].szName, items[i].FmtValue.doubleValue);
        return true;
    }

private:
    // (PDH_CSTATUS_VALID_DATA is 0, ERROR_SUCCESS: what a value that has none says is never that.)
    static bool isValue(DWORD status) { return status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA; }
    std::vector<u64> scratch_;   // values()
};

}   // namespace

struct CounterSet::Impl {
    explicit Impl(std::shared_ptr<CounterSource> from) : source(std::move(from)) {}

    // The counters of one performance object. Each object has a query of its own, so that one whose
    // provider fails does not spoil the others - and so that, when a collection does not come back, it
    // is known which provider it is waiting for.
    struct Object {
        std::wstring name;
        CounterSource::Query query = nullptr;
        size_t counters = 0;
    };
    struct Counter {
        CounterSource::Counter handle = nullptr;
        std::wstring object;   // key into `objects`
        bool all = false;      // one path for every instance (addAll)
        Reading reading;
    };
    const std::shared_ptr<CounterSource> source;
    std::map<std::wstring, Object> objects;   // by lower-case name
    std::unordered_map<int, Counter> counters;
    int nextId = 0;
    std::optional<double> lastCollect;
    double interval = 0;

    ~Impl() { closeAll(); }

    void closeAll() {
        for (auto& [key, o] : objects)
            if (o.query) source->close(o.query);   // frees its counters too
        objects.clear();
    }
    // An object without counters needs no query.
    void dropIfUnused(const std::wstring& key) {
        auto it = objects.find(key);
        if (it == objects.end() || it->second.counters) return;
        if (it->second.query) source->close(it->second.query);
        objects.erase(it);
    }

    int add(const std::wstring& path, bool all, std::wstring* error);
    void read(Counter& c) const;
};

int CounterSet::Impl::add(const std::wstring& path, bool all, std::wstring* error) {
    const auto fail = [error](std::wstring message) {
        if (error) *error = std::move(message);
        return -1;
    };
    try {
        if (error) error->clear();
        std::wstring local;
        if (std::wstring refused = localPath(path, local); !refused.empty()) return fail(std::move(refused));
        if (!source->available()) return fail(CounterStatus{ERROR_MOD_NOT_FOUND}.text());
        if (!all && local.find(L'*') != std::wstring::npos)
            return fail(L"Wildcard counter paths are not supported; add each instance separately.");
        if (nextId == INT_MAX) return fail(L"Too many counters have been added.");

        Object o;
        o.name = source->objectOf(local);
        if (o.name.empty()) o.name = local;   // (the library says below what is wrong with it)
        const std::wstring key = toLower(o.name);
        Object& object = objects.try_emplace(key, std::move(o)).first->second;
        ScopeExit tidy{[&] {
            dropIfUnused(key);
        }};   // when the counter could not be added after all
        CallWatch watch(object.name);
        if (!object.query) {
            if (const u32 st = source->open(object.query); st != ERROR_SUCCESS) return fail(CounterStatus{st}.text());
        }
        Counter c;
        c.object = key;
        c.all = all;
        if (const u32 st = source->add(object.query, local, c.handle); st != ERROR_SUCCESS)
            return fail(CounterStatus{st}.text());
        const CounterSource::Counter handle = c.handle;
        try {
            counters.emplace(nextId, std::move(c));
        } catch (const std::bad_alloc&) {
            source->remove(handle);
            throw;
        }
        ++object.counters;
        return nextId++;
    } catch (const std::bad_alloc&) {
        try {
            return fail(L"Out of memory.");
        } catch (const std::bad_alloc&) {
            return -1;   // not even memory to say so
        }
    }
}

// The value of one counter from the collection just made.
void CounterSet::Impl::read(Counter& c) const {
    double value = 0;
    u32 outcome = source->value(c.handle, value);
    if (outcome == ERROR_SUCCESS && !std::isfinite(value)) outcome = static_cast<u32>(PDH_INVALID_DATA);
    Reading& r = c.reading;
    r.valid = outcome == ERROR_SUCCESS;
    r.value = r.valid ? value : 0;
    r.missed = r.valid ? 0 : r.missed + 1;
    r.why.code = outcome;
}

CounterSet::CounterSet() : CounterSet(std::make_shared<PerformanceLibrary>()) {}
CounterSet::CounterSet(std::shared_ptr<CounterSource> source) : impl_(std::make_unique<Impl>(std::move(source))) {}
CounterSet::~CounterSet() = default;

int CounterSet::add(const std::wstring& path, std::wstring* error) {
    return impl_->add(path, false, error);
}

int CounterSet::addAll(const std::wstring& path, std::wstring* error) {
    return impl_->add(path, true, error);
}

void CounterSet::remove(int id) {
    auto it = impl_->counters.find(id);
    if (it == impl_->counters.end()) return;
    impl_->source->remove(it->second.handle);
    auto object = impl_->objects.find(it->second.object);
    impl_->counters.erase(it);
    if (object == impl_->objects.end() || --object->second.counters) return;
    if (object->second.query) impl_->source->close(object->second.query);
    impl_->objects.erase(object);
}

void CounterSet::clear() {
    impl_->counters.clear();
    impl_->closeAll();
}

size_t CounterSet::size() const {
    return impl_->counters.size();
}

bool CounterSet::collect(CounterStatus* status) {
    // With nothing in the set nothing is sampled, and no interval begins or ends here: the first
    // collection after counters were added is the first.
    if (impl_->objects.empty()) {
        impl_->lastCollect.reset();
        impl_->interval = 0;
        return report(status, ERROR_SUCCESS);
    }
    const double now = impl_->source->seconds();
    impl_->interval = impl_->lastCollect ? now - *impl_->lastCollect : 0;
    impl_->lastCollect = now;
    u32 failed = ERROR_SUCCESS;
    for (auto& [key, o] : impl_->objects) {
        CallWatch watch(o.name);
        const u32 st = impl_->source->collect(o.query);
        if (st != ERROR_SUCCESS && failed == ERROR_SUCCESS) failed = st;
    }
    for (auto& [id, c] : impl_->counters)
        if (!c.all) impl_->read(c);
    return report(status, static_cast<DWORD>(failed));
}

double CounterSet::interval() const {
    return impl_->interval;
}

CounterSet::Reading CounterSet::read(int id) const {
    auto it = impl_->counters.find(id);
    return it == impl_->counters.end() ? Reading{} : it->second.reading;
}

bool CounterSet::value(int id, double& out) const {
    const Reading r = read(id);
    if (r.valid) out = r.value;
    return r.valid;
}

bool CounterSet::values(int id, const std::function<void(std::wstring_view, double)>& fn) {
    auto it = impl_->counters.find(id);
    if (it == impl_->counters.end() || !it->second.all) return false;
    return impl_->source->values(it->second.handle, [&fn](std::wstring_view instance, double value) {
        if (std::isfinite(value)) fn(instance, value);
    });
}

}   // namespace tw
