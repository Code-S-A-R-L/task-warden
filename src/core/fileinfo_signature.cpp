// Authenticode signatures, embedded and by catalog: see core/fileinfo.h.
#include "core/fileinfo.h"

#include "core/fileinfo_files.h"
#include "core/owned.h"
#include "core/resilience_resources.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <bcrypt.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <mscat.h>
#include <softpub.h>
// clang-format on

namespace tw {

namespace {

constexpr DWORD kLongestSigner = 512;    // characters of a certificate's name that are kept
constexpr int kMaxCatalogs = 8;          // catalogs that are tried for one file
constexpr double kCatalogAge = 3600.0;   // seconds a verified catalog is believed
constexpr size_t kMaxCachedCatalogs = 512;

SignatureInfo outcome(SignState state) {
    SignatureInfo r;
    r.state = state;
    return r;
}

SignState classifyTrust(LONG status, DWORD lastError) {
    const HRESULT hr = static_cast<HRESULT>(status);
    switch (hr) {
        case S_OK: return SignState::Valid;
        case TRUST_E_NOSIGNATURE:
            // Also reported for a signature that is present but unreadable; only the last error tells the two apart.
            if (lastError == 0 || lastError == static_cast<DWORD>(TRUST_E_NOSIGNATURE) ||
                lastError == static_cast<DWORD>(TRUST_E_SUBJECT_FORM_UNKNOWN) ||
                lastError == static_cast<DWORD>(TRUST_E_PROVIDER_UNKNOWN))
                return SignState::Unsigned;
            return SignState::Invalid;
        case TRUST_E_SUBJECT_FORM_UNKNOWN:   // not a file type that can carry a signature
        case TRUST_E_PROVIDER_UNKNOWN: return SignState::Unsigned;
        case TRUST_E_SYSTEM_ERROR:
        case CRYPT_E_FILE_ERROR: return SignState::Error;
        default: break;
    }
    // Everything the trust and certificate providers report (bad digest, untrusted root, expired, distrusted...).
    const int facility = HRESULT_FACILITY(hr);
    if (FAILED(hr) && (facility == FACILITY_CERT || facility == FACILITY_SSPI)) return SignState::Invalid;
    return SignState::Error;
}

// The certificate the file was signed with: its name to show, its thumbprint to go by.
void readSigner(HANDLE stateData, SignatureInfo& out) {
    if (!stateData) return;
    CRYPT_PROVIDER_DATA* prov = WTHelperProvDataFromStateData(stateData);
    CRYPT_PROVIDER_SGNR* signer = prov ? WTHelperGetProvSignerFromChain(prov, 0, FALSE, 0) : nullptr;
    CRYPT_PROVIDER_CERT* chainEnd = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
    const CERT_CONTEXT* cert = chainEnd ? chainEnd->pCert : nullptr;
    if (!cert) return;

    std::wstring name(kLongestSigner + 1, L'\0');
    const DWORD got = CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name.data(),
                                         static_cast<DWORD>(name.size()));
    name.resize(wcsnlen(name.data(), std::min<size_t>(got, name.size())));
    out.signer = trim(name);

    BYTE digest[32];
    DWORD size = sizeof(digest);
    if (cert->pbCertEncoded && cert->cbCertEncoded &&
        CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr, cert->pbCertEncoded, cert->cbCertEncoded, digest,
                              &size) &&
        size == sizeof(digest))
        out.thumbprint = hexText(digest, size, HexCase::Lower);
}

// Runs one verification and always releases the provider state. Offline: no revocation, no URL retrieval.
SignatureInfo runWinVerifyTrust(WINTRUST_DATA& wd) {
    heartbeat();   // (one step of several, each of which can read a whole file)
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    wd.cbStruct = sizeof(wd);
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;

    SetLastError(0);
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    const DWORD lastError = GetLastError();
    const ScopeExit release{[&] {
        wd.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    }};
    SignatureInfo out = outcome(classifyTrust(status, lastError));
    readSigner(wd.hWVTStateData, out);
    return out;
}

enum class CertTable { Unknown, Absent, Declared };   // Unknown: not a PE image, or a header we cannot read

bool readAt(HANDLE file, DWORD offset, void* out, DWORD size, DWORD& got) {
    OVERLAPPED at{};
    at.Offset = offset;
    got = 0;
    return ReadFile(file, out, size, &got, &at) != 0;
}

// Whether a PE image's header declares a certificate table, the only place an embedded signature can live.
CertTable peCertificateTable(HANDLE file) {
    DWORD got = 0;
    IMAGE_DOS_HEADER dos;
    if (!readAt(file, 0, &dos, sizeof(dos), got) || got != sizeof(dos)) return CertTable::Unknown;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < LONG(sizeof(dos))) return CertTable::Unknown;
    IMAGE_NT_HEADERS64 h64{};
    IMAGE_NT_HEADERS32 h32{};
    if (!readAt(file, static_cast<DWORD>(dos.e_lfanew), &h64, sizeof(h64), got) || got != sizeof(h64))
        return CertTable::Unknown;
    memcpy(&h32, &h64, sizeof(h32));
    if (h64.Signature != IMAGE_NT_SIGNATURE) return CertTable::Unknown;
    const IMAGE_DATA_DIRECTORY* dirs = nullptr;
    DWORD count = 0;
    if (h64.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        dirs = h64.OptionalHeader.DataDirectory;
        count = h64.OptionalHeader.NumberOfRvaAndSizes;
    } else if (h32.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        dirs = h32.OptionalHeader.DataDirectory;
        count = h32.OptionalHeader.NumberOfRvaAndSizes;
    } else {
        return CertTable::Unknown;
    }
    if (count <= IMAGE_DIRECTORY_ENTRY_SECURITY) return CertTable::Absent;
    const IMAGE_DATA_DIRECTORY& security = dirs[IMAGE_DIRECTORY_ENTRY_SECURITY];
    return security.VirtualAddress && security.Size ? CertTable::Declared : CertTable::Absent;
}

SignatureInfo verifyEmbedded(HANDLE file, const std::wstring& path, CertTable table) {
    WINTRUST_FILE_INFO fi{};
    fi.cbStruct = sizeof(fi);
    fi.pcwszFilePath = path.c_str();
    fi.hFile = file;
    WINTRUST_DATA wd{};
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    SignatureInfo r = runWinVerifyTrust(wd);
    // A declared table that yields no signature is a truncated or mangled one, not an unsigned file.
    if (r.state == SignState::Unsigned && table == CertTable::Declared) r.state = SignState::Invalid;
    return r;
}

void closeCatalogAdmin(HCATADMIN admin) {
    CryptCATAdminReleaseContext(admin, 0);
}
using CatalogAdmin = Owned<HCATADMIN, closeCatalogAdmin>;

// The catalogs of the system's database that list one hash, one after the other.
class CatalogSearch {
public:
    CatalogSearch(HCATADMIN admin, BYTE* hash, DWORD size) noexcept : admin_(admin), hash_(hash), size_(size) {}
    CatalogSearch(const CatalogSearch&) = delete;
    CatalogSearch& operator=(const CatalogSearch&) = delete;
    ~CatalogSearch() {
        if (current_) CryptCATAdminReleaseCatalogContext(admin_, current_, 0);
    }
    HCATINFO next() noexcept {
        current_ = CryptCATAdminEnumCatalogFromHash(admin_, hash_, size_, 0, &current_);   // (releases the one before)
        return current_;
    }

private:
    HCATADMIN admin_;
    BYTE* hash_;
    DWORD size_;
    HCATINFO current_ = nullptr;
};

// Opens a catalog so that nobody can write to it for as long as it is held, and says which file it is.
Handle holdCatalog(const wchar_t* path, CatalogCache::Stamp& stamp) {
    Handle file(CreateFileW(longPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || !GetFileInformationByHandle(file.get(), &info)) return Handle();
    stamp.volume = info.dwVolumeSerialNumber;
    stamp.file = (u64(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    stamp.size = (u64(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    stamp.written = fileTimeToU64(info.ftLastWriteTime);
    return file;
}

// Looks the file's hash up in the system catalog database and verifies the catalog that lists it.
// Unsigned when no catalog knows the file. That a catalog lists the file follows from the database;
// verifying a catalog of several megabytes again for each of its files would take ~5 ms a file.
SignatureInfo verifyCatalog(HANDLE file, const std::wstring& path, CatalogCache& cache,
                            const std::function<bool()>& cancelled) {
    static const GUID kSystemCatalogs = DRIVER_ACTION_VERIFY;
    // the most telling non-valid verdict among the catalogs that list the file
    SignatureInfo failed = outcome(SignState::Error);
    bool searched = false;   // the catalog database could be queried at all

    // Current catalogs index SHA-256 hashes; older third-party driver catalogs only SHA-1. Each takes
    // reading the whole file, so the second is only made when the first is not listed anywhere.
    for (const wchar_t* algorithm : {BCRYPT_SHA256_ALGORITHM, BCRYPT_SHA1_ALGORITHM}) {
        if (cancelled && cancelled()) return outcome(SignState::Error);
        heartbeat();
        CatalogAdmin admin;
        if (!CryptCATAdminAcquireContext2(admin.put(), &kSystemCatalogs, algorithm, nullptr, 0)) continue;
        BYTE hash[64];
        DWORD hashLen = sizeof(hash);
        if (!CryptCATAdminCalcHashFromFileHandle2(admin.get(), file, &hashLen, hash, 0) || hashLen > sizeof(hash))
            continue;
        searched = true;
        std::wstring tag = hexText(hash, hashLen, HexCase::Upper);   // the name of the file's entry in a catalog

        bool listed = false;
        CatalogSearch search(admin.get(), hash, hashLen);
        for (int tries = 0; tries < kMaxCatalogs; ++tries) {
            const HCATINFO catalog = search.next();
            if (!catalog) break;
            CATALOG_INFO ci{};
            ci.cbStruct = sizeof(ci);
            if (!CryptCATCatalogInfoFromContext(catalog, &ci, 0)) continue;
            listed = true;

            // Held while it is verified: what is remembered is the file that was looked at.
            const std::wstring cacheKey = toLower(ci.wszCatalogFile);
            CatalogCache::Stamp stamp;
            const Handle held = holdCatalog(ci.wszCatalogFile, stamp);
            SignatureInfo known = outcome(SignState::Valid);
            if (held && cache.find(cacheKey, stamp, known)) return known;

            WINTRUST_CATALOG_INFO wci{};
            wci.cbStruct = sizeof(wci);
            wci.pcwszCatalogFilePath = ci.wszCatalogFile;
            wci.pcwszMemberFilePath = path.c_str();
            wci.pcwszMemberTag = tag.c_str();
            wci.hMemberFile = file;
            wci.pbCalculatedFileHash = hash;
            wci.cbCalculatedFileHash = hashLen;
            wci.hCatAdmin = admin.get();
            WINTRUST_DATA wd{};
            wd.dwUnionChoice = WTD_CHOICE_CATALOG;
            wd.pCatalog = &wci;

            SignatureInfo r = runWinVerifyTrust(wd);
            if (r.state == SignState::Valid) {
                if (held) cache.add(cacheKey, stamp, r);
                return r;
            }
            // a listed catalog that is itself unsigned
            if (r.state == SignState::Unsigned) r.state = SignState::Invalid;
            if (failed.state != SignState::Invalid) failed = std::move(r);
        }
        if (listed) return failed;
    }
    return outcome(searched ? SignState::Unsigned : SignState::Error);
}

// Never destroyed: a verification on another thread may still be under way when the program ends.
CatalogCache& sharedCatalogs() {
    static CatalogCache* const shared = new CatalogCache;
    return *shared;
}

SignatureInfo verifyOpen(HANDLE file, const std::wstring& path, const VerifyOptions& options, bool onlyThisHandle) {
    LARGE_INTEGER size{};
    if (!file || file == INVALID_HANDLE_VALUE || !haveDll(L"wintrust.dll") || !haveDll(L"crypt32.dll"))
        return outcome(SignState::Error);
    if (!GetFileSizeEx(file, &size) || u64(size.QuadPart) > kLargestProgram) return outcome(SignState::Error);

    // (Before the first step as well: checking the signature inside the file reads all of it.)
    if (options.cancelled && options.cancelled()) return outcome(SignState::Error);
    // Most system images have no certificate table; asking WinVerifyTrust to discover that costs 2-3 ms a file.
    const CertTable table = peCertificateTable(file);
    SetFilePointerEx(file, LARGE_INTEGER{}, nullptr, FILE_BEGIN);   // the libraries read the handle from the top
    SignatureInfo embedded = outcome(SignState::Unsigned);
    if (table == CertTable::Declared || (table == CertTable::Unknown && !onlyThisHandle))
        embedded = verifyEmbedded(file, path, table);
    if (embedded.state == SignState::Valid) return embedded;
    // Also consulted after a bad embedded signature: drivers often carry a stale vendor signature
    // next to a good catalog entry.
    SetFilePointerEx(file, LARGE_INTEGER{}, nullptr, FILE_BEGIN);
    SignatureInfo catalog =
        verifyCatalog(file, path, options.catalogs ? *options.catalogs : sharedCatalogs(), options.cancelled);
    catalog.catalogSigned = catalog.state == SignState::Valid || catalog.state == SignState::Invalid;
    if (catalog.state == SignState::Valid) return catalog;
    if (embedded.state == SignState::Invalid) return embedded;
    if (catalog.state == SignState::Invalid) return catalog;
    const bool unknown = embedded.state == SignState::Error || catalog.state == SignState::Error;
    return outcome(unknown ? SignState::Error : SignState::Unsigned);
}

}   // namespace

bool CatalogCache::find(const std::wstring& catalog, const Stamp& stamp, SignatureInfo& out) {
    std::lock_guard lk(mu_);
    const auto it = entries_.find(catalog);
    if (it == entries_.end() || !(it->second.stamp == stamp) || monotonicSeconds() >= it->second.until) return false;
    out.signer = it->second.signer;
    out.thumbprint = it->second.thumbprint;
    return true;
}

void CatalogCache::add(const std::wstring& catalog, const Stamp& stamp, const SignatureInfo& verified) {
    const double now = monotonicSeconds();
    std::lock_guard lk(mu_);
    if (entries_.size() >= kMaxCachedCatalogs)
        std::erase_if(entries_, [&](const auto& e) { return now >= e.second.until; });
    if (entries_.size() >= kMaxCachedCatalogs) entries_.clear();
    entries_.insert_or_assign(catalog, Entry{stamp, now + kCatalogAge, verified.signer, verified.thumbprint});
}

void CatalogCache::clear() {
    std::lock_guard lk(mu_);
    entries_.clear();
}

size_t CatalogCache::size() {
    std::lock_guard lk(mu_);
    return entries_.size();
}

SignatureInfo verifySignature(const std::wstring& path, const VerifyOptions& options) {
    return answerOr(outcome(SignState::Error), [&] {
        if (path.empty()) return outcome(SignState::Error);
        const Handle file = openForReading(path);
        return verifyOpen(file.get(), longPath(path), options, false);
    });
}

SignatureInfo verifySignature(HANDLE file, const std::wstring& path, const VerifyOptions& options) {
    LARGE_INTEGER position{};
    if (!SetFilePointerEx(file, LARGE_INTEGER{}, &position, FILE_CURRENT)) return outcome(SignState::Error);
    const ScopeExit restore{[&] {
        SetFilePointerEx(file, position, nullptr, FILE_BEGIN);
    }};
    return answerOr(outcome(SignState::Error), [&] { return verifyOpen(file, longPath(path), options, true); });
}

bool sameSigner(const SignatureInfo& a, const SignatureInfo& b) {
    return a.state == SignState::Valid && b.state == SignState::Valid && !a.thumbprint.empty() &&
           a.thumbprint == b.thumbprint;
}

}   // namespace tw
