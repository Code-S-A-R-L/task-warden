#include "app/settings.h"

#include <cassert>
#include <climits>
#include <condition_variable>

#include "app/settings_text.h"
#include "core/hardening.h"

namespace app {

using namespace tw;

namespace {

// A settings file is a few kilobytes. This bound is for one that is damaged, or was made to do harm.
constexpr LONGLONG kMaxFileBytes = 8 << 20;
constexpr int kBusyTries = 10;   // another program has the file open for a moment (a backup, an editor)
constexpr DWORD kBusyWaitMs = 25;
constexpr int kMergeTries = 4;              // another copy wrote while this one was preparing its own version
constexpr double kRetryAfterSeconds = 60;   // after a write that failed
constexpr int kWriteSlot = 1;

using Values = Settings::Values;
using Changes = Settings::Changes;

// ---------------------------------------------------------------- reading the file
bool isBusy(DWORD error) {
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
}

// Which version of the file this is, to notice when somebody else has written it since.
struct Stamp {
    u64 written = 0, size = 0;
    bool operator==(const Stamp&) const = default;
};
Stamp stampOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return {};
    return Stamp{fileTimeToU64(fad.ftLastWriteTime), u64(fad.nFileSizeHigh) << 32 | fad.nFileSizeLow};
}

HANDLE openForReading(const std::wstring& path) {
    constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    // The user's own copy reads whatever they have put there, also a link to a file kept somewhere
    // else. A copy with administrator rights does not go where a program without them may have
    // pointed: it takes a plain file in our own folder only.
    const bool strict = isElevated();
    for (int i = 0;; ++i) {
        const HANDLE h = strict ? openOwnFile(path, GENERIC_READ, kShare, OPEN_EXISTING)
                                : CreateFileW(path.c_str(), GENERIC_READ, kShare, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE || !isBusy(GetLastError()) || i >= kBusyTries) return h;
        Sleep(kBusyWaitMs);
    }
}

// The settings in the file. Nothing and Unreadable are told apart, because the one may be written
// over and the other may not.
Settings::Loaded readFile(const std::wstring& path, Values& out, std::wstring& why) {
    out.clear();
    auto unreadable = [&](std::wstring reason) {
        out.clear();
        why = std::move(reason);
        return Settings::Loaded::Unreadable;
    };
    const Handle f(openForReading(path));
    if (!f) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return Settings::Loaded::Nothing;
        return unreadable(errorMessage(err));
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.get(), &size)) return unreadable(errorMessage(GetLastError()));
    if (size.QuadPart > kMaxFileBytes) return unreadable(L"it is far too large to be a settings file");
    try {
        std::string data((size_t)size.QuadPart, '\0');
        size_t have = 0;
        while (have < data.size()) {
            DWORD got = 0;
            if (!ReadFile(f.get(), data.data() + have, (DWORD)(data.size() - have), &got, nullptr))
                return unreadable(errorMessage(GetLastError()));
            if (!got) break;   // (it has become shorter meanwhile)
            have += got;
        }
        data.resize(have);
        if (!parseSettings(data, out))
            return unreadable(L"its text is stored in a way that is not understood (save it as UTF-8)");
    } catch (const std::bad_alloc&) {
        return unreadable(L"there is not enough memory");
    }
    return Settings::Loaded::Yes;
}

// ---------------------------------------------------------------- writing the file
// Versions that were being prepared when a copy of the program was ended.
void removeStaleVersions(const std::wstring& path) {
    WIN32_FIND_DATAW fd{};
    const HANDLE find = FindFirstFileW((path + L".*tmp").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    constexpr u64 kTenMinutes = 10ull * 60 * 10'000'000;
    do {
        if (fileTimeToU64(fd.ftLastWriteTime) + kTenMinutes < nowFileTime())
            DeleteFileW((dirName(path) + L"\\" + fd.cFileName).c_str());
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

// Writes a new file beside the settings file, whole and on the disk. An error message, or nothing.
std::wstring writeVersion(const std::wstring& path, const std::string& data, std::wstring& made) {
    static std::atomic<u32> counter{0};
    Handle f;
    DWORD err = ERROR_FILE_EXISTS;
    // a name nothing has yet: other copies write at the same time
    for (int i = 0; !f && i < 20 && (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS); ++i) {
        made = path + format(L".%lu-%u.tmp", GetCurrentProcessId(), ++counter);
        f.reset(openOwnFileForWrite(made, GENERIC_WRITE, 0, CREATE_NEW));
        if (!f) err = GetLastError();
    }
    if (!f) {
        made.clear();
        return errorMessage(err);
    }
    DWORD written = 0;
    // The contents reach the disk before the name does: otherwise a power failure just after the
    // rename could leave an empty file under the right name.
    if (!WriteFile(f.get(), data.data(), (DWORD)data.size(), &written, nullptr) || !FlushFileBuffers(f.get()))
        return errorMessage(GetLastError());
    return written == data.size() ? std::wstring() : std::wstring(L"the disk is full");
}

// Puts the changes into the settings file. An error message, or nothing.
std::wstring writeChanges(const std::wstring& path, const Changes& changes) {
    for (int attempt = 1;; ++attempt) {
        const Stamp before = stampOf(path);
        // Somebody who keeps the file in another place has put a link here. Replacing the file
        // would replace the link and cut that place off, without a word.
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
            return L"settings.ini is a link or a folder, not an ordinary file";
        Values values;
        std::wstring why;
        if (readFile(path, values, why) == Settings::Loaded::Unreadable) return why;
        for (auto& [k, v] : changes) {
            if (v)
                values[k] = *v;
            else
                values.erase(k);
        }
        std::wstring fresh;
        std::wstring problem = writeVersion(path, settingsText(values), fresh);
        ScopeExit tidy{[&] {
            if (!fresh.empty()) DeleteFileW(fresh.c_str());
        }};
        if (!problem.empty()) return problem;
        // another copy wrote meanwhile: its changes belong in ours
        if (attempt < kMergeTries && !(stampOf(path) == before)) continue;
        for (int i = 0;; ++i) {
            if (MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                fresh.clear();
                return {};
            }
            const DWORD err = GetLastError();
            // (Access denied is also what Windows says while somebody holds the old file open.)
            if ((!isBusy(err) && err != ERROR_ACCESS_DENIED) || i >= kBusyTries) return errorMessage(err);
            Sleep(kBusyWaitMs);
        }
    }
}

bool wholeNumber(const std::wstring& text, int& out) {
    const std::wstring t(trimmedView(text));
    if (t.empty()) return false;
    wchar_t* end = nullptr;
    const long long v = wcstoll(t.c_str(), &end, 10);   // (what does not fit comes back as the largest there is)
    if (*end || v < INT_MIN || v > INT_MAX) return false;
    out = (int)v;
    return true;
}

}   // namespace

// ================================================================ the writing side
struct Settings::Writer {
    std::mutex mu;
    std::condition_variable done;
    Changes waiting;   // handed over, not in the file yet
    bool writing = false;
    double failedAt = 0;   // when writing last failed; 0: it has not
    bool told = false;     // ... and the user has been told
    std::function<void(const std::wstring&)> onProblem;
    std::once_flag tidied;

    void write(const std::wstring& path) {
        Changes now;
        {
            std::lock_guard lk(mu);
            now.swap(waiting);
            writing = true;
        }
        std::wstring problem;
        try {
            std::call_once(tidied, [&] { removeStaleVersions(path); });
            if (!now.empty()) problem = writeChanges(path, now);
        } catch (const std::exception&) {   // (whatever it is: what waits must go back in line below)
            problem = L"out of memory";     // (short enough to need none)
        }
        // The user is told while this still counts as writing: whoever waits for the end of it (flush)
        // then finds the failure already told, and not on its way.
        std::function<void(const std::wstring&)> tell;
        if (!problem.empty()) {
            std::lock_guard lk(mu);
            if (!told) tell = onProblem;
            told = true;
        }
        bool heard = true;
        try {
            if (tell) tell(L"The settings could not be saved: " + problem);
        } catch (const std::exception&) {   // (no memory for the sentence either)
            heard = false;                  // ... so the next failure is told
        }
        {
            std::lock_guard lk(mu);
            writing = false;
            if (problem.empty()) {
                failedAt = 0;
                told = false;
            } else {
                waiting.merge(now);   // back in line; what has been changed again meanwhile stays as it is there
                failedAt = monotonicSeconds();
                if (!heard) told = false;
            }
        }
        done.notify_all();
    }
};

// ================================================================ Settings
Settings::Settings() : thread_(GetCurrentThreadId()), writer_(std::make_shared<Writer>()) {}
Settings::~Settings() = default;   // (what still waits to be written is lost: whoever minds calls flush first)

void Settings::checkThread() const {
    assert(GetCurrentThreadId() == thread_ && "the settings belong to the window's thread");
}

std::wstring Settings::path() const {
    std::wstring dir = appDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\settings.ini";
}

Settings::Loaded Settings::load() {
    checkThread();
    values_.clear();
    changed_.clear();
    loadProblem_.clear();
    const std::wstring p = path();
    if (p.empty()) return Loaded::Nothing;
    const Loaded result = readFile(p, values_, loadProblem_);
    // Everything now has its default. Saved, that would take the place of settings that are still
    // in the file and may be readable again the next time.
    if (result == Loaded::Unreadable) readOnly_ = true;
    return result;
}

std::wstring Settings::setAside() {
    checkThread();
    values_.clear();
    changed_.clear();
    const std::wstring p = path();
    if (p.empty() || MoveFileExW(p.c_str(), (dirName(p) + L"\\" + backupName()).c_str(),
                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return {};
    const DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? std::wstring() : errorMessage(err);
}

// Gives the writing thread what has changed. False: there is no such thread.
bool Settings::handOver() {
    {
        std::lock_guard lk(writer_->mu);
        for (auto& [k, v] : changed_)
            writer_->waiting.insert_or_assign(k, v);
        writer_->failedAt = 0;
    }
    changed_.clear();
    if (lane_.postLatest(kWriteSlot, [writer = writer_, p = path()] { writer->write(p); })) return true;
    std::lock_guard lk(writer_->mu);
    writer_->failedAt = monotonicSeconds();
    return false;
}

void Settings::save() {
    checkThread();
    if (!readOnly_ && dirty() && !path().empty()) handOver();
}

bool Settings::flush(u32 waitMs) {
    checkThread();
    if (readOnly_ || path().empty()) return true;
    bool left = !changed_.empty();
    if (!left) {
        std::lock_guard lk(writer_->mu);
        left = !writer_->waiting.empty() || writer_->writing;
    }
    if (!left) return true;
    if (!handOver()) writer_->write(path());   // the last chance: here, then
    std::unique_lock lk(writer_->mu);
    writer_->done.wait_for(lk, std::chrono::milliseconds(waitMs),
                           [&] { return !writer_->writing && (writer_->waiting.empty() || writer_->failedAt > 0); });
    return writer_->waiting.empty() && !writer_->writing;
}

bool Settings::dirty() const {
    checkThread();
    if (!changed_.empty()) return true;
    std::lock_guard lk(writer_->mu);
    return !writer_->waiting.empty() && writer_->failedAt > 0 &&
           monotonicSeconds() - writer_->failedAt > kRetryAfterSeconds;
}

void Settings::setProblemHandler(std::function<void(const std::wstring&)> handler) {
    std::lock_guard lk(writer_->mu);
    writer_->onProblem = std::move(handler);
}

std::wstring Settings::str(const std::wstring& key, const std::wstring& def) const {
    checkThread();
    auto it = values_.find(key);
    return it == values_.end() ? def : it->second;
}

int Settings::num(const std::wstring& key, int def) const {
    return num(key, def, INT_MIN, INT_MAX);
}

int Settings::num(const std::wstring& key, int def, int min, int max) const {
    checkThread();
    auto it = values_.find(key);
    int v = 0;
    return it != values_.end() && wholeNumber(it->second, v) ? std::clamp(v, min, max) : def;
}

void Settings::set(const std::wstring& key, const std::wstring& value) {
    checkThread();
    std::wstring clean = value;
    for (auto& ch : clean)
        if (ch == L'\r' || ch == L'\n') ch = L' ';
    auto it = values_.find(key);
    if (it != values_.end() && it->second == clean) return;
    changed_.insert_or_assign(key, clean);
    values_.insert_or_assign(key, std::move(clean));
}

void Settings::set(const std::wstring& key, int value) {
    set(key, std::to_wstring(value));
}

void Settings::set(const NumberKey& key, int value) {
    if (value != key.def || values_.count(key.name)) set(std::wstring(key.name), std::clamp(value, key.min, key.max));
}

void Settings::set(const FlagKey& key, bool value) {
    if (value != key.def || values_.count(key.name)) set(std::wstring(key.name), value ? 1 : 0);
}

void Settings::set(const TextKey& key, const std::wstring& value) {
    if (value != key.def || values_.count(key.name)) set(std::wstring(key.name), value);
}

void Settings::remove(const std::wstring& key) {
    checkThread();
    if (values_.erase(key)) changed_.insert_or_assign(key, std::nullopt);
}

}   // namespace app
