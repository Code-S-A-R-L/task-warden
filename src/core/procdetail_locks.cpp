// "What is locking this file?": the Restart Manager's answer, and the file system's own.
#include "core/procdetail_internal.h"

#include "core/fileinfo_files.h"
#include "core/services.h"

#include <restartmanager.h>

namespace tw {
namespace {
using namespace procdetail;

// Returns a Win32 error code; ERROR_SUCCESS with an empty list means nobody has the file open.
DWORD lockersFromRestartManager(const std::wstring& path, std::vector<LockingProcess>& out) {
    constexpr size_t kMaxProcesses = 65536;
    constexpr int kAttempts = 8;   // the list can grow between the sizing call and the real one
    if (!haveDll(L"rstrtmgr.dll")) return ERROR_MOD_NOT_FOUND;
    DWORD session = 0;
    wchar_t sessionKey[CCH_RM_SESSION_KEY + 1]{};
    DWORD rc = RmStartSession(&session, 0, sessionKey);
    if (rc != ERROR_SUCCESS) return rc;
    const ScopeExit endSession{[&] {
        RmEndSession(session);
    }};

    LPCWSTR files[] = {path.c_str()};
    rc = RmRegisterResources(session, 1, files, 0, nullptr, 0, nullptr);
    if (rc != ERROR_SUCCESS) return rc;

    std::vector<RM_PROCESS_INFO> infos;
    UINT needed = 0, count = 0;
    DWORD rebootReasons = 0;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        count = (UINT)infos.size();
        rc = RmGetList(session, &needed, &count, infos.empty() ? nullptr : infos.data(), &rebootReasons);
        if (rc != ERROR_MORE_DATA || needed > kMaxProcesses) break;
        infos.resize((size_t)needed + 4);
    }
    if (rc != ERROR_SUCCESS) return rc;
    count = std::min<UINT>(count, (UINT)infos.size());
    out.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const RM_PROCESS_INFO& info = infos[i];
        LockingProcess lp;
        lp.pid = info.Process.dwProcessId;
        lp.startTime = fileTimeToU64(info.Process.ProcessStartTime);
        lp.appName = boundedText(info.strAppName);
        lp.serviceName = boundedText(info.strServiceShortName);
        if (lp.appName.empty()) lp.appName = processImageName(lp.pid);
        out.push_back(std::move(lp));
    }
    return ERROR_SUCCESS;
}

// What the Restart Manager uses underneath: the file system's own list of processes that have the
// file open or mapped. Unlike the Restart Manager it does not fail when one of them is a protected
// system process (try any DLL that csrss.exe has loaded).
bool lockersFromFileSystem(const std::wstring& path, std::vector<LockingProcess>& out, InspectResult& r) {
    const Handle file(CreateFileW(longPath(path).c_str(), FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                                  nullptr));
    if (!file) return failWin32(r, GetLastError());
    // The answer is a list of process ids, 8 bytes each: the largest buffer has room for 131,000.
    constexpr size_t kFirstBytes = 0x4000, kMaxBytes = 0x100000;
    std::vector<u8> buf(kFirstBytes);
    NTSTATUS st = 0;
    for (;;) {
        nt::IoStatusBlock ioStatus{};
        st = nt::NtQueryInformationFile(file.get(), &ioStatus, buf.data(), (ULONG)buf.size(),
                                        nt::FileProcessIdsUsingFileInformation);
        if (!nt::bufferTooSmall(st) || buf.size() >= kMaxBytes) break;
        // The file system may say how much it needs. (Room for a few more: the list can grow.)
        const size_t needed = (size_t)std::min<ULONG_PTR>(ioStatus.Information, kMaxBytes) + 0x400;
        buf.resize(std::min(std::max(needed, buf.size() * 4), kMaxBytes));
    }
    if (!nt::ok(st)) return failStatus(r, st);
    const auto* list = reinterpret_cast<const nt::FileProcessIdsUsingFile*>(buf.data());
    const size_t capacity = (buf.size() - offsetof(nt::FileProcessIdsUsingFile, ProcessIdList)) / sizeof(ULONG_PTR);
    const size_t count = std::min<size_t>(list->NumberOfProcessIdsInList, capacity);
    if (!count) return true;

    std::unordered_map<u32, size_t> index;   // pid -> position in out
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        LockingProcess lp;
        lp.pid = (u32)list->ProcessIdList[i];
        if (index.emplace(lp.pid, out.size()).second) out.push_back(std::move(lp));
    }
    // Names and start times from the process list, which also covers processes we cannot open.
    forEachProcess([&](const nt::SystemProcessInfo& p, std::wstring_view image) {
        const auto it = index.find(pidOf(p));
        if (it == index.end()) return;
        out[it->second].appName.assign(image);
        out[it->second].startTime = (u64)p.CreateTime.QuadPart;
    });
    if (haveSecurityDll()) {
        for (const ServiceInfo& service : enumServices(false, false)) {
            const auto it = service.pid ? index.find(service.pid) : index.end();
            if (it == index.end()) continue;
            std::wstring& names = out[it->second].serviceName;
            if (!names.empty()) names += L", ";
            names += service.name;
        }
    }
    std::sort(out.begin(), out.end(), [](const LockingProcess& a, const LockingProcess& b) { return a.pid < b.pid; });
    return true;
}

bool lockersOf(const std::wstring& path, std::vector<LockingProcess>& out, InspectResult& r) {
    if (path.empty()) return fail(r, InspectFailure::BadRequest, L"No file was specified.");
    if (path.size() >= kLongestPathChars)
        return fail(r, InspectFailure::BadRequest, L"The path is too long.", ERROR_FILENAME_EXCED_RANGE);
    const std::wstring full = fullPath(path);
    if (full.empty())
        return fail(r, InspectFailure::BadRequest, L"That is not the path of a file.", ERROR_INVALID_NAME);
    const DWORD attrs = GetFileAttributesW(longPath(full).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return failWin32(r, GetLastError());
    if (attrs & FILE_ATTRIBUTE_DIRECTORY)
        return fail(
            r, InspectFailure::BadRequest,
            L"The Restart Manager can only check files, not folders. Search the handles for the folder path instead.");

    // The Restart Manager knows friendly application names, so it goes first. (It is not asked about a
    // path beyond MAX_PATH: nothing promises that its "nobody has the file open" means that file then.)
    const DWORD restartManager =
        full.size() < MAX_PATH ? lockersFromRestartManager(full, out) : ERROR_FILENAME_EXCED_RANGE;
    if (restartManager == ERROR_SUCCESS) return true;
    out.clear();
    if (lockersFromFileSystem(full, out, r)) return true;
    r.message += L" (The Restart Manager: " + errorMessage(restartManager) + L")";
    return false;
}

}   // namespace

InspectResult findLockingProcesses(const std::wstring& path, std::vector<LockingProcess>& out) {
    out.clear();
    InspectResult r = guarded([&](InspectResult& result) { return lockersOf(path, out, result); });
    if (!r) out.clear();
    return r;
}

}   // namespace tw
