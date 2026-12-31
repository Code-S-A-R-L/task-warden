// Logos of packaged (MSIX/UWP) apps, found through the package's manifest: see core/fileinfo.h. What the
// manifest and the names of the files say is read in core/fileinfo_manifest.cpp.
#include "core/fileinfo.h"

#include "core/fileinfo_files.h"
#include "core/fileinfo_manifest.h"
#include "core/machine_com.h"
#include "core/png.h"

#include <appmodel.h>
#include <objbase.h>
#include <shlwapi.h>

namespace tw {

namespace {

constexpr u64 kLargestManifest = 16u << 20;    // bytes
constexpr u64 kLargestLogoFile = 8u << 20;     // bytes
constexpr u32 kMostLogoPixels = 1024 * 1024;   // logos have a few hundred to an edge; more is not worth the memory
constexpr int kMaxLogoEdge = 1024;             // pixels: the largest logo that can be asked for
constexpr DWORD kLongestPath = 32768;          // characters
constexpr size_t kMaxVariants = 1024;          // files of one logo that are considered,
constexpr size_t kMaxQualifierFolders = 256;   // folders that are looked into for them,
constexpr int kMaxDecodes = 16;                // and pictures that are decoded, at most
constexpr unsigned kBarelyVisible = 16;        // of 255: a pixel this transparent counts as empty

// ---------------------------------------------------------------- files inside the package
// Where an open file or folder really is: every link followed, every short name spelled out. Empty
// when Windows does not say.
std::wstring finalPath(HANDLE h) {
    // (this form exists also for a volume without a letter)
    constexpr DWORD kForm = FILE_NAME_NORMALIZED | VOLUME_NAME_NT;
    const DWORD need = GetFinalPathNameByHandleW(h, nullptr, 0, kForm);
    if (!need || need > kLongestPath) return {};
    std::wstring s(need, L'\0');
    const DWORD got = GetFinalPathNameByHandleW(h, s.data(), need, kForm);
    if (!got || got >= need) return {};
    s.resize(got);
    return s;
}

// The folders a package's files may be in. Its manifest and its resource index name files, and
// whoever made the package wrote both: what they name is opened only when it is in one of these.
class PackageFolders {
public:
    bool add(const std::wstring& path) {
        const Handle dir(CreateFileW(longPath(path).c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        std::wstring really = dir ? finalPath(dir.get()) : std::wstring();
        if (really.empty()) return false;
        folders_.push_back({path + L"\\", std::move(really) + L"\\"});
        return true;
    }
    size_t count() const { return folders_.size(); }
    const std::wstring& path(size_t i) const { return folders_[i].path; }   // with a backslash at the end

    // Judged by its name alone, before anything on that path is touched.
    bool named(const std::wstring& path) const {
        const std::wstring full = fullPath(path);
        return std::any_of(folders_.begin(), folders_.end(),
                           [&](const Folder& f) { return startsWithI(full, f.path); });
    }

    // Reads a file that is neither a link nor, by way of a link on the path to it, somewhere else.
    bool read(const std::wstring& path, u64 limit, std::vector<u8>& out) const {
        if (!named(path)) return false;
        const Handle file(CreateFileW(longPath(path).c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!file || !GetFileInformationByHandle(file.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
            return false;
        const std::wstring really = finalPath(file.get());
        if (std::none_of(folders_.begin(), folders_.end(),
                         [&](const Folder& f) { return startsWithI(really, f.really); }))
            return false;
        const u64 size = (u64(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        if (!size || size > limit) return false;
        out.resize(size_t(size));
        DWORD got = 0;
        return ReadFile(file.get(), out.data(), DWORD(out.size()), &got, nullptr) && got == out.size();
    }

private:
    struct Folder {
        std::wstring path, really;
    };
    std::vector<Folder> folders_;
};

std::wstring packagePath(const std::wstring& fullName, bool external) {
    UINT32 len = 0;
    std::wstring buf;
    if (external) {
        // Sparse packages keep their content (logos included) in an external location. Windows 10 1903 and
        // later know of that: the function is asked for by name, and its enumeration (PackagePathType in
        // appmodel.h, which the headers show only to programs that need such a Windows) is written out.
        constexpr INT32 kEffectiveExternal = 5;
        using Fn = LONG(WINAPI*)(PCWSTR, INT32, UINT32*, PWSTR);
        const HMODULE kernelbase = GetModuleHandleW(L"kernelbase.dll");
        const auto fn =
            kernelbase
                ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(kernelbase, "GetPackagePathByFullName2")))
                : nullptr;
        if (!fn || fn(fullName.c_str(), kEffectiveExternal, &len, nullptr) != ERROR_INSUFFICIENT_BUFFER || !len)
            return {};
        buf.assign(len, L'\0');
        if (fn(fullName.c_str(), kEffectiveExternal, &len, buf.data()) != ERROR_SUCCESS) return {};
    } else {
        if (GetPackagePathByFullName(fullName.c_str(), &len, nullptr) != ERROR_INSUFFICIENT_BUFFER || !len) return {};
        buf.assign(len, L'\0');
        if (GetPackagePathByFullName(fullName.c_str(), &len, buf.data()) != ERROR_SUCCESS) return {};
    }
    buf.resize(wcsnlen(buf.c_str(), buf.size()));
    while (!buf.empty() && buf.back() == L'\\')
        buf.pop_back();
    return buf;
}

// A package that is part of Windows: in one of the folders for those, which only Windows' own installer
// can write to. (Not "Program Files\WindowsApps": what is in there was put there by Windows as well,
// but anybody can have made it.)
bool isPartOfWindows(const std::wstring& root) {
    const std::wstring full = fullPath(root);
    return startsWithI(full, windowsDir() + L"\\SystemApps\\") ||
           startsWithI(full, windowsDir() + L"\\ImmersiveControlPanel");
}

// ---------------------------------------------------------------- the picture files of a logo
struct LogoVariant {
    std::wstring path;
    package::LogoForm form;
};

// Collects the on-disk variants of `dir\base<qualifiers>ext` (in `dir`, or failing that one qualifier folder below).
std::vector<LogoVariant> findLogoVariants(const std::wstring& logoPath, int nominalPx) {
    const std::wstring dir = dirName(logoPath);
    const std::wstring file = baseName(logoPath);
    const size_t dot = file.find_last_of(L'.');
    if (dir.empty() || dot == std::wstring::npos || dot == 0) return {};
    const std::wstring base = file.substr(0, dot), ext = file.substr(dot);

    std::vector<LogoVariant> found;
    WIN32_FIND_DATAW fd;
    auto scan = [&](const std::wstring& folder, std::wstring_view folderQualifiers) {
        const FindHandle find(folder + L"\\" + base + L"*", fd);
        if (!find) return;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring_view name = fd.cFileName;
            if (name.size() < base.size() + ext.size() || !startsWithI(name, base) || !endsWithI(name, ext)) continue;
            std::wstring_view middle = name.substr(base.size(), name.size() - base.size() - ext.size());
            if (!middle.empty()) {
                if (middle.front() != L'.') continue;   // a different asset sharing the prefix
                middle.remove_prefix(1);
            }
            std::wstring qualifiers(folderQualifiers);
            if (!middle.empty()) qualifiers += (qualifiers.empty() ? L"" : L"_") + std::wstring(middle);
            LogoVariant v;
            if (!package::parseQualifiers(qualifiers, nominalPx, v.form)) continue;
            v.path = folder + L"\\" + fd.cFileName;
            found.push_back(std::move(v));
        } while (found.size() < kMaxVariants && FindNextFileW(find.get(), &fd));
    };

    scan(dir, {});
    if (found.empty()) {
        // Qualifiers may also be folders: Assets\en-US\Logo.png, Assets\scale-200\Logo.png.
        std::vector<std::wstring> folders;
        if (const FindHandle find(dir + L"\\*", fd, FindExSearchLimitToDirectories); find) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.')
                    folders.emplace_back(fd.cFileName);
            } while (folders.size() < kMaxQualifierFolders && FindNextFileW(find.get(), &fd));
        }
        for (const std::wstring& f : folders)
            scan(dir + L"\\" + f, f);
    }
    return found;
}

// Where the package's resource index says a logo lives. Needed when the manifest path is only a logical
// name that maps into another folder (Assets\<app>\<language>\...). Slow (the index is loaded): last resort.
std::wstring resolveThroughResourceIndex(const std::wstring& packageFullName, const std::wstring& relative) {
    const std::wstring reference = package::indexReference(packageFullName, relative);
    if (reference.empty() || !haveDll(L"shlwapi.dll")) return {};
    wchar_t resolved[1024] = L"";   // (a longer path is cut off, and then not found)
    {
        // The resource loader behind this call is a COM component; bring COM up only for this last resort.
        const ComApartment com(COINIT_MULTITHREADED);
        if (!com.usable() || FAILED(SHLoadIndirectString(reference.c_str(), resolved, _countof(resolved), nullptr)))
            return {};
    }
    return package::withoutQualifiers(resolved);
}

// ---------------------------------------------------------------- judging a picture
// System packages ship 1x1 transparent placeholders where a logo should be.
bool isBlank(const IconPixels& img) {
    for (size_t i = 3; i < img.bgra.size(); i += 4)
        if (img.bgra[i] >= kBarelyVisible) return false;
    return true;
}

// Store-app logos are often a bare white (or pale grey) shape meant to sit on a coloured plate.
bool isLightShape(const IconPixels& img) {
    constexpr unsigned kBright = 180;      // of 255: the least of its colours in a pixel that counts as light,
    constexpr unsigned kColourless = 40;   // and how far its colours may be apart
    constexpr unsigned kLightShare = 95;   // per cent of what is visible that has to be light
    // a shape leaves at least one part in this many empty; a full pale picture does not
    constexpr size_t kEmptyShare = 5;
    u64 total = 0, light = 0;
    size_t clear = 0;
    for (size_t i = 0; i + 3 < img.bgra.size(); i += 4) {
        const unsigned a = img.bgra[i + 3];
        if (a < kBarelyVisible) {
            ++clear;
            continue;
        }
        const auto [lo, hi] = std::minmax({img.bgra[i], img.bgra[i + 1], img.bgra[i + 2]});
        total += a;
        // Premultiplied, so compared against alpha.
        if (unsigned(lo) * 255 >= kBright * a && unsigned(hi - lo) * 255 <= kColourless * a) light += a;
    }
    return total > 0 && light * 100 >= total * kLightShare && clear * kEmptyShare >= img.bgra.size() / 4;
}

// ---------------------------------------------------------------- putting it together
// The best usable picture among the variants of one logo.
bool loadBestVariant(const PackageFolders& folders, const std::wstring& logoPath, int nominalPx, int sizePx,
                     PackageLogo& out) {
    if (!folders.named(logoPath)) return false;
    std::vector<LogoVariant> variants = findLogoVariants(logoPath, nominalPx);
    // Big enough first; then the preferred form; then the closest size (smallest sufficient, else largest).
    std::sort(variants.begin(), variants.end(), [&](const LogoVariant& a, const LogoVariant& b) {
        const bool aOk = a.form.px >= sizePx, bOk = b.form.px >= sizePx;
        if (aOk != bOk) return aOk;
        if (a.form.rank != b.form.rank) return a.form.rank < b.form.rank;
        if (a.form.px != b.form.px) return aOk ? a.form.px < b.form.px : a.form.px > b.form.px;
        return a.path < b.path;
    });
    int decoded = 0;
    for (const LogoVariant& v : variants) {
        std::vector<u8> file;
        if (!folders.read(v.path, kLargestLogoFile, file)) continue;
        if (++decoded > kMaxDecodes) break;
        IconPixels original;
        // (our own reader: no imaging component, no COM)
        if (!pngDecode(file.data(), file.size(), original, PngLimits{kMostLogoPixels})) continue;
        IconPixels fitted = original;
        fitPixels(fitted, sizePx);
        if (isBlank(fitted)) continue;
        out.wantsPlate = isLightShape(fitted);
        out.image = std::move(fitted);
        if (out.wantsPlate) out.original = std::move(original);
        return true;
    }
    return false;
}

bool findLogo(const std::wstring& packageFullName, const std::wstring& program, int sizePx, PackageLogo& out) {
    if (packageFullName.empty() || sizePx <= 0 || sizePx > kMaxLogoEdge) return false;
    const std::wstring root = packagePath(packageFullName, false);
    PackageFolders folders;
    std::vector<u8> file;
    if (root.empty() || !folders.add(root) || !folders.read(root + L"\\AppxManifest.xml", kLargestManifest, file))
        return false;
    const package::Manifest manifest = package::readManifest(package::decodeText(file), program);
    out.plateColor = manifest.background;
    const std::wstring external = packagePath(packageFullName, true);
    if (!external.empty() && !equalsI(external, root)) folders.add(external);

    // The index is a file of the package's own making, and Windows' reader for it (shlwapi, and the
    // resource loader behind it) is a large one. A copy with administrator rights gives it only those
    // of Windows' own packages; for others, whose logo is not where the manifest says, the caller
    // shows its built-in picture.
    bool indexUsable = !isElevated() || isPartOfWindows(root);
    for (const package::LogoRef& ref : manifest.logos) {
        const std::wstring relative = package::relativeLogoPath(ref.value);
        if (relative.empty()) continue;
        for (size_t i = 0; i < folders.count(); ++i)
            if (loadBestVariant(folders, folders.path(i) + relative, ref.nominalPx, sizePx, out)) return true;
        if (indexUsable) {
            const std::wstring resolved = resolveThroughResourceIndex(packageFullName, relative);
            // no usable index: asking again for the other logos only costs time
            if (resolved.empty())
                indexUsable = false;
            else if (loadBestVariant(folders, resolved, ref.nominalPx, sizePx, out))
                return true;
        }
    }
    return false;
}

}   // namespace

bool loadPackageLogo(const std::wstring& packageFullName, const std::wstring& program, int sizePx, PackageLogo& out) {
    out = {};
    const bool ok = answerOr(false, [&] { return findLogo(packageFullName, program, sizePx, out); });
    if (!ok) out = {};
    return ok;
}

}   // namespace tw
