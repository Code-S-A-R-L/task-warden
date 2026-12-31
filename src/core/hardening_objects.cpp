#include "core/hardening_objects.h"

#include <sddl.h>

#include "core/process_token.h"

namespace tw {

std::wstring randomName() {
    // Straight from the library that makes Windows' random numbers. The better known ways to it go
    // through others that may be missing or switched off (bcrypt.dll in essentials-only mode), and
    // the C runtime's rand_s ends the process when it does not find its own.
    using ProcessPrng = BOOL(WINAPI*)(PBYTE data, SIZE_T bytes);
    static const ProcessPrng generate = [] {
        const HMODULE library = LoadLibraryExW(L"bcryptprimitives.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return library ? reinterpret_cast<ProcessPrng>(GetProcAddress(library, "ProcessPrng")) : nullptr;
    }();
    u32 parts[4] = {};
    if (!generate || !generate(reinterpret_cast<PBYTE>(parts), sizeof(parts))) return {};
    return format(L"%08x%08x%08x%08x", parts[0], parts[1], parts[2], parts[3]);
}

ObjectSecurity::ObjectSecurity(Admit who, bool sealed) {
    if (!haveDll(L"advapi32.dll")) return;
    std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)";
    if (who == Admit::User) {
        const std::wstring user = ownUserSid();
        if (user.empty()) return;
        sddl += L"(A;;GA;;;" + user + L")";
    } else {
        // Windows lets an object's owner - this user - change its security whatever that says, unless
        // the owner is mentioned in it. After the administrators' entry, so that this user's elevated
        // programs, which are the owner's as well, have been let in before this one is looked at.
        sddl += L"(D;;GA;;;OW)";
    }
    if (sealed && isElevated()) sddl += L"S:(ML;;NW;;;HI)";   // high integrity, no write from below
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return;
    descriptor_ = sd;
    attributes_.nLength = sizeof(attributes_);
    attributes_.lpSecurityDescriptor = sd;
    attributes_.bInheritHandle = FALSE;
}

ObjectSecurity::~ObjectSecurity() {
    if (descriptor_) LocalFree(descriptor_);
}

}   // namespace tw
