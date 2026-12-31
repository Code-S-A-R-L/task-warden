// SHA-256 of a file: see core/fileinfo.h.
#include "core/fileinfo.h"

#include "core/fileinfo_files.h"
#include "core/owned.h"
#include "core/resilience_resources.h"

#include <bcrypt.h>

namespace tw {

namespace {

constexpr size_t kHashChunk = 1 << 20;   // bytes read at a time

void closeAlgorithm(BCRYPT_ALG_HANDLE h) {
    BCryptCloseAlgorithmProvider(h, 0);
}
void destroyHash(BCRYPT_HASH_HANDLE h) {
    BCryptDestroyHash(h);
}
using HashAlgorithm = Owned<BCRYPT_ALG_HANDLE, closeAlgorithm>;
using HashState = Owned<BCRYPT_HASH_HANDLE, destroyHash>;

bool hashFile(const std::wstring& path, std::wstring& hexOut, const HashProgress& keepGoing) {
    if (path.empty() || !haveDll(L"bcrypt.dll")) return false;
    const Handle file = openForReading(path);
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size) || u64(size.QuadPart) > kLargestProgram) return false;

    HashAlgorithm algorithm;
    HashState hash;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(algorithm.put(), BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
        return false;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm.get(), hash.put(), nullptr, 0, nullptr, 0, 0))) return false;

    std::vector<u8> buffer(kHashChunk);
    u64 done = 0;
    for (;;) {
        if (keepGoing && !keepGoing(done, u64(size.QuadPart))) return false;
        heartbeat();   // (a large file takes its time, but it gets on)
        DWORD got = 0;
        if (!ReadFile(file.get(), buffer.data(), DWORD(buffer.size()), &got, nullptr)) return false;
        if (!got) break;
        done += got;
        if (done > kLargestProgram) return false;   // (it is being written to as fast as it is read)
        if (!BCRYPT_SUCCESS(BCryptHashData(hash.get(), buffer.data(), got, 0))) return false;
    }
    u8 digest[32];
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.get(), digest, sizeof(digest), 0))) return false;
    hexOut = hexText(digest, sizeof(digest), HexCase::Lower);
    return true;
}

}   // namespace

bool sha256File(const std::wstring& path, std::wstring& hexOut, const HashProgress& keepGoing) {
    hexOut.clear();
    return answerOr(false, [&] { return hashFile(path, hexOut, keepGoing); });
}

}   // namespace tw
