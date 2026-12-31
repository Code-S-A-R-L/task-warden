// Facts about program files and the packages they come from: version resource, signature, hash, icon,
// package logo.
//
// All of it may take long (a disk, a network share, cryptography): never on the UI thread, not even
// for the default icon. Every function can be called from any thread. None of them throws: where
// there is no memory for the answer, it is the same as for a file that cannot be read. What the files
// contain is taken for what somebody may have made up.
#pragma once

#include "core/common.h"
#include "core/fileinfo_pixels.h"

namespace tw {

// ---------------------------------------------------------------- version resource
struct VersionInfo {
    std::wstring description;   // FileDescription
    std::wstring company;       // CompanyName
    std::wstring productName;
    std::wstring fileVersion;   // from the fixed file info: "10.0.26100.1"
    std::wstring productVersion;
    std::wstring originalName;
    std::wstring copyright;
};
bool readVersionInfo(const std::wstring& path, VersionInfo& out);

// ---------------------------------------------------------------- signature
enum class SignState : u8 {
    Unknown,    // not asked yet: for whoever keeps the answer. verifySignature never says this
    Valid,      // signature verifies and chains to a trusted root
    Unsigned,   // no embedded signature and not in any catalog
    Invalid,    // signature present but broken, expired without timestamp, or untrusted
    Error       // file could not be opened / verified
};
struct SignatureInfo {
    SignState state = SignState::Unknown;
    // the signing certificate's subject, to show: anybody can have a certificate made out to any
    // name
    std::wstring signer;
    // SHA-256 of the signing certificate, lower-case hex: who it is that signed (see sameSigner)
    std::wstring thumbprint;
    bool catalogSigned = false;   // verified through a system catalog rather than an embedded signature
};

// The catalogs that have been verified, so that the hundreds of system files each of them lists do
// not have it verified again. An entry holds while the catalog file is the same one, unchanged, and
// for an hour at the longest: a certificate can be withdrawn while this program runs.
class CatalogCache {
public:
    struct Stamp {   // which file it was, and its state
        u64 file = 0, size = 0, written = 0;
        u32 volume = 0;
        bool operator==(const Stamp&) const = default;
    };
    bool find(const std::wstring& catalog, const Stamp& stamp, SignatureInfo& out);
    void add(const std::wstring& catalog, const Stamp& stamp, const SignatureInfo& verified);
    void clear();
    size_t size();

private:
    struct Entry {
        Stamp stamp;
        double until = 0;
        std::wstring signer, thumbprint;
    };
    std::mutex mu_;
    std::unordered_map<std::wstring, Entry> entries_;
};

struct VerifyOptions {
    // Asked between the steps, each of which can read the whole file; true: give up (the result is Error).
    std::function<bool()> cancelled;
    // Null: the one the whole program shares.
    CatalogCache* catalogs = nullptr;
};

// Embedded Authenticode first, then system catalogs. Never does network revocation checks. Reads the
// file once for the embedded signature, and at most twice more to look it up in the catalogs. A file
// larger than any program Windows can start (4 GB) is not looked at.
SignatureInfo verifySignature(const std::wstring& path, const VerifyOptions& options = {});

// The same for the very file the caller holds open (GENERIC_READ, not overlapped): for a decision
// that what is done with the file afterwards, through the same handle, depends on. Its name is not
// looked up again, so nobody can put another file in its place in between; opened without
// FILE_SHARE_WRITE, the file cannot be written to either. `path` only tells the
// verification what the file is called. For programs (PE images) and for files that catalogs list;
// the embedded signature of any other kind of file is not looked at, because the parts of Windows
// that read those open the file by its name. The handle's file position is left as it was.
SignatureInfo verifySignature(HANDLE file, const std::wstring& path, const VerifyOptions& options = {});

// Both signatures are valid and were made with the same certificate.
bool sameSigner(const SignatureInfo& a, const SignatureInfo& b);

// ---------------------------------------------------------------- hash
// Told how far it has got, about every megabyte; false: give up.
using HashProgress = std::function<bool(u64 done, u64 size)>;
// Lower-case hex SHA-256 of the file contents. False, with an empty text, when the file cannot be
// read to its end, `keepGoing` said no, or the file is larger than any program Windows can start.
bool sha256File(const std::wstring& path, std::wstring& hexOut, const HashProgress& keepGoing = {});

// ---------------------------------------------------------------- icons
using IconPixels = PixelImage;
// The image's own icon at (close to) the requested pixel size; false if the file has none. Every picture in a
// program is checked before a decoder of Windows gets to see it. What is not a program (an .ico file) is left
// to Windows as a whole, and so is not read at all by a copy with administrator rights.
bool loadFileIcon(const std::wstring& path, int sizePx, IconPixels& out);
// The Windows default application icon, for images without one. As slow as the others when it is
// first asked for: it is read out of a file, too.
bool loadDefaultAppIcon(int sizePx, IconPixels& out);

// ---------------------------------------------------------------- logos of packaged (MSIX/UWP) apps
struct PackageLogo {
    IconPixels image;   // sizePx x sizePx, as its maker drew it
    // It is a bare white or pale grey shape, made to stand on a coloured plate: by itself it cannot
    // be seen on a light background. `original` is it at the size it was drawn at, to be fitted into
    // a plate; without wantsPlate that is empty.
    bool wantsPlate = false;
    IconPixels original;
    std::optional<u32> plateColor;   // 0xRRGGBB, when the package names one; otherwise it leaves the colour to Windows
};
// The logo of a package's application, as its AppxManifest names it. packageFullName as returned by
// GetPackageFullName. A package can hold several applications: `program` is the path of the one in
// question; the first is taken when it is none of them. False if the package or a suitable picture
// cannot be found. Only files inside the package's own folders are ever opened.
bool loadPackageLogo(const std::wstring& packageFullName, const std::wstring& program, int sizePx, PackageLogo& out);

}   // namespace tw
