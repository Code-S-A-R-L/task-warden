#include "core/common_firmware.h"

#include "core/common.h"

namespace tw {

u32 lastBiosTimeMs() {
    DWORD ms = 0;
    regReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", L"FwPOSTTime", ms);
    return ms;
}

}   // namespace tw
