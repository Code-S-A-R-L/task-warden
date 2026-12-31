#include "core/fileinfo_peres.h"

#include "core/fileinfo_files.h"

namespace tw {

namespace {

constexpr DWORD kLargestResource = 64u << 20;   // far above any icon or version block

// Only the two faults a mapped file can cause; anything else is a defect that must not be hidden.
int mappedFileFault(DWORD code) noexcept {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER
                                                                                 : EXCEPTION_CONTINUE_SEARCH;
}

bool guardedCopy(void* dst, const void* src, size_t n) {
    __try {
        memcpy(dst, src, n);
        return true;
    } __except (mappedFileFault(GetExceptionCode())) {
        return false;
    }
}

// Whether [data, data + size) lies in one mapping from end to end. Without this a size made up by the
// file would copy whatever happens to be mapped behind it. (Not compared with the module's own
// mapping: Windows answers for some resources from the language file or the .mun file beside it.)
bool withinOneMapping(const void* data, size_t size) {
    const u8* p = static_cast<const u8*>(data);
    const u8* const end = p + size;
    if (end < p) return false;
    void* mapping = nullptr;
    while (p < end) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(p, &mi, sizeof(mi)) || mi.State != MEM_COMMIT || mi.Type == MEM_PRIVATE) return false;
        if (mapping && mi.AllocationBase != mapping) return false;
        mapping = mi.AllocationBase;
        p = static_cast<const u8*>(mi.BaseAddress) + mi.RegionSize;
    }
    return true;
}

}   // namespace

DataModule::DataModule(const std::wstring& path)
    : h_(LoadLibraryExW(longPath(path).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {}

bool copyResource(HMODULE module, HRSRC res, std::vector<u8>& out) {
    const DWORD size = SizeofResource(module, res);
    const HGLOBAL loaded = LoadResource(module, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || !size || size > kLargestResource || !withinOneMapping(data, size)) return false;
    out.resize(size);
    return guardedCopy(out.data(), data, size);
}

}   // namespace tw
