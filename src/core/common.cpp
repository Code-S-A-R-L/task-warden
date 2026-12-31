#include "core/common.h"

#include "core/machine_registry.h"
#include "core/nt.h"
#include "core/resilience.h"

namespace tw {

// ================================================================ what an error number means
std::optional<std::wstring> systemMessage(DWORD code) {
    wchar_t* raw = nullptr;
    const DWORD n =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<LPWSTR>(&raw), 0, nullptr);
    const ScopeExit free{[&] {
        if (raw) LocalFree(raw);
    }};
    if (!n || !raw) return std::nullopt;
    return trim(std::wstring_view(raw, n));
}

std::wstring errorMessage(DWORD err) {
    const std::optional<std::wstring> text = systemMessage(err);
    return text ? *text : format(L"Error %lu", err);
}

std::wstring hresultMessage(HRESULT hr) {
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return errorMessage((DWORD)HRESULT_CODE(hr));
    const std::optional<std::wstring> text = systemMessage((DWORD)hr);
    return text ? *text : format(L"Error 0x%08lX", (DWORD)hr);   // (in hexadecimal: that is how these are looked up)
}

std::wstring ntStatusMessage(LONG status) {
    const DWORD err = nt::RtlNtStatusToDosError(status);
    if (err == ERROR_MR_MID_NOT_FOUND) return format(L"NTSTATUS 0x%08X", status);
    return errorMessage(err);
}

// ================================================================ time
u64 nowFileTime() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return fileTimeToU64(ft);
}

double monotonicSeconds() {
    static const double ticksPerSecond = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return (double)f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / ticksPerSecond;
}

double msSinceProcessStart() {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    const u64 start = fileTimeToU64(created), now = nowFileTime();
    return now > start ? (double)(now - start) / 1e4 : 0;
}

namespace {
struct StartupTimeline {
    static constexpr size_t kMost = 256;   // a start-up has some dozens
    std::mutex mu;
    std::vector<std::pair<std::wstring, double>> marks;
};
StartupTimeline& timeline() {
    static StartupTimeline& t = *new StartupTimeline;   // never destroyed: threads may add to it to the very end
    return t;
}
}   // namespace

void startupMark(std::wstring name) {
    const double at = msSinceProcessStart();
    StartupTimeline& t = timeline();
    std::lock_guard lk(t.mu);
    if (t.marks.size() < StartupTimeline::kMost) t.marks.emplace_back(std::move(name), at);
}

std::vector<std::pair<std::wstring, double>> startupMarks() {
    StartupTimeline& t = timeline();
    std::lock_guard lk(t.mu);
    return t.marks;
}

// ================================================================ reading the registry
namespace {

reg::OpenKey openForReading(HKEY root, const wchar_t* key, REGSAM extra) {
    return reg::openKey(root, key, KEY_QUERY_VALUE | extra);
}

constexpr DWORD kLongestRegText = 1u << 20;   // bytes; no text this program reads comes near it

// The text of a REG_SZ or REG_EXPAND_SZ value. A list of strings (REG_MULTI_SZ) is refused: its
// first string alone would pass for the whole answer.
bool readRegText(HKEY root, const wchar_t* key, const wchar_t* value, REGSAM extra, std::wstring& out, DWORD& type) {
    const reg::OpenKey h = openForReading(root, key, extra);
    if (!h) return false;
    DWORD bytes = 0;
    if (RegQueryValueExW(h.get(), value, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) return false;
    for (int attempt = 0; attempt < 4; ++attempt) {   // (the value may grow while it is read)
        if (bytes > kLongestRegText) return false;
        std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
        const LSTATUS rc =
            RegQueryValueExW(h.get(), value, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes);
        if (rc == ERROR_MORE_DATA) continue;
        if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
        buf.resize(wcsnlen(buf.c_str(), bytes / sizeof(wchar_t)));   // (stored with a terminator, or without)
        out = std::move(buf);
        return true;
    }
    return false;
}

}   // namespace

bool regReadString(HKEY root, const wchar_t* key, const wchar_t* value, std::wstring& out, REGSAM extra) {
    DWORD type = 0;
    std::wstring text;
    if (!readRegText(root, key, value, extra, text, type)) return false;
    out = type == REG_EXPAND_SZ ? expandEnv(text) : std::move(text);
    return true;
}

bool regReadStringRaw(HKEY root, const wchar_t* key, const wchar_t* value, std::wstring& out, REGSAM extra) {
    DWORD type = 0;
    return readRegText(root, key, value, extra, out, type);
}

bool regReadDword(HKEY root, const wchar_t* key, const wchar_t* value, DWORD& out, REGSAM extra) {
    const reg::OpenKey h = openForReading(root, key, extra);
    if (!h) return false;
    DWORD type = 0, size = sizeof(DWORD), v = 0;
    if (RegQueryValueExW(h.get(), value, nullptr, &type, reinterpret_cast<BYTE*>(&v), &size) != ERROR_SUCCESS ||
        type != REG_DWORD)
        return false;
    out = v;
    return true;
}

// ================================================================ threads
bool detail::launchDetached(std::function<void()> body) {
    try {
        std::thread([body = std::move(body)] {
            // (registers it with the watch over our own threads, and has an exception nobody
            // catches noted as what it is)
            setThreadRole(ThreadRole::Background);
            try {
                body();
            } catch (const std::bad_alloc&) {
                // The work is lost, the program goes on: nobody is waiting for this thread.
            }
        }).detach();
        return true;
    } catch (const std::system_error&) {   // no thread to be had
        return false;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

}   // namespace tw
