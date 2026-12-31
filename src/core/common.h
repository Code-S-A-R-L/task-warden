// What every module of Task Warden builds on. This header brings all of it; a file that needs only
// one part can include that part alone:
//   core/common_types.h       the Windows headers, short integer names, Handle, ScopeExit
//   core/common_text.h        strings, and format()
//   core/common_fmt.h         numbers and times as people read them
//   core/common_paths.h       where Windows, this program and its files are
//   core/common_rights.h      administrator rights, privileges, accounts
//   core/common_dllpolicy.h   which Windows libraries may be used, and what happens without them
//   core/product.h            what the product is called
// Declared here: error messages, time, the startup timeline, reading registry values, detached threads.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/common_dllpolicy.h"
#include "core/common_fmt.h"
#include "core/common_paths.h"
#include "core/common_rights.h"
#include "core/common_text.h"
#include "core/common_types.h"
#include "core/product.h"

namespace tw {

// ---------------------------------------------------------------- what an error number means
std::optional<std::wstring> systemMessage(DWORD code);   // Windows' own text, trimmed; nothing when it has none
std::wstring errorMessage(DWORD err);                    // that text, or "Error 123"
std::wstring hresultMessage(HRESULT hr);                 // that text, or "Error 0x80040154"
std::wstring ntStatusMessage(LONG status);

// ---------------------------------------------------------------- time
u64 nowFileTime();           // UTC, 100ns units
double monotonicSeconds();   // QueryPerformanceCounter based
inline u64 fileTimeToU64(const FILETIME& ft) {
    return (u64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// Startup timeline: named points in time, in milliseconds since the process was created.
// Cheap enough to leave in, so that what is measured is what is used (by taskwarden-test --timing <file>).
double msSinceProcessStart();
void startupMark(std::wstring name);
std::vector<std::pair<std::wstring, double>> startupMarks();

// ---------------------------------------------------------------- reading the registry
// For one value under a key that is known. False when it is not there or not of the kind asked
// for. (Keys as things to work with, and writing: see core/machine.h.)
// A text with variables in it (REG_EXPAND_SZ) is returned filled in from this process's
// environment...
bool regReadString(HKEY root, const wchar_t* key, const wchar_t* value, std::wstring& out, REGSAM extra = 0);
// ... or as it is stored, %variables% and all: for whoever must not trust that environment.
bool regReadStringRaw(HKEY root, const wchar_t* key, const wchar_t* value, std::wstring& out, REGSAM extra = 0);
bool regReadDword(HKEY root, const wchar_t* key, const wchar_t* value, DWORD& out, REGSAM extra = 0);

// ---------------------------------------------------------------- detached threads
// Threads nobody waits for. Such a thread may still run while the program ends, so `work` must own
// (or share) everything it touches. Work that runs out of memory is given up; any other exception
// ends the program. The window program has app::Workers instead, which can be waited for.
namespace detail {
bool launchDetached(std::function<void()> body);
}

// False when Windows has no thread to give (it is out of memory or handles): `work` has then not
// run and will not. The caller decides what that means.
template <class F>
[[nodiscard]] bool startDetached(F work) {
    try {
        auto held = std::make_shared<F>(std::move(work));
        return detail::launchDetached([held] { (*held)(); });
    } catch (const std::bad_alloc&) {
        return false;
    }
}

}   // namespace tw
