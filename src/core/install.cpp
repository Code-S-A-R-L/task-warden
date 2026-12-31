#include "core/install.h"

#include "core/buildinfo.h"
#include "core/fileinfo.h"
#include "core/fileinfo_files.h"
#include "core/hardening_files.h"
#include "core/history_store.h"
#include "core/install_command.h"
#include "core/install_files.h"
#include "core/install_former.h"
#include "core/install_shortcut.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace tw {

using namespace reg;

namespace {

const wchar_t kIfeoTaskmgr[] =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\taskmgr.exe";
const wchar_t kDebugger[] = L"Debugger";                   // in there: the program Windows starts instead
const wchar_t kPreviousDebugger[] = L"PreviousDebugger";   // under a key of our own: what was there before us
const wchar_t kUninstallKeys[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Whether Task Manager's Startup page has switched a sign-in entry off, by the entry's name.
const wchar_t kRunApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
const wchar_t kHidden[] = L"--hidden";   // what the sign-in entry starts the program with

// ================================================================ where things go
// The places of an installation, worked out once for each thing that is done and then handed on, so
// that every step of it means the same places.
struct Layout {
    std::wstring dir;         // ...\Program Files\Task Warden
    std::wstring gui, cli;    // the two programs there
    std::wstring formerDir;   // the folder beside it that the program was installed to under its former name
};
Layout layout() {
    const Machine& machine = thisMachine();
    const std::wstring programs = machine.programFiles();
    Layout at;
    at.dir = programs + L"\\" + product::kName;
    at.gui = at.dir + L"\\" + machine.guiProgram();
    at.cli = at.dir + L"\\" + machine.cliProgram();
    at.formerDir = programs + L"\\" + product::kFormerName;
    return at;
}

std::wstring shortcutIn(const std::wstring& startMenu) {
    return startMenu + L"\\" + product::kName + L".lnk";
}

// A copy of this program, by the name of its file.
bool isCopyOfUs(const std::wstring& exe) {
    return equalsI(baseName(exe), thisMachine().guiProgram());
}

std::wstring withReason(const std::wstring& what, LONG rc) {
    return what + L": " + errorMessage((DWORD)rc);
}

// ================================================================ what an uninstalled program leaves
// The settings and the process histories stay: they are the user's. The log says where they are.
const wchar_t kDeleteIt[] = L"; delete that folder if you do not want it";

// Where copies that ran with administrator rights kept their history (see historyDir in core/history_store.h).
std::wstring machineHistoryDir() {
    const std::wstring data = thisMachine().sharedData();
    return data.empty() ? data : data + L"\\" + product::kName + L"\\history";
}

// ================================================================ who stands in for Task Manager
RegPath ifeoKey() {
    return machineKey(kIfeoTaskmgr);
}
RegPath previousKey() {
    return machineKey(productKeyPath() + L"\\Task Manager");
}

// The registration: the installed copy, then the marker. Windows appends Task Manager's own
// command line after it.
std::wstring standInCommand(const std::wstring& exe) {
    return L"\"" + exe + L"\" " + standInMarker();
}

TaskManagerStandIn standInNow(const Layout& at) {
    TaskManagerStandIn s;
    std::wstring command;
    if (readStringAsWritten(ifeoKey(), kDebugger, command)) s.program = splitCommand(command).program;
    if (s.program.empty())
        s.role = TaskManagerRole::Windows;
    else if (!isCopyOfUs(s.program))
        s.role = TaskManagerRole::OtherProgram;
    else if (!programExists(s.program))
        s.role = TaskManagerRole::MissingCopy;
    else
        s.role = equalsI(s.program, at.gui) ? TaskManagerRole::Installed : TaskManagerRole::OtherCopy;
    return s;
}

// Puts the installed copy in Task Manager's place. If another program has it (`now`), its
// registration is remembered first, and when that is not possible it stays.
LONG standIn(const Layout& at, const TaskManagerStandIn& now) {
    if (now.role == TaskManagerRole::OtherProgram) {
        const LONG rc = copyValue(ifeoKey(), kDebugger, previousKey(), kPreviousDebugger);
        if (rc != ERROR_SUCCESS) return rc;
    }
    return writeString(ifeoKey(), kDebugger, standInCommand(at.gui));
}

void forgetPrevious() {
    deleteKey(previousKey());
    deleteKeyIfEmpty(machineKey(productKeyPath()));
}

// Gives the place back: to the program that had it before us (`successor`), if that is still
// there, else to Task Manager itself.
LONG stepDown(std::wstring& successor) {
    successor.clear();
    std::wstring before;
    if (readStringAsWritten(previousKey(), kPreviousDebugger, before)) {
        const std::wstring program = splitCommand(before).program;
        // (By its full path only: a bare name would be looked up in our current folder.)
        if (program.size() > 3 && program[1] == L':' && !isCopyOfUs(program) && programExists(program))
            successor = program;
    }
    const LONG rc = successor.empty() ? deleteValue(ifeoKey(), kDebugger)
                                      : copyValue(previousKey(), kPreviousDebugger, ifeoKey(), kDebugger);
    if (rc != ERROR_SUCCESS) return rc;
    forgetPrevious();
    if (successor.empty()) deleteKeyIfEmpty(ifeoKey());
    return ERROR_SUCCESS;
}

std::wstring whoAnswersNow(const std::wstring& successor) {
    return successor.empty() ? std::wstring(L"Ctrl+Shift+Esc opens Windows Task Manager again")
                             : L"Ctrl+Shift+Esc opens " + successor + L" again, as it did before Task Warden";
}
const wchar_t kNotGivenBack[] = L"could not give Ctrl+Shift+Esc back to Task Manager";

// ================================================================ what may be installed
// What this very program, the one that is running, can say about the files that belong with it.
struct OwnBuild {
    bool isSigned = false;     // its file carries a signature
    SignatureInfo signature;   // (then) what became of verifying it
    // SHA-256 of the tw.exe it was built together with; empty: the build did not record it
    std::wstring cliFingerprint;
};

OwnBuild ownBuild(const OwnImage& self) {
    OwnBuild own;
    // From the program in memory, not from its file: nobody can have changed that one.
    const auto* base = reinterpret_cast<const BYTE*>(&__ImageBase);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew);
    own.isSigned = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY].Size != 0;
    if (own.isSigned) own.signature = verifySignature(self.file.get(), self.path);
    if (const HRSRC found = FindResourceW(nullptr, L"TW_CLI_SHA256", RT_RCDATA)) {
        constexpr DWORD kHexDigits = 64;
        const HGLOBAL loaded = LoadResource(nullptr, found);
        const auto* text = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
        if (text && SizeofResource(nullptr, found) >= kHexDigits)
            own.cliFingerprint = widenAnsi(std::string_view(text, kHexDigits));
    }
    return own;
}

// Why a staged copy must not be installed; empty when nothing speaks against it.
//
// The files come from the folder this copy was started from, which may be one that anybody can write
// to. What is checked is the copy that has been made in the installation folder, where nobody without
// administrator rights can change it any more. A signed program installs only files that were signed
// with the same certificate - not just one made out to the same name. An unsigned one has nothing
// to tell its publisher by. For its own file it is enough that it is the one that is running (see
// holdOwnImage), which is what the person at the screen approved. For the command line tool, which
// nobody was asked about, it goes by the fingerprint its build left in it.
std::wstring objectionTo(const ProgramFile& file, bool isOwnFile, const OwnBuild& own) {
    const std::wstring name = baseName(file.target);
    if (own.isSigned) {
        if (own.signature.state != SignState::Valid)
            return L"this program's own signature could not be verified, so it cannot vouch for " + name;
        const Handle staged(
            CreateFileW(file.staged.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        if (staged && sameSigner(verifySignature(staged.get(), file.staged), own.signature)) return {};
        return name + L" is not signed with the certificate of " + own.signature.signer +
               L" that this program is signed with";
    }
    if (isOwnFile || own.cliFingerprint.empty()) return {};
    std::wstring fingerprint;
    if (!sha256File(file.staged, fingerprint)) return name + L" could not be checked";
    return equalsI(fingerprint, own.cliFingerprint) ? std::wstring()
                                                    : name + L" is not the one this program was built together with";
}

// "taskwarden.exe -> C:\...\taskwarden.exe  (build 41 replaced by build 42)", or "(build 42 again)"
std::wstring installedLine(const std::wstring& target) {
    std::wstring line = baseName(target) + L" -> " + target;
    BuildId before;
    if (!buildOfFile(target, before)) return line;
    const bool same = compareBuilds(before, thisBuild()) == BuildRelation::Same;
    return line + L"  (" + (same ? buildText() + L" again" : buildText(before) + L" replaced by " + buildText()) + L")";
}

// Stages the command line tool that lies beside this program. It is opened once and held: what is
// copied is what was opened, and a link in its place is refused. Returns an error message, or
// nothing; `passedOver` says why there is no tool to install, when there is none.
std::wstring stageTool(const std::wstring& from, const OwnBuild& own, ProgramFile& file, std::wstring& passedOver) {
    const std::wstring name = baseName(file.target), path = from + L"\\" + name;
    const Handle tool(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!tool) {
        const DWORD why = GetLastError();
        if (why != ERROR_FILE_NOT_FOUND) return withReason(L"could not read " + name, (LONG)why);
        passedOver = name + L" is not next to this copy";
        return {};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(tool.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        passedOver = name + L" is not an ordinary file and was not installed";
        return {};
    }
    if (const std::wstring err = stageFile(tool.get(), file); !err.empty()) return err;
    if (const std::wstring objection = objectionTo(file, false, own); !objection.empty())
        passedOver = objection + L" and was not installed";
    return {};
}

// Puts both programs into the installation folder, or neither. A command line tool that is missing,
// or that nothing vouches for, does not keep the program itself from being installed.
std::wstring installFiles(const Layout& at, std::vector<std::wstring>& log) {
    static const wchar_t kNothingChanged[] = L"; nothing was changed";
    OwnImage self;
    if (const std::wstring err = holdOwnImage(self); !err.empty()) return err + kNothingChanged;
    const wchar_t *const window = thisMachine().guiProgram(), *const commands = thisMachine().cliProgram();
    if (equalsI(baseName(self.path), commands))
        return std::wstring(L"installing is done by ") + window + kNothingChanged;
    const std::wstring from = dirName(self.path);
    if (programExists(at.gui) && (equalsI(from, at.dir) || isSameFile(self.file.get(), at.gui))) {
        // (Not even when the file of this copy has stepped aside for a newer one: that one stays.)
        log.push_back(L"this copy runs from the installation itself; the program files were left as they are");
        return {};
    }
    if (!createFolders(at.dir)) return withReason(L"could not create " + at.dir, (LONG)GetLastError());
    sweepAside(at.dir, {window, commands});

    const OwnBuild own = ownBuild(self);
    std::vector<ProgramFile> files(2);
    ProgramFile &program = files[0], &tool = files[1];
    program.target = at.gui;
    tool.target = at.cli;
    std::wstring passedOver;
    std::wstring err = stageFile(self.file.get(), program);
    if (err.empty()) err = objectionTo(program, true, own);
    if (err.empty()) err = stageTool(from, own, tool, passedOver);
    if (!err.empty()) {
        dropStaged(files);
        return err + kNothingChanged;
    }
    if (!passedOver.empty()) {
        dropStaged({tool});
        files.pop_back();
        log.push_back(passedOver + L"; the installed one, if any, was left as it is");
    }

    std::vector<std::wstring> lines;
    for (const ProgramFile& f : files)
        lines.push_back(installedLine(f.target));
    if (files.size() > 1 && !own.isSigned && own.cliFingerprint.empty())
        lines[1] += L"  - as it was found: this build has nothing to check it against";
    err = placeFiles(files);
    dropStaged(files);
    if (!err.empty()) return err;
    for (size_t i = 0; i < files.size(); ++i)
        log.push_back(lines[i] + (files[i].oldInUse
                                      ? L"  - a copy of the old one is running and carries on until it is closed"
                                      : L""));
    return {};
}

// The entry under Apps (Settings > Apps > Installed apps).
RegPath appsKey() {
    return machineKey(std::wstring(kUninstallKeys) + product::kId);
}

u64 sizeOfFile(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)
               ? (u64)fad.nFileSizeHigh << 32 | fad.nFileSizeLow
               : 0;
}

// Written about the files that are there now, whichever copy put them there.
LONG registerWithApps(const Layout& at) {
    BuildId id;
    if (!buildOfFile(at.gui, id)) id = thisBuild();
    const u64 bytes = sizeOfFile(at.gui) + sizeOfFile(at.cli);
    const std::pair<const wchar_t*, std::wstring> texts[] = {
        {L"DisplayName", product::kName},
        // (A plain version, as others compare it: without the mark of a build with local changes.)
        {L"DisplayVersion", format(L"%s.%u", L"" TASKWARDEN_VERSION, id.number)},
        {L"Publisher", product::kPublisher},
        {L"URLInfoAbout", product::kHomepage},
        {L"InstallLocation", at.dir},
        {L"DisplayIcon", at.gui},
        {L"UninstallString", L"\"" + at.gui + L"\" --uninstall"},
    };
    const std::pair<const wchar_t*, DWORD> numbers[] = {
        {L"NoModify", 1u}, {L"NoRepair", 1u}, {L"EstimatedSize", (DWORD)((bytes + 1023) / 1024)}};
    const RegPath key = appsKey();
    LONG rc = ERROR_SUCCESS;
    for (const auto& [name, text] : texts)
        if (rc == ERROR_SUCCESS) rc = writeString(key, name, text);
    for (const auto& [name, number] : numbers)
        if (rc == ERROR_SUCCESS) rc = writeDword(key, name, number);
    return rc;
}

// Ctrl+Shift+Esc, as the installation leaves it. Returns what went wrong, or nothing.
std::wstring settleTaskManager(TaskMgrChoice choice, const Layout& at, const FormerInstall& former,
                               std::vector<std::wstring>& log) {
    TaskManagerStandIn now = standInNow(at);
    // The installation under the former name counts as ours - that very file, not anything called so.
    if (former.ours && equalsI(now.program, former.gui)) now.role = TaskManagerRole::OtherCopy;
    const bool ours = now.role != TaskManagerRole::Windows && now.role != TaskManagerRole::OtherProgram;

    if (!ours && choice != TaskMgrChoice::On) {
        if (now.role == TaskManagerRole::OtherProgram)
            log.push_back(L"Ctrl+Shift+Esc is taken by another program and was left alone: " + now.program);
        else
            log.push_back(L"Ctrl+Shift+Esc still opens Windows Task Manager (Settings > Use Task Warden instead of "
                          L"Task Manager changes that)");
        return {};
    }
    if (choice == TaskMgrChoice::Off) {
        std::wstring successor;
        if (const LONG rc = stepDown(successor); rc != ERROR_SUCCESS) return withReason(kNotGivenBack, rc);
        log.push_back(whoAnswersNow(successor));
        return {};
    }
    // (Also when it names the installed copy already: that brings a registration from before the marker up to date.)
    if (const LONG rc = standIn(at, now); rc != ERROR_SUCCESS)
        return withReason(L"could not point Ctrl+Shift+Esc at the installed copy", rc);
    if (now.role == TaskManagerRole::Windows)
        log.push_back(L"Ctrl+Shift+Esc now opens Task Warden");
    else if (now.role == TaskManagerRole::Installed)
        log.push_back(L"Ctrl+Shift+Esc opens the installed copy (as before)");
    else if (ours)
        log.push_back(L"Ctrl+Shift+Esc now opens the installed copy (it opened " + now.program + L")");
    else
        log.push_back(L"Ctrl+Shift+Esc now opens the installed copy (it opened " + now.program +
                      L", which gets it back when this is turned off)");
    return {};
}

// ================================================================ the user part
// The sign-in entry, moved to the installed copy: the one made under the former name - the same
// choice, under the present name - and one that names a copy somewhere else (the folder a build was
// run from).
void installUser(const Layout& at, const FormerInstall& former, std::vector<std::wstring>& log) {
    if (!programExists(at.gui)) return;
    const RegPath key = userKey(kRunKey), approved = userKey(kRunApprovedKey);
    const auto point = [&](const CommandParts& entry) {
        return writeString(key, product::kName,
                           L"\"" + at.gui + L"\" " + (entry.arguments.empty() ? kHidden : entry.arguments));
    };

    std::wstring command;
    if (readString(key, product::kFormerName, command)) {
        const CommandParts entry = splitCommand(command);
        if (!former.ours || !equalsI(entry.program, former.gui)) {
            log.push_back(L"a sign-in entry called " + std::wstring(product::kFormerName) +
                          L" is not known to be this program's, and was left alone: " + entry.program);
        } else if (point(entry) == ERROR_SUCCESS) {
            copyValue(approved, product::kFormerName, approved, product::kName);   // (switched off stays switched off)
            deleteValue(approved, product::kFormerName);
            deleteValue(key, product::kFormerName);
            log.push_back(L"the sign-in entry made under the former name now starts the installed copy");
        }
    }
    if (!readString(key, product::kName, command)) return;
    const CommandParts entry = splitCommand(command);
    if (!isCopyOfUs(entry.program) || equalsI(entry.program, at.gui)) return;
    if (point(entry) == ERROR_SUCCESS)
        log.push_back(L"the sign-in entry now starts the installed copy (it started " + entry.program + L")");
}

void uninstallUser(const Layout& at, std::vector<std::wstring>& log) {
    const RegPath key = userKey(kRunKey);
    std::wstring command;
    if (readString(key, product::kName, command)) {
        const std::wstring exe = splitCommand(command).program;
        const bool gone = isCopyOfUs(exe) && (equalsI(exe, at.gui) || !programExists(exe));
        if (gone && deleteValue(key, product::kName) == ERROR_SUCCESS) log.push_back(L"the sign-in entry is removed");
    }
    if (const std::wstring settings = appDataDir(); !settings.empty())
        log.push_back(L"your settings are kept in " + settings + kDeleteIt);
    // (A copy with administrator rights keeps a history of its own somewhere else, and does not ask the
    // environment where this user's is: then the place is named the way Explorer's address bar takes it.)
    if (isElevated() && thisMachine().historiesApart())
        log.push_back(std::wstring(L"your process history, if there is any, is kept in %LOCALAPPDATA%\\") +
                      product::kName + L"\\history" + kDeleteIt);
    else if (const std::wstring history = historyDir(); isFolder(history))
        log.push_back(L"your process history is kept in " + history + kDeleteIt);
}

// ================================================================ the elevated half
const wchar_t* taskMgrSwitch(TaskMgrChoice c) {
    return c == TaskMgrChoice::On ? L"--taskmgr on" : c == TaskMgrChoice::Off ? L"--taskmgr off" : L"--taskmgr keep";
}

// The machine part, done by a copy of this program that Windows starts with administrator rights.
std::wstring runElevatedPart(const wchar_t* what, TaskMgrChoice taskmgr, std::vector<std::wstring>& log) {
    return runElevatedSelf(std::wstring(what) + L" --machine-only " + taskMgrSwitch(taskmgr), log);
}

}   // namespace

// ================================================================ asking
std::wstring installDir() {
    return layout().dir;
}
std::wstring installedExePath() {
    return layout().gui;
}
bool runningInstalledCopy() {
    return equalsI(exePath(), installedExePath());
}

InstalledCopy installedCopy() {
    InstalledCopy c;
    const std::wstring exe = installedExePath();
    c.present = programExists(exe);
    if (c.present) c.readable = buildOfFile(exe, c.id);
    return c;
}

const wchar_t* standInMarker() {
    return L"--as-task-manager";
}

TaskManagerStandIn currentTaskManager() {
    return standInNow(layout());
}
std::wstring taskManagerStandIn() {
    return currentTaskManager().program;
}
bool isTaskManagerReplaced() {
    const TaskManagerRole role = currentTaskManager().role;
    return role == TaskManagerRole::Installed || role == TaskManagerRole::OtherCopy;
}
bool taskManagerStandInBroken() {
    return currentTaskManager().role == TaskManagerRole::MissingCopy;
}

// ================================================================ single changes
std::wstring setTaskManagerReplaced(bool replace) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const Layout at = layout();
    const TaskManagerStandIn now = standInNow(at);
    if (!replace) {
        if (now.role == TaskManagerRole::Windows) return {};
        if (now.role == TaskManagerRole::OtherProgram)
            return L"Ctrl+Shift+Esc is taken by another program, not by Task Warden, and was left alone: " +
                   now.program;
        std::wstring successor;
        const LONG rc = stepDown(successor);
        return rc == ERROR_SUCCESS ? std::wstring() : withReason(kNotGivenBack, rc);
    }
    // For an administrator's account Windows starts Task Manager with administrator rights without
    // asking - and with it whatever stands in for it. That may only ever be the installed copy, in
    // a folder that takes administrator rights to change: a copy in a folder anyone can write to
    // would hand those rights to whoever replaces the file.
    if (!programExists(at.gui))
        return L"Task Warden has to be installed before it can stand in for Task Manager (Settings > Install on this "
               L"computer).";
    const LONG rc = standIn(at, now);
    return rc == ERROR_SUCCESS ? std::wstring() : errorMessage((DWORD)rc);
}

bool isAutoStartEnabled() {
    std::wstring command;
    if (!readString(userKey(kRunKey), product::kName, command)) return false;
    const std::wstring exe = splitCommand(command).program;
    return isCopyOfUs(exe) && programExists(exe);
}

std::wstring setAutoStart(bool enable) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const RegPath key = userKey(kRunKey);
    if (!enable) {
        const LONG rc = deleteValue(key, product::kName);
        return rc == ERROR_SUCCESS ? std::wstring() : errorMessage((DWORD)rc);
    }
    // (The sign-in entry may name a copy that is not installed: it runs with the user's own rights.)
    const std::wstring installed = installedExePath(), exe = programExists(installed) ? installed : exePath();
    const LONG rc = writeString(key, product::kName, L"\"" + exe + L"\" " + kHidden);
    return rc == ERROR_SUCCESS ? std::wstring() : errorMessage((DWORD)rc);
}

// ================================================================ install
std::wstring installMachine(TaskMgrChoice taskmgr, std::vector<std::wstring>& log) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const Layout at = layout();
    log.push_back(std::wstring(product::kName) + L" " + versionText());
    if (const std::wstring err = installFiles(at, log); !err.empty()) return err;

    // The files are in place. Whatever fails from here on is said, and does not keep the rest from being done.
    std::wstring problems;
    const auto note = [&](const std::wstring& problem) {
        problems += (problem.empty() || problems.empty() ? L"" : L"; ") + problem;
    };
    if (const LONG rc = registerWithApps(at); rc != ERROR_SUCCESS)
        note(withReason(L"the entry under Apps could not be written completely", rc));

    // Start menu. A convenience: not having it is not a failure.
    const std::wstring startMenu = thisMachine().startMenu();
    const bool shortcut =
        !startMenu.empty() && createFolders(startMenu) &&
        writeShortcut(shortcutIn(startMenu), at.gui,
                      L"Task manager: processes, performance, services, startup, network and live activity");
    log.push_back(shortcut ? L"Start menu shortcut written"
                           : L"the Start menu shortcut could not be written (the Windows shell did not cooperate); "
                             L"nothing else depends on it");

    const FormerInstall former = findFormerInstall(at.formerDir);
    note(settleTaskManager(taskmgr, at, former, log));

    if (former.found && !former.ours)
        log.push_back(L"another program called " + std::wstring(product::kFormerName) + L" was found and left alone (" +
                      former.doubt + L")");
    // last: by now nothing names it any more
    if (former.ours && problems.empty()) removeFormerInstall(former, startMenu, log);
    if (problems.empty()) return {};
    return L"the program files are installed in " + at.dir + L", but " + problems;
}

std::wstring installFromHere(TaskMgrChoice taskmgr, std::vector<std::wstring>& log) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const Layout at = layout();
    const FormerInstall former = findFormerInstall(at.formerDir);   // now: the machine part removes it
    const std::wstring err =
        thisMachine().mayChange() ? installMachine(taskmgr, log) : runElevatedPart(L"--install", taskmgr, log);
    if (err.empty()) installUser(at, former, log);
    return err;
}

std::wstring setTaskManagerFromHere(bool replace, std::vector<std::wstring>& log) {
    if (replace) return installFromHere(TaskMgrChoice::On, log);
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const std::wstring err = thisMachine().mayChange() ? setTaskManagerReplaced(false)
                                                       : runElevatedPart(L"--taskmgr-only", TaskMgrChoice::Off, log);
    if (err.empty()) log.push_back(whoAnswersNow(currentTaskManager().program));
    return err;
}

// ================================================================ uninstall
std::wstring uninstallMachine(std::vector<std::wstring>& log) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const Layout at = layout();
    // Ctrl+Shift+Esc is given back if it points here (never leave it pointing at nothing). A copy
    // somewhere else that stands in for Task Manager is not what is being uninstalled.
    const TaskManagerRole role = standInNow(at).role;
    if (role == TaskManagerRole::Installed || role == TaskManagerRole::MissingCopy) {
        std::wstring successor;
        if (const LONG rc = stepDown(successor); rc != ERROR_SUCCESS)
            return withReason(kNotGivenBack, rc) + L"; nothing was uninstalled";
        log.push_back(whoAnswersNow(successor));
    } else if (role != TaskManagerRole::OtherCopy) {
        forgetPrevious();
    }

    std::wstring left;
    const auto note = [&](const std::wstring& what) {
        left += (left.empty() ? L"" : L", ") + what;
    };
    if (const std::wstring startMenu = thisMachine().startMenu(); !startMenu.empty()) {
        const std::wstring shortcut = shortcutIn(startMenu);
        if (programExists(shortcut) && !DeleteFileW(shortcut.c_str())) note(shortcut);
    }
    if (deleteKey(appsKey()) != ERROR_SUCCESS) note(L"the entry under Apps");

    const std::initializer_list<const wchar_t*> names = {thisMachine().cliProgram(), thisMachine().guiProgram()};
    sweepAside(at.dir, names);
    bool atRestart = false;
    const auto removed = [&](Removal how, const std::wstring& what) {
        atRestart = atRestart || how == Removal::AtRestart;
        if (how == Removal::Failed) note(what);
    };
    // (In use, for one: this very program, when it was started from there. It is moved out of the way
    // and deleted when Windows next starts. Finishing the job from a copy in a temporary folder
    // instead would run a program with administrator rights from where anybody can write, and
    // leave that copy to be deleted at the next start just the same.)
    removed(removeProgramFile(at.cli), at.cli);
    removed(removeProgramFile(at.gui), at.gui);
    const Removal folder = removeProgramFolder(at.dir, names);
    removed(folder, at.dir);

    std::wstring line = std::wstring(product::kName) + L" is uninstalled";
    if (atRestart) line += L"; a file that was in use is removed when Windows next restarts";
    log.push_back(line);
    if (folder == Removal::NotOurs)
        log.push_back(L"the folder " + at.dir + L" was left: it holds files that are not Task Warden's");
    if (keyExists(machineKey(productKeyPath())))
        log.push_back(L"the registry key " + productKeyPath() +
                      L" was left: it holds settings that the installer did not make");
    if (const std::wstring history = machineHistoryDir(); isFolder(history))
        log.push_back(L"the process history that Task Warden kept while it ran as administrator is in " + history +
                      kDeleteIt);
    return left.empty() ? std::wstring() : L"Task Warden is uninstalled, but these could not be removed: " + left;
}

std::wstring uninstallFromHere(std::vector<std::wstring>& log) {
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    const Layout at = layout();
    const std::wstring err =
        thisMachine().mayChange() ? uninstallMachine(log) : runElevatedPart(L"--uninstall", TaskMgrChoice::Keep, log);
    // (also when a remnant could not be removed: the program is gone)
    if (err.empty() || !programExists(at.gui)) uninstallUser(at, log);
    return err;
}

}   // namespace tw
