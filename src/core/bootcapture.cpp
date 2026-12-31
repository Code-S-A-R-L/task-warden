#include "core/bootcapture.h"

#include "core/bootcapture_sessions.h"
#include "core/etw_session.h"
#include "core/history.h"
#include "core/tracefile.h"

namespace tw {

namespace {

const wchar_t kAutologger[] = L"SYSTEM\\CurrentControlSet\\Control\\WMI\\Autologger\\";
// What a copy without administrator rights goes by, in the product's own key: it may not read the
// registration itself.
const wchar_t kMarkerValue[] = L"BootCapture";   // 1: on; 2: on, with command lines

struct SessionDef {
    const wchar_t* name;
    GUID guid;
    bool kernelEvents;
    u32 maxFileMb;
    OwnSession trial;   // the kind of session that stands in for it in bootCaptureTrial()
};
// By BootSession. {7C1E9A52-3B0D-4F6E-8A47-5D2C91E0B3F6} and {7C1E9A53-3B0D-4F6E-8A47-5D2C91E0B3F6}
constexpr SessionDef kSessions[] = {
    {L"" TW_PRODUCT_ID L"Boot",
     {0x7c1e9a52, 0x3b0d, 0x4f6e, {0x8a, 0x47, 0x5d, 0x2c, 0x91, 0xe0, 0xb3, 0xf6}},
     false,
     16,
     OwnSession::BootTrial},
    {L"" TW_PRODUCT_ID L"BootKernel",
     {0x7c1e9a53, 0x3b0d, 0x4f6e, {0x8a, 0x47, 0x5d, 0x2c, 0x91, 0xe0, 0xb3, 0xf6}},
     true,
     32,
     OwnSession::BootTrialKernel},
};
static_assert(std::size(kSessions) == BootSessionCount);
static_assert(!kSessions[BootMain].kernelEvents && kSessions[BootKernelEvents].kernelEvents);

// ================================================================ the sessions of Windows
// Where Windows keeps boot-time traces: writable by administrators and the system only, so nobody
// else can put something in the way of a file the kernel is going to write. The path is asked for
// where it cannot be a user's own (terminal servers have such), and it is this folder or none: a
// path that begins with nothing would be one on whatever drive happens to be current.
std::wstring protectedTraceFolder() {
    wchar_t windows[MAX_PATH];
    const UINT length = GetSystemWindowsDirectoryW(windows, _countof(windows));
    if (length < 3 || length >= _countof(windows) || windows[1] != L':') return {};
    return std::wstring(windows, length) + L"\\System32\\LogFiles\\WMI";
}

class WindowsSessions final : public BootSessions {
public:
    std::wstring refusal() const override {
        return isElevated() ? std::wstring() : std::wstring(L"This needs administrator rights.");
    }
    std::wstring folder() const override { return protectedTraceFolder(); }
    std::wstring start(const TraceFileSession& s) override { return startTraceFileSession(s); }
    u32 stop(const std::wstring& name) override { return stopTraceSession(name); }
    std::optional<bool> running(const std::wstring& name) override {
        if (!isElevated()) return {};
        TraceProperties unused;
        const u32 rc = queryTraceSession(name, unused);
        if (rc == ERROR_SUCCESS) return true;
        if (rc == ERROR_WMI_INSTANCE_NOT_FOUND) return false;
        return {};
    }
};

BootSessions& bootSessions() {
    static WindowsSessions real;
    BootSessions* const other = thisMachine().bootSessions();
    return other ? *other : real;
}

constexpr wchar_t kNoFolder[] = L"The folder Windows keeps boot-time traces in could not be found.";

// ================================================================ files
std::wstring fileIn(const std::wstring& folder, const std::wstring& session) {
    return folder + L"\\" + session + L".etl";
}

// A recorded ring on its way into the history. The session's file is renamed to this before the
// session starts a new ring, and deleted only when the history holds what it recorded and has
// written it down. Whatever happens in between - the reading fails, the program is closed, the
// machine goes down - the recording is still there for the next import.
std::wstring setAsideFile(const std::wstring& file) {
    return file + L".importing";
}

bool fileExists(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

// Does something with a file that has only just been closed: whatever else is looking at it then (a
// virus scanner) is done in a moment. Returns a Win32 error code.
template <class F>
DWORD withPatience(F attempt) {
    constexpr int kTries = 5;
    DWORD why = ERROR_SUCCESS;
    for (int i = 0; i < kTries; ++i) {
        if (i) Sleep(100);
        if (attempt()) return ERROR_SUCCESS;
        why = GetLastError();
        if (why != ERROR_SHARING_VIOLATION) break;
    }
    return why;
}
DWORD deleteFile(const std::wstring& path) {
    return withPatience([&] { return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND; });
}
DWORD moveFile(const std::wstring& from, const std::wstring& to) {
    return withPatience([&] { return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0; });
}

// Whoever has this file open is the one, among all copies of the program, that may stop, read and
// start the sessions. It goes when the handle does. Empty: `why` says what stood in the way
// (ERROR_SHARING_VIOLATION: another copy is at it).
Handle takeTurn(const std::wstring& folder, DWORD& why) {
    const std::wstring path = folder + L"\\" TW_PRODUCT_ID L"Boot.import.lock";
    Handle turn(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    why = turn ? ERROR_SUCCESS : GetLastError();
    return turn;
}

// Messages about several things that went wrong, as one text.
void addTo(std::wstring& text, const std::wstring& more) {
    if (more.empty()) return;
    if (!text.empty()) text += L" ";
    text += more;
}

// ================================================================ the registration
TraceFileSession sessionOf(const SessionDef& def) {
    TraceFileSession s;
    s.name = def.name;
    s.guid = def.guid;
    s.file = fileIn(bootSessions().folder(), def.name);
    s.maxFileMb = def.maxFileMb;
    s.kernelEvents = def.kernelEvents;
    return s;
}

std::wstring guidText(const GUID& g) {
    return format(L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}", g.Data1, g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

RegPath sessionKey(const SessionDef& def) {
    return reg::machineKey(std::wstring(kAutologger) + def.name);
}
RegPath providerKey(const SessionDef& def) {
    return reg::machineKey(std::wstring(kAutologger) + def.name + L"\\" +
                           guidText(def.kernelEvents ? kSystemProcessProvider : kKernelProcessProvider));
}

bool usable(const SessionDef& def) {
    return !def.kernelEvents || systemProcessProviderAvailable();
}

std::wstring regError(const wchar_t* what, LONG rc) {
    return format(L"%s: %s", what, errorMessage((DWORD)rc).c_str());
}

// The registration of one session: the values Windows reads when it starts, then the provider.
// Returns the first error; the registration then starts nothing.
LONG registerSession(const SessionDef& def) {
    const TraceFileSession s = sessionOf(def);
    const RegPath key = sessionKey(def), provider = providerKey(def);
    LONG rc = ERROR_SUCCESS;
    const auto write = [&](auto&& step) {
        if (rc == ERROR_SUCCESS) rc = step();
    };
    // "Start" is what makes Windows act on the rest: off while the rest is being written, on last.
    write([&] { return reg::writeDword(key, L"Start", 0); });
    write([&] { return reg::writeString(key, L"Guid", guidText(def.guid)); });
    write([&] { return reg::writeString(key, L"FileName", s.file); });
    write([&] { return reg::writeDword(key, L"MaxFileSize", s.maxFileMb); });
    write([&] { return reg::writeDword(key, L"LogFileMode", traceFileMode(def.kernelEvents)); });
    write([&] { return reg::writeDword(key, L"BufferSize", kTraceBufferKb); });
    write([&] { return reg::writeDword(key, L"FlushTimer", kTraceFlushSeconds); });
    // the performance counter, as a session started by hand uses
    write([&] { return reg::writeDword(key, L"ClockType", 1); });
    write([&] { return reg::writeDword(provider, L"EnableLevel", kTraceEventLevel); });
    write([&] {
        return reg::writeQword(provider, L"MatchAnyKeyword",
                               def.kernelEvents ? kSystemProcessKeywords : kKernelProcessKeywords);
    });
    write([&] { return reg::writeDword(provider, L"Enabled", 1); });
    write([&] { return reg::writeDword(key, L"Start", 1); });
    return rc;
}

// Deletes a key of ours with everything in it.
LONG deleteTree(const RegPath& path) {
    HKEY key = nullptr;
    LONG rc = RegOpenKeyExW(path.root, path.path.c_str(), 0,
                            DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | KEY_SET_VALUE | path.view, &key);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return ERROR_SUCCESS;
    if (rc != ERROR_SUCCESS) return rc;
    rc = RegDeleteTreeW(key, nullptr);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? reg::deleteKey(path) : rc;
}

LONG unregisterSession(const SessionDef& def) {
    const RegPath key = sessionKey(def);
    if (!reg::keyExists(key)) return deleteTree(key);   // (not there - or not to be opened, and then this says why)
    // Disarmed first: if the key cannot be deleted, it at least starts nothing.
    const LONG disarmed = reg::writeDword(key, L"Start", 0);
    const LONG rc = deleteTree(key);
    if (rc != ERROR_SUCCESS) return rc;
    return reg::keyExists(key) ? (disarmed != ERROR_SUCCESS ? disarmed : ERROR_ACCESS_DENIED) : ERROR_SUCCESS;
}

// The note for copies without administrator rights. It lies in the product's own key, which holds
// other machine-wide settings as well.
LONG writeMarker(bool on, bool commandLines) {
    const RegPath path = reg::machineKey(reg::productKeyPath());
    if (on) return reg::writeDword(path, kMarkerValue, commandLines ? 2 : 1);
    if (const LONG rc = reg::deleteValue(path, kMarkerValue); rc != ERROR_SUCCESS) return rc;
    reg::deleteKeyIfEmpty(path);   // (an empty key that stays does no harm)
    return ERROR_SUCCESS;
}

// ================================================================ on and off
std::wstring turnOff(std::vector<std::wstring>& log) {
    std::wstring left;   // what could not be undone
    for (const SessionDef& def : kSessions) {
        if (const LONG rc = unregisterSession(def); rc != ERROR_SUCCESS)
            addTo(left,
                  regError((std::wstring(L"The registration of ") + def.name + L" could not be removed").c_str(), rc));
        const u32 stopped = bootSessions().stop(def.name);
        if (stopped == ERROR_SUCCESS)
            log.push_back(std::wstring(L"Stopped the trace session ") + def.name + L".");
        else if (stopped != ERROR_WMI_INSTANCE_NOT_FOUND)
            addTo(left,
                  std::wstring(L"The trace session ") + def.name + L" could not be stopped: " + errorMessage(stopped));
        if (bootSessions().folder().empty()) continue;
        const std::wstring file = sessionOf(def).file;
        // (the second: a recording that was waiting to be read)
        for (const std::wstring& f : {file, setAsideFile(file)}) {
            if (!fileExists(f)) continue;
            if (const DWORD why = deleteFile(f); why == ERROR_SUCCESS)
                log.push_back(L"Deleted " + f + L".");
            else
                addTo(left, L"The file " + f + L" could not be deleted: " + errorMessage(why));
        }
    }
    // The note follows what the registration says, whatever happened above.
    const BootCaptureState now = bootCaptureState();
    if (now.on) {
        addTo(left, L"Windows still records from boot.");
    } else if (const LONG rc = writeMarker(false, false); rc != ERROR_SUCCESS) {
        addTo(left, regError(L"The note that it is on could not be removed", rc));
    }
    if (!left.empty()) return L"Capture from boot could not be turned off completely. " + left;
    log.push_back(L"Capture from boot is off: Windows no longer records process starts by itself.");
    return {};
}

std::wstring turnOn(std::vector<std::wstring>& log) {
    if (bootSessions().folder().empty()) return kNoFolder;
    // On any failure everything is taken back: half a registration is worse than none. What has
    // been recorded is not deleted.
    const auto undo = [&](const std::wstring& why) {
        std::wstring left;
        for (const SessionDef& def : kSessions) {
            if (const LONG rc = unregisterSession(def); rc != ERROR_SUCCESS)
                addTo(left,
                      regError((std::wstring(L"The registration of ") + def.name + L" is still there").c_str(), rc));
            bootSessions().stop(def.name);
        }
        if (const LONG rc = writeMarker(false, false); rc != ERROR_SUCCESS)
            addTo(left, regError(L"The note that it is on is still there", rc));
        std::wstring text = why;
        addTo(text, left);
        return text;
    };

    bool commandLines = false;
    for (const SessionDef& def : kSessions) {
        if (!usable(def)) {
            log.push_back(L"Command lines are not recorded from boot on this version of Windows (it takes Windows 11 "
                          L"or Windows Server 2022).");
            continue;
        }
        const LONG rc = registerSession(def);
        if (rc != ERROR_SUCCESS) {
            if (!def.kernelEvents) return undo(regError(L"Could not register the boot-time trace session", rc));
            log.push_back(regError(L"The session that records command lines could not be registered", rc));
            if (const LONG removed = unregisterSession(def); removed != ERROR_SUCCESS)
                return undo(regError(L"What was written of the session that records command lines could not be removed",
                                     removed));
            continue;
        }
        commandLines = commandLines || def.kernelEvents;
        log.push_back(format(L"Registered the boot-time trace session %s (a ring of %u MB at %s).", def.name,
                             def.maxFileMb, sessionOf(def).file.c_str()));
        // Start it now as well, so that recording does not wait for the next start of Windows.
        const std::wstring err = bootSessions().start(sessionOf(def));
        log.push_back(err.empty()
                          ? std::wstring(L"It is recording now.")
                          : L"It starts with Windows the next time (starting it now did not work: " + err + L")");
    }
    if (const LONG rc = writeMarker(true, commandLines); rc != ERROR_SUCCESS)
        return undo(regError(L"Could not leave a note of it for copies without administrator rights", rc));
    const BootCaptureState now = bootCaptureState();
    if (!now.on || now.commandLines != commandLines)
        return undo(L"Windows did not keep the registration of the boot-time trace sessions.");
    log.push_back(L"Capture from boot is on.");
    return {};
}

// ================================================================ into the history
enum class Import {
    Taken,         // all of it, and the files are deleted
    HistoryGone,   // the history did not take it
    Unreadable,    // the files could not be read
    InPart         // the history has what could be read, which was not everything
};

// Reads trace files into the history. They are deleted if, and only if, the history took all they
// hold and has written it down. `problem` is set unless it was "Taken".
Import importFiles(ProcessHistory& history, const std::vector<std::wstring>& files, size_t& added,
                   std::wstring& problem) {
    std::vector<ProcLife> lives;
    const TraceReading reading = readProcessTrace(files, lives);
    if (!reading.error.empty()) {
        problem = reading.error;
        return Import::Unreadable;
    }
    size_t fresh = 0;
    // written down before the recording is let go
    const bool taken = history.importTrace(lives, fresh) && history.flush();
    added += fresh;
    if (!taken) {
        problem = L"The process history did not take it: it is not running, or cannot write its files. What was "
                  L"recorded is kept for the next time.";
        return Import::HistoryGone;
    }
    if (!reading.incomplete.empty()) {
        problem = reading.incomplete;
        return Import::InPart;
    }
    for (const std::wstring& f : files)
        deleteFile(f);   // (one that stays is read again, which adds nothing)
    return Import::Taken;
}

// ================================================================ trial
// Files of trials that were cut short: named after a process that is gone.
void deleteLeftoverTrialFiles(const std::wstring& folder) {
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileW((folder + L"\\" TW_PRODUCT_ID L"Boot*Trial*.etl").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return;
    const ScopeExit close{[&] {
        FindClose(search);
    }};
    constexpr size_t kExtension = 4;   // ".etl"
    do {
        const std::wstring file = found.cFileName;
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || file.size() <= kExtension) continue;
        if (sessionOwnerIsGone(file.substr(0, file.size() - kExtension))) DeleteFileW((folder + L"\\" + file).c_str());
    } while (FindNextFileW(search, &found));
}

}   // namespace

u32 bootCaptureMaxMb() {
    u32 total = 0;
    for (const SessionDef& def : kSessions)
        if (usable(def)) total += def.maxFileMb;
    // Each ring, and for the time a recording is being read into the history (or waits to be
    // read again after a failure) the ring before it.
    return total * 2;
}

BootCaptureState bootCaptureState() {
    BootCaptureState st;
    bool couldLook = false;
    const std::wstring folder = bootSessions().folder();
    for (size_t i = 0; i < BootSessionCount; ++i) {
        const SessionDef& def = kSessions[i];
        BootCaptureState::Session& s = st.sessions[i];
        s.name = def.name;
        if (!folder.empty()) s.file = fileIn(folder, def.name);
        const RegPath key = sessionKey(def);
        HKEY opened = nullptr;
        const LONG rc = RegOpenKeyExW(key.root, key.path.c_str(), 0, KEY_QUERY_VALUE | key.view, &opened);
        if (rc == ERROR_SUCCESS) {
            RegCloseKey(opened);
            couldLook = true;
            DWORD start = 0, status = 0, enabled = 0;
            std::wstring file;
            const bool armed = reg::readDword(key, L"Start", start) && start == 1;
            const bool whole = !s.file.empty() && reg::readString(key, L"FileName", file) && equalsI(file, s.file) &&
                               reg::readDword(providerKey(def), L"Enabled", enabled) && enabled == 1;
            s.registered = armed && whole;
            s.incomplete = armed && !whole;
            s.statusKnown = reg::readDword(key, L"Status", status);
            s.lastStartError = status;
        } else if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) {
            couldLook = true;
        }
        s.running = bootSessions().running(def.name).value_or(false);
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!s.file.empty() && GetFileAttributesExW(s.file.c_str(), GetFileExInfoStandard, &fad))
            s.fileBytes = (u64)fad.nFileSizeHigh << 32 | fad.nFileSizeLow;
    }
    if (couldLook) {
        st.on = st.sessions[BootMain].registered;
        st.commandLines = st.sessions[BootKernelEvents].registered;
    } else {
        // No rights to read the registration: go by the note the switch left where everyone may read.
        DWORD marker = 0;
        // (no note: it was never switched on)
        reg::readDword(reg::machineKey(reg::productKeyPath()), kMarkerValue, marker);
        st.on = marker >= 1;
        st.commandLines = marker >= 2;
    }
    return st;
}

std::wstring setBootCapture(bool on, std::vector<std::wstring>& log) {
    if (const std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    if (const std::wstring no = bootSessions().refusal(); !no.empty())
        return L"Capture from boot was not changed. " + no;
    // Not while a copy is reading: it would start the sessions again right behind this.
    constexpr double kPatience = 10;   // seconds; reading takes a few at most
    const std::wstring folder = bootSessions().folder();
    DWORD why = ERROR_SUCCESS;
    Handle turn;
    if (!folder.empty()) {
        turn = takeTurn(folder, why);
        for (const double until = monotonicSeconds() + kPatience;
             why == ERROR_SHARING_VIOLATION && monotonicSeconds() < until;) {
            Sleep(100);
            turn = takeTurn(folder, why);
        }
    }
    if (why == ERROR_SHARING_VIOLATION)
        return L"What was recorded from boot is being read into the history at this moment. Try again when that is "
               L"done.";
    return on ? turnOn(log) : turnOff(log);
}

std::wstring setBootCaptureFromHere(bool on, std::vector<std::wstring>& log) {
    if (const std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    if (bootSessions().refusal().empty()) return setBootCapture(on, log);
    return runElevatedSelf(std::wstring(L"--boot-capture ") + (on ? L"on" : L"off"), log);
}

std::wstring bootCaptureRefusal() {
    return bootSessions().refusal();
}

std::wstring importBootCapture(ProcessHistory& history, size_t& added) {
    added = 0;
    if (!bootSessions().refusal().empty()) return L"Reading what was recorded from boot needs administrator rights.";
    const std::wstring folder = bootSessions().folder();
    if (folder.empty()) return kNoFolder;
    // Nothing is touched for a history that would not take it.
    if (!history.accepting()) return L"The process history is not running.";
    // One import at a time, whichever copy starts it (the window, `tw history boot`).
    DWORD lockError = ERROR_SUCCESS;
    const Handle turn = takeTurn(folder, lockError);
    if (!turn) {
        if (lockError == ERROR_SHARING_VIOLATION) return L"The boot capture is being read already.";
        if (lockError != ERROR_PATH_NOT_FOUND)
            return L"Could not begin reading the boot capture: " + errorMessage(lockError);
        return {};   // no folder: nothing was ever recorded
    }
    const BootCaptureState st = bootCaptureState();
    std::wstring problems;

    // 1. What an earlier import set aside and could not finish.
    std::vector<std::wstring> waiting;
    for (const auto& s : st.sessions)
        if (fileExists(setAsideFile(s.file))) waiting.push_back(setAsideFile(s.file));
    if (!waiting.empty()) {
        std::wstring why;
        const Import result = importFiles(history, waiting, added, why);
        if (result == Import::HistoryGone) return why;   // (still set aside: the next import takes it)
        if (result != Import::Taken) {
            // It could not be read (or not all of it) the last time either. It is let go, so that one
            // damaged recording cannot stand in the way of every later one.
            for (const std::wstring& f : waiting)
                deleteFile(f);
            addTo(problems,
                  (result == Import::InPart ? L"Part of an earlier recording could not be read and was discarded ("
                                            : L"An earlier recording could not be read and was discarded (") +
                      why + L")");
        }
    }

    // 2. The rings as they are now. A file that is still being written cannot be read reliably:
    //    each session is stopped (which completes its file), the file is set aside, and the session
    //    is started again at once on a new ring, so that next to nothing goes unrecorded.
    const auto startAgain = [&](const SessionDef& def) {
        if (const std::wstring why = bootSessions().start(sessionOf(def)); !why.empty())
            addTo(problems, std::wstring(L"The trace session ") + def.name +
                                L" did not start again, so it records nothing until Windows starts the next time: " +
                                why);
    };
    std::vector<std::wstring> files;
    std::vector<const SessionDef*> readInPlace;   // sessions whose file could not be set aside
    for (size_t i = 0; i < BootSessionCount; ++i) {
        const SessionDef& def = kSessions[i];
        const auto& s = st.sessions[i];
        if (!fileExists(s.file)) continue;
        if (s.running) {
            if (const u32 rc = bootSessions().stop(def.name);
                rc != ERROR_SUCCESS && rc != ERROR_WMI_INSTANCE_NOT_FOUND) {
                addTo(problems, std::wstring(L"The trace session ") + def.name +
                                    L" could not be stopped, so what it has recorded was not read: " +
                                    errorMessage(rc));
                continue;
            }
        }
        const bool goesOn = s.registered || s.running;
        const std::wstring aside = setAsideFile(s.file);
        if (moveFile(s.file, aside) == ERROR_SUCCESS) {
            files.push_back(aside);
            if (goesOn) startAgain(def);
        } else {
            // Starting the session again would overwrite the file: it stays stopped until its
            // recording is in the history.
            files.push_back(s.file);
            if (goesOn) readInPlace.push_back(&def);
        }
    }
    if (files.empty()) return problems;
    std::wstring why;
    const Import result = importFiles(history, files, added, why);
    if (result == Import::InPart)
        addTo(problems, L"Part of what was recorded could not be read; it is tried once more the next time. " + why);
    else
        addTo(problems, why);
    for (const SessionDef* def : readInPlace) {
        if (result == Import::Taken)
            startAgain(*def);
        else
            addTo(problems, std::wstring(L"The trace session ") + def->name + L" stays stopped until then.");
    }
    return problems;
}

std::wstring bootCaptureTrial(u32 seconds, std::vector<ProcLife>& out, const std::function<bool()>& cancelled) {
    out.clear();
    // The kernel writes these files with the system's rights: they go where the real ones do, a
    // folder only administrators can write to - never somewhere another program could have put a
    // link in the way.
    if (!isElevated()) return L"Recording a trace needs administrator rights.";
    const std::wstring folder = protectedTraceFolder();
    if (folder.empty()) return kNoFolder;
    stopLeftoverTraceSessions();
    deleteLeftoverTrialFiles(folder);

    std::vector<TraceFileSession> sessions;
    sessions.reserve(BootSessionCount);
    const ScopeExit cleanUp{[&] {   // whichever way this ends
        for (const TraceFileSession& s : sessions) {
            stopTraceSession(s.name);
            deleteFile(s.file);
        }
    }};
    for (const SessionDef& def : kSessions) {
        if (!usable(def)) continue;
        // sessions of our own, beside the real ones if those are running
        const SessionIdentity id = newSessionIdentity(def.trial);
        TraceFileSession& s = sessions.emplace_back();
        s = sessionOf(def);
        s.name = id.name;
        s.guid = id.guid;
        s.file = fileIn(folder, id.name);
        if (const std::wstring err = startTraceFileSession(s); !err.empty()) return err;
    }
    constexpr u32 kLongest = 600;
    constexpr DWORD kSlice = 100;   // milliseconds between two looks at `cancelled`
    const double until = monotonicSeconds() + std::clamp<u32>(seconds, 1, kLongest);
    while (monotonicSeconds() < until && !(cancelled && cancelled()))
        Sleep(kSlice);

    std::vector<std::wstring> files;
    for (const TraceFileSession& s : sessions) {
        if (const u32 rc = stopTraceSession(s.name); rc != ERROR_SUCCESS)
            return L"The trace session " + s.name + L" could not be stopped: " + errorMessage(rc);
        files.push_back(s.file);
    }
    const TraceReading reading = readProcessTrace(files, out);
    return reading.error.empty() ? reading.incomplete : reading.error;
}

}   // namespace tw
