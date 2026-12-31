#include "core/hardening.h"

namespace tw {

namespace {

std::atomic<u32> g_asked{0};
std::atomic<u32> g_inForce{0};

void record(Protection what, BOOL accepted) {
    g_asked.fetch_or(what);
    if (accepted) g_inForce.fetch_or(what);
}

struct ProtectionName {
    Protection what;
    const wchar_t* name;
};
const ProtectionName kProtectionNames[] = {
    {kHeapEndsOnCorruption, L"ending when the heap is corrupted"},
    {kDllsFromSystem32Only, L"DLLs from System32 only"},
    {kSafeSearchPath, L"the safe search path"},
    {kNoRemoteDlls, L"no DLLs from the network or from low-integrity programs"},
    {kNoExtensionPoints, L"no hook DLLs of other programs"},
    {kSystemFontsOnly, L"system fonts only"},
    {kNoForeignJunctions, L"not following junctions made by unprivileged users"},
};

}   // namespace

void hardenProcess() {
    record(kHeapEndsOnCorruption, HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0));
    // The current folder is not searched for DLLs, and nor is anything but System32. (Both are asked
    // for whatever the first one answers.)
    const BOOL notHere = SetDllDirectoryW(L""), systemOnly = SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    record(kDllsFromSystem32Only, notHere && systemOnly);
    record(kSafeSearchPath, SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT));

    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    images.PreferSystem32Images = 1;
    images.NoRemoteImages = 1;              // no DLLs from network shares
    images.NoLowMandatoryLabelImages = 1;   // nor ones a low-integrity process wrote
    record(kNoRemoteDlls, SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof(images)));

    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
    extensions.DisableExtensionPoints = 1;
    record(kNoExtensionPoints,
           SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &extensions, sizeof(extensions)));

    PROCESS_MITIGATION_FONT_DISABLE_POLICY fonts{};
    fonts.DisableNonSystemFonts = 1;
    record(kSystemFontsOnly, SetProcessMitigationPolicy(ProcessFontDisablePolicy, &fonts, sizeof(fonts)));
}

void hardenForRights() {
    if (!isElevated()) return;
    PROCESS_MITIGATION_REDIRECTION_TRUST_POLICY redirection{};
    redirection.EnforceRedirectionTrust = 1;
    record(kNoForeignJunctions,
           SetProcessMitigationPolicy(ProcessRedirectionTrustPolicy, &redirection, sizeof(redirection)));
}

HardeningState hardeningState() {
    return HardeningState{g_asked.load(), g_inForce.load()};
}

std::wstring hardeningText() {
    const HardeningState state = hardeningState();
    int asked = 0;
    std::wstring missing;
    for (const ProtectionName& p : kProtectionNames) {
        if (!(state.asked & p.what)) continue;
        ++asked;
        if (!(state.inForce & p.what)) missing += (missing.empty() ? L"" : L", ") + std::wstring(p.name);
    }
    return missing.empty() ? format(L"all %d in force", asked) : L"this Windows did not accept: " + missing;
}

}   // namespace tw
