// The version resource of a program file, fetched out of it. The rest of core/fileinfo.h is in files of
// its own: fileinfo_version.cpp (what the resource says), fileinfo_signature.cpp, fileinfo_hash.cpp,
// fileinfo_icon.cpp and fileinfo_package.cpp (logos of packaged apps).
#include "core/fileinfo.h"

#include "core/fileinfo_files.h"
#include "core/fileinfo_version.h"

#include <winver.h>

namespace tw {

namespace {

constexpr DWORD kLargestVersionBlock = 4u << 20;   // bytes; real ones have a few thousand

bool readVersion(const std::wstring& path, VersionInfo& out) {
    if (path.empty() || !haveDll(L"version.dll")) return false;   // no version library: rows go without a description
    // Both flags: strings from the MUI satellite when there is one (descriptions in the user's language),
    // numbers from the image itself (a .mui keeps its own, usually stale, build number).
    const DWORD flags = FILE_VER_GET_LOCALISED | FILE_VER_GET_NEUTRAL;
    const std::wstring file = longPath(path);
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeExW(flags, file.c_str(), &ignored);
    if (!size || size > kLargestVersionBlock) return false;
    std::vector<u8> block(size);
    if (!GetFileVersionInfoExW(flags, file.c_str(), 0, size, block.data())) return false;
    if (!version::readBlock(block, out)) return false;
    // Strings taken from a satellite name the satellite ("NOTEPAD.EXE.MUI"); the image is what was asked about.
    if (endsWithI(out.originalName, L".mui") && !endsWithI(path, L".mui"))
        out.originalName.resize(out.originalName.size() - 4);
    return true;
}

}   // namespace

bool readVersionInfo(const std::wstring& path, VersionInfo& out) {
    out = {};
    const bool ok = answerOr(false, [&] { return readVersion(path, out); });
    if (!ok) out = {};
    return ok;
}

}   // namespace tw
