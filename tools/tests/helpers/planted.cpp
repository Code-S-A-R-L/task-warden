// A DLL that tells on whoever loads it: the moment it is loaded into a process it writes a file
// named after itself and that process into the folder TW_PLANTED_MARK names. The security tests
// put copies of it, under the names of system DLLs, beside a copy of Task Warden and check that
// none of them is ever loaded (tools\tests\security-tests.ps1). Built by CMakeLists.txt when that suite
// asks for it (Build-Helper in tools\dev\msvc-env.ps1).
#include <windows.h>

#include <strsafe.h>

namespace {
constexpr DWORD kPathChars = 1024;

// The file name of a loaded module (null: the program itself); false when Windows does not say.
bool moduleFileName(HMODULE module, wchar_t (&path)[kPathChars], const wchar_t*& name) {
    const DWORD n = GetModuleFileNameW(module, path, kPathChars);
    if (n == 0 || n >= kPathChars) return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    name = slash ? slash + 1 : path;
    return true;
}
}   // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    wchar_t folder[kPathChars], dllPath[kPathChars], hostPath[kPathChars], mark[kPathChars * 2];
    const DWORD n = GetEnvironmentVariableW(L"TW_PLANTED_MARK", folder, kPathChars);
    const wchar_t *dll = nullptr, *host = nullptr;
    if (n == 0 || n >= kPathChars || !moduleFileName(self, dllPath, dll) || !moduleFileName(nullptr, hostPath, host))
        return TRUE;
    if (FAILED(StringCchPrintfW(mark, ARRAYSIZE(mark), L"%s\\loaded-%s-into-%s.txt", folder, dll, host))) return TRUE;
    const HANDLE f = CreateFileW(mark, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return TRUE;
}
