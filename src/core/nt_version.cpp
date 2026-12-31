#include "core/nt_version.h"

#include "core/nt.h"

namespace tw {

u32 osBuildNumber() {
    static const u32 build = [] {
        RTL_OSVERSIONINFOW version{sizeof(version)};
        return nt::ok(nt::RtlGetVersion(&version)) ? static_cast<u32>(version.dwBuildNumber) : 0u;
    }();
    return build;
}

}   // namespace tw
