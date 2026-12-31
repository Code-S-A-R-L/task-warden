// Tests for the capture from boot (core/bootcapture) and for reading trace files that are none
// (core/tracefile).
//
// All of it happens in the test sandbox (hooks/core_sandbox.h): the registration is written under the
// sandbox's registry key, where Windows does not look; the trace files are plain files in its folder;
// and its trace sessions exist in name only. Nothing here ever starts or stops a trace of Windows, so
// what a real session records is not covered.
#include "harness.h"

#include "core/bootcapture.h"
#include "core/history.h"
#include "core/tracefile.h"

using namespace tests;

namespace {

constexpr wchar_t kAutologger[] = L"SYSTEM\\CurrentControlSet\\Control\\WMI\\Autologger\\", kMarker[] = L"BootCapture";
constexpr char kNoTrace[] = "this is no trace file, whatever it is called";

RegPath sessionKey(const BootCaptureState::Session& s) {
    Sandbox::get();
    return reg::machineKey(kAutologger + s.name);
}
RegPath markerKey() {
    Sandbox::get();
    return reg::machineKey(reg::productKeyPath());
}
DWORD marker() {
    DWORD v = 0;
    return reg::readDword(markerKey(), kMarker, v) ? v : 0;
}
bool logged(const std::vector<std::wstring>& log, const std::wstring& part) {
    return std::any_of(log.begin(), log.end(),
                       [&](const std::wstring& line) { return line.find(part) != std::wstring::npos; });
}
std::wstring aside(const std::wstring& file) {
    return file + L".importing";
}
std::wstring folderOf(const std::wstring& file) {
    return file.substr(0, file.find_last_of(L'\\'));
}

// Off, with nothing left of an earlier case, and a folder for the files.
BootCaptureState begin() {
    Sandbox::get();
    std::vector<std::wstring> log;
    const std::wstring problem = setBootCapture(false, log);
    const BootCaptureState st = bootCaptureState();
    if (!problem.empty() || st.on) abandon(L"the capture cannot be turned off in the sandbox: " + problem);
    for (const auto& s : st.sessions)
        if (!s.file.starts_with(Sandbox::get().folder())) abandon(L"the trace files are not in the sandbox: " + s.file);
    CreateDirectoryW(folderOf(st.sessions[BootMain].file).c_str(), nullptr);
    return st;
}

void testSwitching() {
    const BootCaptureState off = begin();
    CHECK(off.sessions[BootMain].name != off.sessions[BootKernelEvents].name &&
          off.sessions[BootMain].file != off.sessions[BootKernelEvents].file && marker() == 0);
    const bool commandLines = systemProcessProviderAvailable();
    std::vector<std::wstring> log;
    for (int again = 0; again < 2; ++again) {   // turning it on when it is on changes nothing
        log.clear();
        const std::wstring problem = setBootCaptureFromHere(true, log);
        const BootCaptureState on = bootCaptureState();
        expect(problem.empty() && on.on && on.commandLines == commandLines && !log.empty(), L"it is turned on",
               problem);
        for (size_t i = 0; i < BootSessionCount; ++i) {
            const auto& s = on.sessions[i];
            const bool expected = i == BootMain || commandLines;
            CHECK(s.registered == expected && !s.incomplete && s.running == expected);
            if (!expected) continue;
            DWORD start = 0, size = 0;
            std::wstring file;
            CHECK(reg::readDword(sessionKey(s), L"Start", start) && start == 1 &&
                  reg::readString(sessionKey(s), L"FileName", file) && file == s.file);
            CHECK(reg::readDword(sessionKey(s), L"MaxFileSize", size) && size > 0 && size < bootCaptureMaxMb());
        }
        CHECK(marker() == (commandLines ? 2u : 1u));
    }
    // Off takes everything along: registration, note, recordings, also one that was waiting to be read.
    const std::wstring recording = off.sessions[BootMain].file, waiting = aside(off.sessions[BootKernelEvents].file);
    writeFile(recording, kNoTrace);
    writeFile(waiting, kNoTrace);
    CHECK(bootCaptureState().sessions[BootMain].fileBytes == sizeof(kNoTrace) - 1);
    log.clear();
    const std::wstring problem = setBootCapture(false, log);
    const BootCaptureState after = bootCaptureState();
    expect(problem.empty() && !after.on && !after.commandLines && marker() == 0, L"it is turned off", problem);
    for (const auto& s : after.sessions)
        CHECK(!s.registered && !s.incomplete && !s.running && !reg::keyExists(sessionKey(s)));
    CHECK(!fileExists(recording) && !fileExists(waiting) && logged(log, recording) && logged(log, waiting));
    CHECK(setBootCapture(false, log).empty());   // off already
}

// Somebody else, or half an update, has been at the registration.
void testIncomplete() {
    begin();
    std::vector<std::wstring> log;
    CHECK(setBootCapture(true, log).empty());
    const auto main = [] {
        return bootCaptureState().sessions[BootMain];
    };
    const RegPath key = sessionKey(main());
    CHECK(reg::writeString(key, L"FileName", L"C:\\elsewhere.etl") == ERROR_SUCCESS && main().incomplete &&
          !main().registered && !bootCaptureState().on);
    CHECK(reg::deleteValue(key, L"FileName") == ERROR_SUCCESS && main().incomplete && !bootCaptureState().on);
    // Windows is not told to start it
    CHECK(reg::writeDword(key, L"Start", 0) == ERROR_SUCCESS && !main().incomplete && !main().registered);
    CHECK(setBootCapture(true, log).empty() && main().registered && !main().incomplete && bootCaptureState().on);
    CHECK(reg::writeDword(key, L"Status", ERROR_DISK_FULL) == ERROR_SUCCESS && main().statusKnown &&
          main().lastStartError == ERROR_DISK_FULL);
    CHECK(reg::deleteValue(key, L"FileName") == ERROR_SUCCESS && setBootCapture(false, log).empty() &&
          !main().incomplete && !reg::keyExists(key));

    // Another copy is reading: turning it on waits until that is done. A second reading is refused.
    Handle turn(CreateFileW((folderOf(main().file) + L"\\" + main().name + L".import.lock").c_str(), GENERIC_WRITE, 0,
                            nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!CHECK(static_cast<bool>(turn))) return;
    ProcessHistory history;
    ProcessHistory::Config memory;
    memory.keepOnDisk = false;
    memory.checkFiles = false;
    memory.sources.process = [](u32, ProcessHistory::Alive&) {
        return false;
    };
    memory.sources.account = [](const std::wstring& sid) {
        return sid;
    };
    memory.sources.startupEntries = memory.sources.scheduledTasks = [] {
        return std::vector<StartupItem>();
    };
    history.start(memory, nullptr);
    size_t added = 1;
    const std::wstring refusal = importBootCapture(history, added);
    expect(!refusal.empty() && added == 0, L"two copies do not read at one time", refusal);
    std::thread other([&] {
        Sleep(700);
        turn.reset();
    });
    const double from = monotonicSeconds();
    const std::wstring problem = setBootCapture(true, log);
    const double waited = monotonicSeconds() - from;
    other.join();
    expect(problem.empty() && waited > 0.4 && bootCaptureState().on, L"the switch waits for the one that reads",
           format(L"%.1f s; ", waited) + problem);
    history.stop();
    CHECK(setBootCapture(false, log).empty());
}

void testImport() {
    const BootCaptureState off = begin();
    ProcessHistory history;
    size_t added = 7;
    // A history that is not running would not keep it: the recording stays where it is.
    const std::wstring file = off.sessions[BootMain].file;
    writeFile(file, kNoTrace);
    CHECK(!importBootCapture(history, added).empty() && added == 0 && fileExists(file) && !fileExists(aside(file)));
    DeleteFileW(file.c_str());

    ProcessHistory::Config memory;
    memory.keepOnDisk = false;
    memory.checkFiles = false;
    memory.sources.process = [](u32, ProcessHistory::Alive&) {
        return false;
    };
    memory.sources.account = [](const std::wstring& sid) {
        return sid;
    };
    memory.sources.startupEntries = memory.sources.scheduledTasks = [] {
        return std::vector<StartupItem>();
    };
    history.start(memory, nullptr);
    CHECK(importBootCapture(history, added).empty() && added == 0);   // nothing has been recorded
    std::vector<std::wstring> log;
    CHECK(setBootCapture(true, log).empty());

    // A recording that cannot be read is kept for a second try, and the session goes on meanwhile.
    writeFile(file, kNoTrace);
    const std::wstring first = importBootCapture(history, added);
    expect(!first.empty() && added == 0 && !fileExists(file) && fileExists(aside(file)) &&
               bootCaptureState().sessions[BootMain].running,
           L"a recording that cannot be read is set aside", first);
    // The second try is its last, so that it does not stand in the way of later ones for ever.
    const std::wstring second = importBootCapture(history, added);
    expect(!second.empty() && added == 0 && !fileExists(aside(file)), L"it is let go after the second try", second);
    CHECK(importBootCapture(history, added).empty() && history.count() == 0);
    // An old one and a new one: both are looked at, and the new one gets its second try.
    writeFile(aside(file), kNoTrace);
    writeFile(file, "another one, also none");
    CHECK(!importBootCapture(history, added).empty() && !fileExists(file) && fileExists(aside(file)));
    const std::vector<u8> kept = readFile(aside(file));
    CHECK(std::string(kept.begin(), kept.end()) == "another one, also none");
    history.stop();
    CHECK(!importBootCapture(history, added).empty() && fileExists(aside(file)));
    CHECK(setBootCapture(false, log).empty() && !fileExists(aside(file)));

    // Nothing is ever recorded without administrator rights. (With them the trial would run for real, sandbox
    // or not: what it records is tried by tools\tests\history-tests.ps1 -Elevated.)
    if (isElevated()) return skip(L"a trial of the capture without administrator rights", L"this test has them");
    std::vector<ProcLife> lives(1);
    CHECK(!bootCaptureTrial(1, lives).empty() && lives.empty());
}

void testFiles() {
    const TempFolder folder(L"traces");
    std::vector<ProcLife> out(3);
    const TraceReading none = readProcessTrace({}, out);
    CHECK(none.error.empty() && none.incomplete.empty() && out.empty());
    // never recorded: nothing to say about it
    CHECK(readProcessTrace({folder.file(L"no such.etl"), folder.file(L"no such folder\\x.etl")}, out).error.empty() &&
          out.empty());
    writeFile(folder.file(L"text.etl"), kNoTrace);
    writeFile(folder.file(L"empty.etl"), "");
    writeFile(folder.file(L"zeros.etl"), std::string(200000, '\0'));
    Random random(61);
    std::string noise(200000, ' ');
    for (char& c : noise)
        c = static_cast<char>(random.byte());
    writeFile(folder.file(L"noise.etl"), noise);
    CreateDirectoryW(folder.file(L"folder.etl").c_str(), nullptr);
    for (const wchar_t* name : {L"text.etl", L"empty.etl", L"zeros.etl", L"noise.etl", L"folder.etl"}) {
        const TraceReading r = readProcessTrace({folder.file(name)}, out);
        expect(!r.error.empty() && out.empty(), std::wstring(L"this is no trace: ") + name,
               r.error + L" " + r.incomplete);
    }
    CHECK(!readProcessTrace({folder.file(L"no such.etl"), folder.file(L"text.etl"), folder.file(L"noise.etl")}, out)
               .error.empty());
    checkNoHandleLeft(L"files that are no traces", 50,
                      [&] { (void)readProcessTrace({folder.file(L"text.etl"), folder.file(L"noise.etl")}, out); });
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"bootcapture_test",
                    {{L"switching", L"on and off", testSwitching},
                     {L"incomplete", L"a registration somebody has been at, and two copies at once", testIncomplete},
                     {L"import", L"recordings into the history, and ones that cannot be read", testImport},
                     {L"files", L"trace files that are none", testFiles}});
}
