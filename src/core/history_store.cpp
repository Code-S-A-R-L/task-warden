#include "core/history_store.h"

#include <sddl.h>

#include "core/fileinfo_files.h"
#include "core/hardening.h"
#include "core/machine.h"

namespace tw {
namespace hist {

namespace {

constexpr u64 kLargestFile = 64ull << 20;   // a file is closed at 8 MB (see pieceLimit)

// Hands a file to the reader one line at a time, reading it a piece at a time. Returns a Windows error
// code. Reading stops at the next piece once `giveUp` (may be null) is set.
DWORD readFile(const std::wstring& path, Reader& reader, const std::atomic<bool>* giveUp) {
    // (whoever writes, renames or deletes it meanwhile: "clear" must not fail because somebody
    // reads)
    const Handle f = openForReading(path);
    if (!f) return GetLastError();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.get(), &size)) return GetLastError();
    if ((u64)size.QuadPart > kLargestFile) return ERROR_FILE_TOO_LARGE;
    constexpr DWORD kPiece = 256 * 1024;
    std::string buf(kPiece, '\0');
    LineCutter lines(reader);
    for (;;) {
        DWORD got = 0;
        const DWORD error = ReadFile(f.get(), buf.data(), kPiece, &got, nullptr) ? ERROR_SUCCESS : GetLastError();
        lines.piece(std::string_view(buf).substr(0, got));
        if (error != ERROR_SUCCESS) return error;
        if (got == 0 || (giveUp && giveUp->load(std::memory_order_relaxed))) return ERROR_SUCCESS;
    }
}

struct Listed {
    u64 key = 0, bytes = 0;
};
// The history files of a folder, oldest first. Files with other names are not ours: they are
// neither read nor counted nor deleted.
std::vector<Listed> listPieces(const std::wstring& dir) {
    std::vector<Listed> out;
    WIN32_FIND_DATAW fd{};
    const FindHandle find(dir + L"\\processes-*", fd);
    if (!find) return out;
    do {
        u64 key = 0;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && parsePieceName(fd.cFileName, key))
            out.push_back(Listed{key, (u64)fd.nFileSizeHigh << 32 | fd.nFileSizeLow});
    } while (FindNextFileW(find.get(), &fd));
    std::sort(out.begin(), out.end(), [](const Listed& a, const Listed& b) { return a.key < b.key; });
    return out;
}

}   // namespace

void LineCutter::piece(std::string_view bytes) {
    rest_.append(bytes);
    size_t at = 0;
    for (size_t nl = rest_.find('\n'); nl != std::string::npos; nl = rest_.find('\n', at)) {
        if (skipping_ || nl - at > kLongestLine)
            reader_.lineTooLong();
        else
            reader_.line(std::string_view(rest_).substr(at, nl - at));
        skipping_ = false;
        at = nl + 1;
    }
    rest_.erase(0, at);
    if (rest_.size() > kLongestLine) {
        rest_.clear();
        skipping_ = true;
    }
}

Loaded loadFolder(const std::wstring& dir, size_t most, const std::atomic<bool>* giveUp) {
    Loaded out;
    if (dir.empty()) return out;
    out.result.problem = folderProblem(dir);
    if (!out.result.problem.empty()) return out;
    Reader reader(most);
    for (const Listed& piece : listPieces(dir)) {
        if (giveUp && giveUp->load(std::memory_order_relaxed)) break;
        const std::wstring path = dir + L"\\" + pieceName(piece.key);
        reader.beginFile(piece.key);
        const DWORD error = readFile(path, reader, giveUp);
        const bool refused = error == ERROR_SUCCESS && piece.bytes && reader.fileRefused();
        if (error == ERROR_SUCCESS && !refused) {
            ++out.result.files;
            continue;
        }
        ++out.result.filesSkipped;
        const std::wstring why =
            refused ? std::wstring(L"it is not a history file of this version") : errorMessage(error);
        if (out.result.problem.empty()) out.result.problem = path + L" could not be read: " + why;
    }
    out.result.linesRejected = reader.rejected();
    reader.finish(out.records, &out.pieces);
    return out;
}

// ---------------------------------------------------------------- the folder
namespace {

// Only a copy with administrator rights has something to lose here: it goes by what it reads.
bool mustBeProtected() {
    return isElevated() && thisMachine().historiesApart();
}

std::wstring environment(const wchar_t* name) {
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (!need) return {};
    std::wstring value(need, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, value.data(), need);
    value.resize(got < need ? got : 0);
    const bool absolute = value.size() > 3 && ((value[1] == L':' && value[2] == L'\\') || value.starts_with(L"\\\\"));
    return absolute ? value : std::wstring();
}

// C:\ProgramData, from the machine's own settings. They spell the drive as %SystemDrive%: that is
// filled in from where Windows is, not from the environment, which whoever started this copy could
// have made up.
std::wstring programData() {
    const std::wstring drive = windowsDir().substr(0, 2);
    std::wstring path;
    if (haveDll(L"advapi32.dll"))
        regReadStringRaw(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
                         L"ProgramData", path, KEY_WOW64_64KEY);
    constexpr std::wstring_view kDrive = L"%SystemDrive%";
    if (startsWithI(path, kDrive)) path = drive + path.substr(kDrive.size());
    const bool plain = path.size() > 3 && path[1] == L':' && path[2] == L'\\' && path.find(L'%') == std::wstring::npos;
    return plain ? path : drive + L"\\ProgramData";
}

// What is wrong with a folder that is to hold what administrators may see and trust. Null: nothing,
// or it is not there.
const wchar_t* folderFault(const std::wstring& dir) {
    if (!haveDll(L"advapi32.dll"))
        return L"Windows' security functions are not available, so nobody can tell who may write to it";
    const Handle h(CreateFileW(longPath(dir).c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, kShareAll, nullptr,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!h) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? nullptr : L"it could not be looked at";
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h.get(), &info)) return L"it could not be looked at";
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return L"it is a link to another place";
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return L"it is not a folder";
    constexpr SECURITY_INFORMATION kWanted = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD need = 0;
    GetKernelObjectSecurity(h.get(), kWanted, nullptr, 0, &need);
    std::vector<u8> descriptor(std::max<DWORD>(need, SECURITY_DESCRIPTOR_MIN_LENGTH));
    if (!GetKernelObjectSecurity(h.get(), kWanted, descriptor.data(), (DWORD)descriptor.size(), &need))
        return L"its permissions could not be read";
    return notProtected(descriptor.data());
}

}   // namespace

const wchar_t* notProtected(PSECURITY_DESCRIPTOR descriptor) {
    const auto trusted = [](PSID sid) {
        return sid && IsValidSid(sid) &&
               (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid));
    };
    PSID owner = nullptr;
    PACL acl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(descriptor, &owner, &defaulted) || !trusted(owner))
        return L"it does not belong to the administrators of this computer";
    if (!GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted) || !present || !acl)
        return L"everybody may write to it";
    // Whatever changes the folder, what is in it, or who may do that.
    constexpr ACCESS_MASK kWrite = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                                   FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL |
                                   MAXIMUM_ALLOWED;
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(acl, i, &ace)) return L"its permissions could not be read";
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            return L"it has permissions of a kind this program does not know";
        // (An entry that only applies to the files made in it counts as well: those are ours, too.)
        auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
        if ((allowed->Mask & kWrite) && !trusted(&allowed->SidStart))
            return L"others than administrators may write to it";
    }
    return nullptr;
}

bool folderExists(const std::wstring& dir) {
    const DWORD attributes = dir.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(longPath(dir).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring folderProblem(const std::wstring& dir) {
    if (!mustBeProtected()) return {};
    const auto fault = [](const std::wstring& folder) {
        const wchar_t* wrong = folderFault(folder);
        return wrong ? L"The folder " + folder + L" is not used for the history of a copy with administrator rights: " +
                           wrong + L"."
                     : std::wstring();
    };
    // Everybody may make folders in ProgramData, so the program's own folder there has to stand the
    // test as well: whoever may rename what is in it could put another "history" in its place.
    if (equalsI(dir, historyDir()))
        if (std::wstring problem = fault(dirName(dir)); !problem.empty()) return problem;
    return fault(dir);
}

std::wstring prepareFolder(const std::wstring& dir) {
    if (dir.empty()) return L"There is no folder to keep the history in.";
    DWORD error = ERROR_SUCCESS;
    if (mustBeProtected()) {
        if (!haveDll(L"advapi32.dll")) return folderProblem(dir);
        // Owner and permissions are given as the folder is made: there is no moment at which
        // somebody else could have opened it.
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
                                                                  SDDL_REVISION_1, &descriptor, nullptr))
            return L"The history folder could not be protected: " + errorMessage(GetLastError());
        SECURITY_ATTRIBUTES closed{sizeof(closed), descriptor, FALSE};
        if (equalsI(dir, historyDir())) CreateDirectoryW(longPath(dirName(dir)).c_str(), &closed);
        if (!CreateDirectoryW(longPath(dir).c_str(), &closed)) error = GetLastError();
        LocalFree(descriptor);
    } else {
        // With every folder on the way that is not there yet. (When that fails, the last step says why.)
        const std::wstring full = longPath(fullPath(dir));
        if (!createFolders(full) && !CreateDirectoryW(full.c_str(), nullptr)) error = GetLastError();
    }
    if (!folderExists(dir)) return L"The history folder " + dir + L" could not be made: " + errorMessage(error);
    return folderProblem(dir);
}

// ---------------------------------------------------------------- the files
namespace {

constexpr wchar_t kPrefix[] = L"processes-", kSuffix[] = L".tsv", kLockName[] = L"history.lock";
constexpr u64 kDay = 86'400 * kFileTimeSecond;

// 00:00 (UTC) of a day given as yyyymmdd, or 0 when there is no such day.
u64 startOfDay(u32 day) {
    SYSTEMTIME st{};
    st.wYear = (WORD)(day / 10'000);
    st.wMonth = (WORD)(day / 100 % 100);
    st.wDay = (WORD)(day % 100);
    FILETIME ft{};
    return day <= 99'991'231 && SystemTimeToFileTime(&st, &ft) ? fileTimeToU64(ft) : 0;
}

u32 dayOfKey(u64 key) {
    return (u32)(key / kPiecesPerDay);
}

// How large a file may get: small enough that deleting the oldest one costs little of the history.
u64 pieceLimit(const Limits& limits) {
    constexpr u64 kLargest = 8ull << 20, kSmallest = 64ull << 10;
    return limits.maxBytes ? std::clamp(limits.maxBytes / 8, kSmallest, kLargest) : kLargest;
}

}   // namespace

u32 dayOf(u64 fileTime) {
    const FILETIME ft{(DWORD)fileTime, (DWORD)(fileTime >> 32)};
    SYSTEMTIME st{};
    return FileTimeToSystemTime(&ft, &st) ? st.wYear * 10'000u + st.wMonth * 100u + st.wDay : 0;
}

std::wstring pieceName(u64 key) {
    const u32 number = (u32)(key % kPiecesPerDay);
    return number <= 1 ? format(L"%s%08u%s", kPrefix, dayOfKey(key), kSuffix)
                       : format(L"%s%08u-%03u%s", kPrefix, dayOfKey(key), number, kSuffix);
}

bool parsePieceName(std::wstring_view name, u64& key) {
    constexpr size_t kPrefixChars = std::size(kPrefix) - 1, kSuffixChars = std::size(kSuffix) - 1, kDayChars = 8;
    if (name.size() < kPrefixChars + kDayChars + kSuffixChars) return false;
    u64 digits = 0;
    u32 count = 0;
    for (const wchar_t ch : name.substr(kPrefixChars, name.size() - kPrefixChars - kSuffixChars)) {
        if (ch >= L'0' && ch <= L'9' && ++count <= kDayChars + 5)
            digits = digits * 10 + (u64)(ch - L'0');
        else if (ch != L'-' || count != kDayChars)
            return false;
    }
    u64 perDay = 1;
    for (u32 i = kDayChars; i < count; ++i)
        perDay *= 10;
    const u32 day = (u32)(digits / perDay), number = count > kDayChars ? (u32)(digits % perDay) : 1;
    key = pieceKey(day, number);
    // (the comparison settles everything not looked at above)
    return startOfDay(day) && equalsI(name, pieceName(key));
}

std::wstring Writer::pathOf(u64 key) const {
    return dir_ + L"\\" + pieceName(key);
}

std::vector<Writer::Piece> Writer::list() {
    std::vector<Piece> out;
    total_ = 0;
    for (const Listed& f : listPieces(dir_)) {
        out.push_back(Piece{f.key, f.bytes});
        total_ += f.bytes;
    }
    return out;
}

std::wstring Writer::open(const std::wstring& dir) {
    if (lock_) return {};
    busy_ = false;
    if (std::wstring problem = prepareFolder(dir); !problem.empty()) return problem;
    // Nobody else can open the lock file while this handle is open, and it goes with the handle,
    // also when the process is ended.
    Handle lock(CreateFileW(longPath(dir + L"\\" + kLockName).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!lock) {
        const DWORD error = GetLastError();
        busy_ = error == ERROR_SHARING_VIOLATION;
        return busy_ ? L"Another copy of Task Warden keeps the process history in " + dir + L"."
                     : L"The process history cannot be kept in " + dir + L": " + errorMessage(error);
    }
    lock_ = std::move(lock);
    dir_ = dir;
    current_ = bytes_ = 0;
    list();
    return {};
}

// Opens a file to go on with it (or a new, empty one), if it is one of ours. `torn`: its last line
// was never finished.
std::wstring Writer::openPiece(u64 key, Handle& file, u64& bytes, bool& torn) const {
    const std::wstring path = pathOf(key);
    // (A plain file of our own: never through a link, never a file that has another name elsewhere.)
    file = Handle(openOwnFileForWrite(longPath(path), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, OPEN_ALWAYS));
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size)) {
        const DWORD error = GetLastError();
        return path + L" could not be written: " + errorMessage(error);
    }
    bytes = (u64)size.QuadPart;
    torn = false;
    if (!bytes) return {};
    char head[kFileHeader.size()]{}, last = 0;
    DWORD got = 0;
    LARGE_INTEGER end{};
    end.QuadPart = size.QuadPart - 1;
    const bool ours =
        ReadFile(file.get(), head, sizeof(head), &got, nullptr) && std::string_view(head, got) == kFileHeader;
    if (!ours) return path + L" could not be written: it is not a history file of this version.";
    torn = SetFilePointerEx(file.get(), end, nullptr, FILE_BEGIN) && ReadFile(file.get(), &last, 1, &got, nullptr) &&
           got == 1 && last != '\n';
    return {};
}

// Decides which file the next lines go to: the day's latest while it has room, else a new one.
std::wstring Writer::choosePiece(const Limits& limits, u64 now) {
    const u32 day = dayOf(now);
    const u64 full = pieceLimit(limits);
    if (current_ && dayOfKey(current_) == day && bytes_ < full) return {};
    const bool wasFull = current_ && dayOfKey(current_) == day;
    u32 number = 1;
    for (const Piece& p : list()) {
        if (dayOfKey(p.key) != day) continue;
        const u32 used = (u32)(p.key % kPiecesPerDay);
        number = p.bytes >= full || (wasFull && p.key <= current_) ? used + 1 : used;
    }
    // One of these names may belong to a file that is not ours or cannot be opened: the next is tried.
    constexpr int kAttempts = 4;
    std::wstring problem;
    current_ = 0;
    for (int i = 0; i < kAttempts && number < kPiecesPerDay; ++i, ++number) {
        Handle file;
        u64 bytes = 0;
        bool torn = false;
        problem = openPiece(pieceKey(day, number), file, bytes, torn);
        if (!problem.empty()) continue;
        current_ = pieceKey(day, number);
        bytes_ = bytes;
        return {};
    }
    return problem.empty() ? L"No more history files can be made today." : problem;
}

std::wstring Writer::writePiece(std::string_view lines, bool durable) {
    Handle file;
    u64 bytes = 0;
    bool torn = false;
    if (std::wstring problem = openPiece(current_, file, bytes, torn); !problem.empty()) {
        current_ = 0;   // (another is chosen the next time)
        return problem;
    }
    LARGE_INTEGER end{};
    end.QuadPart = (LONGLONG)bytes;
    DWORD error = SetFilePointerEx(file.get(), end, nullptr, FILE_BEGIN) ? ERROR_SUCCESS : GetLastError();
    u64 written = 0;
    for (const std::string_view part : {!bytes ? kFileHeader
                                        : torn ? std::string_view("\n")
                                               : std::string_view(),
                                        lines}) {
        DWORD got = 0;
        if (error != ERROR_SUCCESS || part.empty()) continue;
        if (!WriteFile(file.get(), part.data(), (DWORD)part.size(), &got, nullptr))
            error = GetLastError();
        else if (got != part.size())
            error = ERROR_DISK_FULL;   // (Windows calls a short write a success)
        written += got;
    }
    if (error != ERROR_SUCCESS) {
        // Half a line would be lost for good: the file goes back to what it was, and the lines are
        // written whole the next time.
        if (SetFilePointerEx(file.get(), end, nullptr, FILE_BEGIN)) SetEndOfFile(file.get());
        return pathOf(current_) + L" could not be written: " + errorMessage(error);
    }
    if (durable) FlushFileBuffers(file.get());
    bytes_ = bytes + written;
    total_ += written;
    return {};
}

bool Writer::remove(const Piece& piece) {
    if (!DeleteFileW(longPath(pathOf(piece.key)).c_str())) return false;
    total_ -= std::min(total_, piece.bytes);
    deletedUpTo_ = std::max(deletedUpTo_, piece.key);
    return true;
}

// Is there room for this much more within the limit? The oldest files go for it, if they may.
bool Writer::makeRoom(const Limits& limits, u64 need) {
    if (!limits.maxBytes || total_ + need <= limits.maxBytes) return true;
    for (const Piece& p : list()) {
        if (total_ + need <= limits.maxBytes || !limits.sweep) break;
        if (p.key != current_) remove(p);
    }
    return total_ + need <= limits.maxBytes;
}

std::wstring Writer::append(std::string& lines, const Limits& limits, u64 now, bool durable) {
    if (!lock_) return L"The history files are not open.";
    std::wstring problem;
    size_t done = 0;
    while (done < lines.size() && problem.empty()) {
        problem = choosePiece(limits, now);
        if (!problem.empty()) break;
        // As many whole lines as this file has room for; a line that is longer than that gets the
        // next file to itself.
        const u64 full = pieceLimit(limits), room = full > bytes_ ? full - bytes_ : 0;
        size_t end = lines.size();
        if (end - done > room) {
            const size_t nl = room ? lines.rfind('\n', done + (size_t)room - 1) : std::string::npos;
            end = nl == std::string::npos || nl < done ? done : nl + 1;
        }
        if (end == done) {
            if (bytes_ > kFileHeader.size()) {
                bytes_ = full;   // it is full
                continue;
            }
            const size_t nl = lines.find('\n', done);
            end = nl == std::string::npos ? lines.size() : nl + 1;
        }
        if (!makeRoom(limits, end - done + kFileHeader.size()))
            problem = L"The history files have reached their limit of " + fmtBytes(limits.maxBytes) + L".";
        else
            problem = writePiece(std::string_view(lines).substr(done, end - done), durable);
        if (problem.empty()) done = end;
    }
    lines.erase(0, done);
    return problem;
}

void Writer::sweep(const Limits& limits, u64 now) {
    if (!lock_ || !limits.sweep) return;
    const u64 today = now / kDay;
    for (const Piece& p : list()) {   // oldest first
        const u64 day = startOfDay(dayOfKey(p.key)) / kDay;
        const bool tooOld = limits.keepDays && today > day && today - day > limits.keepDays;
        if (tooOld && p.key != current_) remove(p);
    }
    makeRoom(limits, 0);
}

std::vector<std::wstring> Writer::removeAll() {
    std::vector<std::wstring> left;
    if (!lock_) return left;
    for (const Piece& p : list())
        if (!DeleteFileW(longPath(pathOf(p.key)).c_str()))
            left.push_back(pathOf(p.key) + L" (" + errorMessage(GetLastError()) + L")");
    current_ = bytes_ = 0;
    list();
    return left;
}

}   // namespace hist

std::wstring historyDir() {
    std::wstring base;
    if (!thisMachine().historiesApart()) {   // one folder for whoever asks: beside the settings
        base = appDataDir();
    } else {
        base = isElevated() ? hist::programData() : hist::environment(L"LOCALAPPDATA");
        if (base.empty())
            if (const std::wstring profile = hist::environment(L"USERPROFILE"); !profile.empty())
                base = profile + L"\\AppData\\Local";
        if (!base.empty()) base += std::wstring(L"\\") + product::kName;
    }
    return base.empty() ? base : base + L"\\history";
}

HistoryReadResult historyLoad(const std::wstring& dir, std::vector<ProcRecord>& out, u32 maxRecords,
                              const std::atomic<bool>* giveUp) {
    hist::Loaded loaded = hist::loadFolder(dir, maxRecords, giveUp);
    out = std::move(loaded.records);
    return std::move(loaded.result);
}

std::wstring historyDelete(const std::wstring& dir) {
    if (dir.empty()) return L"There is no history folder.";
    if (!hist::folderExists(dir)) return {};
    hist::Writer writer;
    std::wstring problem = writer.open(dir);
    if (writer.busy())
        return L"Task Warden is running and keeps its history in " + dir +
               L". Clear it there (History page, More, Clear the history), or close Task Warden first.";
    if (!problem.empty()) return problem;
    for (const std::wstring& name : writer.removeAll())
        problem += (problem.empty() ? L"These history files could not be deleted: " : L", ") + name;
    return problem;
}

}   // namespace tw
