#include "core/common.h"

#include "core/seams.h"

#include <delayimp.h>

namespace tw {
namespace {
FARPROC WINAPI onDelayLoad(unsigned event, PDelayLoadInfo info);
FARPROC WINAPI onDelayLoadFailure(unsigned event, PDelayLoadInfo info);
}   // namespace
}   // namespace tw
// The delay-load helper calls these before it loads a library, and when a library or a function in
// it is not there.
extern "C" const PfnDliHook __pfnDliNotifyHook2 = tw::onDelayLoad;
extern "C" const PfnDliHook __pfnDliFailureHook2 = tw::onDelayLoadFailure;

namespace tw {

constinit std::atomic<seam::DllStandIn> seam::dllStandIn{nullptr};

namespace {

// The name a DLL is known by here: lower case. In a fixed buffer, because the hooks run in the
// middle of any call the program makes and must not fail for want of memory. (No DLL this program
// uses has a name anywhere near as long.)
class DllName {
public:
    explicit DllName(const wchar_t* name) { set(name); }
    explicit DllName(const char* name) { set(name); }
    std::wstring_view view() const { return {text_, size_}; }
    const wchar_t* text() const { return text_; }
    // The three libraries the windowed program is built on. They are delay-loaded like the optional
    // ones (so that a system where they cannot be loaded still gets the rescue console), but they
    // are never switched off by essentials-only mode.
    bool foundation() const { return view() == L"user32.dll" || view() == L"gdi32.dll" || view() == L"advapi32.dll"; }

private:
    template <class C>
    void set(const C* name) {
        for (; *name && size_ + 1 < _countof(text_); ++name)
            text_[size_++] = (*name >= 'A' && *name <= 'Z') ? wchar_t(*name + 32) : wchar_t(*name);
        text_[size_] = 0;
    }
    wchar_t text_[64];
    size_t size_ = 0;
};

struct Answer {
    bool have = false;
    bool final = false;   // false: a no that is worth asking again
    u64 at = 0;           // when it was given (GetTickCount64)
};
constexpr u64 kAskAgainMs = 5000;

struct DllTable {
    std::mutex mu;
    std::unordered_map<std::wstring, Answer> known;
    u32 generation = 0;   // goes up when everything known is thrown away
    std::atomic<bool> essentialsOnly{false};

    // With `mu` held.
    void forget() {
        known.clear();
        ++generation;
    }
};
DllTable& dlls() {
    static DllTable& t = *new DllTable;   // never destroyed: threads may ask to the very end
    return t;
}

thread_local bool t_asking = false;   // this thread is inside haveDll()

// What is to be loaded instead of this DLL (core/seams.h); null: the DLL itself.
HMODULE standInFor(const DllName& name) noexcept {
    const seam::DllStandIn ask = seam::dllStandIn.load(std::memory_order_acquire);
    return ask ? ask(name.text(), name.foundation()) : nullptr;
}

// Whether a failure to load says something about the file, and not about the moment.
bool isFinalFailure(DWORD error) {
    switch (error) {
        case ERROR_MOD_NOT_FOUND:
        case ERROR_PROC_NOT_FOUND:
        case ERROR_FILE_NOT_FOUND:
        case ERROR_BAD_EXE_FORMAT:
        case ERROR_EXE_MACHINE_TYPE_MISMATCH:
        case ERROR_INVALID_IMAGE_HASH:
        case ERROR_FILE_CORRUPT:
        case ERROR_INVALID_DLL: return true;
        default: return false;
    }
}

// The spelling a DLL has in this program's delay-load table (import libraries differ), or null
// when it is not delay-loaded.
const char* delayTableName(const DllName& name) {
    const BYTE* base = reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!dir.Size) return nullptr;
    for (auto* d = reinterpret_cast<const ImgDelayDescr*>(base + dir.VirtualAddress); d->rvaDLLName; ++d) {
        const char* entry = reinterpret_cast<const char*>(base + d->rvaDLLName);
        if (DllName(entry).view() == name.view()) return entry;
    }
    return nullptr;
}

// The delay-load helper's way of saying "no such library" and "no such function in it".
bool isDelayLoadFailure(DWORD code) {
    return code == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
           code == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND);
}

// Resolves everything this program imports from a DLL, and returns a Win32 error code. The helper
// does not return a failure, it raises one: caught here, or a single missing function would end the
// program. (A function of its own, because __try and objects with destructors do not mix.)
DWORD resolveImports(const char* tableName) {
    __try {
        return (DWORD)HRESULT_CODE(__HrLoadAllImportsForDll(tableName));
    } __except (isDelayLoadFailure(GetExceptionCode()) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return GetExceptionCode() & 0xFFFF;
    }
}

DWORD loadAndBind(const DllName& name) {
    // System directory only: never pick up a planted DLL from the application or current folder.
    if (!LoadLibraryExW(name.text(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        const DWORD error = GetLastError();
        return error ? error : ERROR_GEN_FAILURE;
    }
    // Present is not enough: a damaged or mismatched copy can lack a function we import. Resolve
    // every one of them now. If one is missing the feature is off, rather than the program dying
    // the first time it is used.
    const char* table = delayTableName(name);
    return table ? resolveImports(table) : ERROR_SUCCESS;
}

// Written into the startup timeline, where a test, or a person looking for the cause, finds it.
void note(const wchar_t* what, const DllName& dll, const char* function = nullptr) noexcept {
    try {
        std::wstring text = std::wstring(what) + L": " + dll.text();
        if (function) text += L", " + widen(function);
        startupMark(std::move(text));
    } catch (...) {
        // Out of memory: the note is lost, the load goes on.
    }
}

// Delay-load notification: the program is about to use a DLL for the first time.
FARPROC WINAPI onDelayLoad(unsigned event, PDelayLoadInfo info) {
    if (event != dliNotePreLoadLibrary || !info || !info->szDll) return nullptr;
    const DllName name(info->szDll);
    if (!t_asking && !name.foundation()) note(L"used without asking", name);
    if (const HMODULE other = standInFor(name)) return reinterpret_cast<FARPROC>(other);
    // From the system directory and nowhere else, whatever the search path of the process is: a
    // DLL of that name beside the program or in the current folder is never the one loaded.
    return reinterpret_cast<FARPROC>(LoadLibraryExA(info->szDll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
}

// A library, or a function in it, is not there. There is nothing to offer instead: a stand-in
// function would have to claim success or failure in a way that only its caller understands. So it
// is written down, the DLL counts as absent from here on, and the helper raises its exception:
// caught in resolveImports() when haveDll() was asking, otherwise the end of this copy and the
// start of the next one (see core/resilience.h).
FARPROC WINAPI onDelayLoadFailure(unsigned event, PDelayLoadInfo info) {
    if ((event != dliFailLoadLib && event != dliFailGetProc) || !info || !info->szDll) return nullptr;
    const DllName name(info->szDll);
    const bool noFunction = event == dliFailGetProc;
    note(noFunction ? L"lacks a function this program needs" : L"could not be loaded", name,
         noFunction && info->dlp.fImportByName ? info->dlp.szProcName : nullptr);
    if (t_asking) return nullptr;   // haveDll() draws the conclusion itself
    try {
        DllTable& t = dlls();
        std::lock_guard lk(t.mu);
        t.known[std::wstring(name.view())] = {false, noFunction || isFinalFailure(info->dwLastError), GetTickCount64()};
    } catch (...) {
        // Out of memory: haveDll() finds out for itself.
    }
    return nullptr;
}

}   // namespace

bool haveDll(const wchar_t* dll) {
    const DllName name(dll);
    const std::wstring key(name.view());
    DllTable& t = dlls();
    u32 generation = 0;
    {
        std::lock_guard lk(t.mu);
        const auto it = t.known.find(key);
        if (it != t.known.end() &&
            (it->second.have || it->second.final || GetTickCount64() - it->second.at < kAskAgainMs))
            return it->second.have;
        generation = t.generation;
    }
    // Loading can take a while, so it happens outside the lock: a thread asking about a library that
    // is already known must never wait for another thread's load. (Two threads racing on the same
    // new name both load it, which is harmless.)
    Answer answer;
    if (standInFor(name) || (!name.foundation() && t.essentialsOnly.load())) {
        answer.final = true;
    } else {
        t_asking = true;
        const DWORD error = loadAndBind(name);
        t_asking = false;
        answer.have = error == ERROR_SUCCESS;
        answer.final = answer.have || isFinalFailure(error);
    }
    answer.at = GetTickCount64();
    std::lock_guard lk(t.mu);
    if (generation == t.generation) t.known[key] = answer;   // (else the rules changed while we looked)
    return answer.have;
}

bool bindDll(const wchar_t* name) {
    return haveDll(name);
}

void setEssentialsOnly(bool on) {
    DllTable& t = dlls();
    std::lock_guard lk(t.mu);
    if (t.essentialsOnly.exchange(on) != on) t.forget();
}
bool essentialsOnly() {
    return dlls().essentialsOnly.load(std::memory_order_relaxed);
}

void seam::forgetDllAnswers() {
    DllTable& t = dlls();
    std::lock_guard lk(t.mu);
    t.forget();
}

}   // namespace tw
