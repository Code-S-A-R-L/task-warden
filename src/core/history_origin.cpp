#include "core/history_origin.h"

#include "core/process.h"

namespace tw {
namespace hist {

namespace {

bool contains(const std::vector<std::wstring>* list, std::wstring_view name) {
    if (!list) return false;
    for (const std::wstring& s : *list)
        if (equalsI(s, name)) return true;
    return false;
}

// Is it the program Windows keeps at this place below its folder?
bool isWindowsProgram(const ProcRecord& r, const wchar_t* place) {
    return !r.pathGuessed && equalsI(r.path, windowsDir() + L"\\" + place);
}

// Anybody can start most of Windows' own programs. The copies that matter here run as the system.
// (Unknown: this program had no right to ask.)
bool runsAsSystem(const ProcRecord& r) {
    return r.integrity == Integrity::Unknown || r.integrity == Integrity::System || r.integrity == Integrity::Protected;
}

// The word that follows `tag` (lower case) in `text`, or nothing.
std::wstring wordAfter(const std::wstring& text, std::wstring_view tag) {
    const size_t at = toLower(text).find(tag);
    if (at == std::wstring::npos) return {};
    const std::wstring rest = trim(std::wstring_view(text).substr(at + tag.size()));
    return cutText(rest.substr(0, rest.find_first_of(L" \t")), kNameChars);
}

constexpr std::wstring_view kServiceTag = L" -s ", kGroupTag = L" -k ", kAppIdTag = L"/processid:",
                            kServerNameTag = L"-servername:";

// Programs that run something else: what they were told to run says more than their name.
bool isScriptHost(const std::wstring& name) {
    for (const wchar_t* host :
         {L"cmd.exe", L"powershell.exe", L"pwsh.exe", L"wscript.exe", L"cscript.exe", L"mshta.exe", L"rundll32.exe"})
        if (equalsI(name, host)) return true;
    return false;
}

}   // namespace

Broker brokerOf(const ProcRecord& p, const std::vector<std::wstring>* services) {
    const bool system = runsAsSystem(p);
    if (system && p.session == 0 && isWindowsProgram(p, L"System32\\services.exe")) return Broker::ServiceManager;
    if (contains(services, L"Schedule")) return Broker::TaskScheduler;
    // (they run as the user the task is for)
    for (const wchar_t* host : {L"System32\\taskhostw.exe", L"System32\\taskhost.exe", L"System32\\taskeng.exe"})
        if (isWindowsProgram(p, host)) return Broker::TaskScheduler;
    if (system &&
        (isWindowsProgram(p, L"System32\\wbem\\WmiPrvSE.exe") || isWindowsProgram(p, L"SysWOW64\\wbem\\WmiPrvSE.exe")))
        return Broker::Wmi;
    if (contains(services, L"DcomLaunch") || contains(services, L"BrokerInfrastructure")) return Broker::ComLauncher;
    if (contains(services, L"Appinfo")) return Broker::Elevation;
    if (isWindowsProgram(p, L"explorer.exe") || isWindowsProgram(p, L"SysWOW64\\explorer.exe")) return Broker::Shell;
    if (isWindowsProgram(p, L"System32\\userinit.exe")) return Broker::SignIn;   // (runs as the user who signs in)
    for (const wchar_t* part :
         {L"System32\\winlogon.exe", L"System32\\wininit.exe", L"System32\\smss.exe", L"System32\\csrss.exe"})
        if (system && isWindowsProgram(p, part)) return Broker::SignIn;
    return Broker::None;
}

std::wstring hostedService(const ProcRecord& process, const ProcRecord* parent) {
    // The command line is worth something only when the service manager wrote it.
    if (!parent || brokerOf(*parent, nullptr) != Broker::ServiceManager ||
        !isWindowsProgram(process, L"System32\\svchost.exe"))
        return {};
    const std::wstring group = wordAfter(process.commandLine, kGroupTag);
    if (group.empty()) return {};
    if (std::wstring service = wordAfter(process.commandLine, kServiceTag); !service.empty()) return service;
    // The host of the COM launcher runs several services at once and is started for the group alone.
    return equalsI(group, L"DcomLaunch") ? std::wstring(L"DcomLaunch") : std::wstring();
}

std::wstring comAppId(const std::wstring& commandLine) {
    const std::wstring id = wordAfter(commandLine, kAppIdTag);
    static constexpr std::wstring_view kForm = L"{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}";
    if (id.size() != kForm.size()) return {};
    for (size_t i = 0; i < kForm.size(); ++i) {
        const bool hexDigit =
            (id[i] >= L'0' && id[i] <= L'9') || (id[i] >= L'a' && id[i] <= L'f') || (id[i] >= L'A' && id[i] <= L'F');
        if (kForm[i] == L'x' ? !hexDigit : id[i] != kForm[i]) return {};
    }
    return id;
}

const StartupItem* closestItem(const std::vector<StartupItem>* items, const ProcRecord& r, bool tasks,
                               u32& candidates) {
    candidates = 0;
    if (!items || r.path.empty()) return nullptr;
    const StartupItem* best = nullptr;
    bool bestHasArgs = false;
    for (const StartupItem& it : *items) {
        if ((it.source == StartupItem::Source::ScheduledTask) != tasks) continue;
        if (it.imagePath.empty() || !equalsI(it.imagePath, r.path)) continue;
        ++candidates;
        // Several entries can run the same program (cmd.exe, a script host): the one whose arguments
        // also appear in this process's command line is the better match.
        const std::wstring program = toLower(baseName(it.imagePath));
        const size_t at = toLower(it.command).find(program);
        std::wstring args = at == std::wstring::npos ? std::wstring() : trim(it.command.substr(at + program.size()));
        while (!args.empty() && (args[0] == L'"' || args[0] == L' '))
            args.erase(0, 1);
        const bool hasArgs = !args.empty() && containsI(r.commandLine, args);
        if (!best || (hasArgs && !bestHasArgs)) {
            best = &it;
            bestHasArgs = hasArgs;
        }
    }
    return best;
}

OriginEntry entryOf(const StartupItem& item) {
    if (item.source == StartupItem::Source::ScheduledTask)
        return OriginEntry{OriginEntry::Kind::Task, item.keyPath.empty() ? L"\\" : item.keyPath, item.name};
    return OriginEntry{OriginEntry::Kind::Startup, item.location, item.name};
}

std::wstring programFromCommandLine(const std::wstring& commandLine) {
    const std::wstring s = trim(commandLine);
    std::wstring program;
    if (!s.empty() && s[0] == L'"') {
        const size_t quote = s.find(L'"', 1);
        if (quote == std::wstring::npos) return {};
        program = s.substr(1, quote - 1);
    } else {
        // Without quotes the program can be any beginning of the line that ends at a blank. The first
        // that ends in ".exe" is taken - if nothing in it looks like the beginning of the arguments:
        // "C:\a b.exe /x" is clear, "C:\Windows\system32\cmd /c C:\tools\x.exe" is not.
        constexpr std::wstring_view kExe = L".exe";
        const std::wstring low = toLower(s);
        for (size_t at = low.find(kExe); at != std::wstring::npos; at = low.find(kExe, at + 1)) {
            const size_t end = at + kExe.size();
            // "C:\my.exercise\run.exe", "C:\a.exe.d\b.exe"
            if (end != s.size() && s[end] != L' ' && s[end] != L'\t') continue;
            program = s.substr(0, end);
            break;
        }
        // some other kind of program file. (Without an extension Windows would still have to look
        // for it.)
        if (program.empty()) {
            program = s.substr(0, s.find_first_of(L" \t"));
            if (baseName(program).find(L'.') == std::wstring::npos) return {};
        }
        if (program.find(L':', 2) != std::wstring::npos || program.find(L" /") != std::wstring::npos ||
            program.find(L" -") != std::wstring::npos)
            return {};
    }
    const bool full = program.size() > 3 && iswalpha(program[0]) && program[1] == L':' && program[2] == L'\\';
    return full && program.find_first_of(L"\"<>|*?") == std::wstring::npos ? program : std::wstring();
}

}   // namespace hist

namespace {

// Names the service a process runs. Only a name that the service manager itself gave makes an
// entry that could be switched off: one read off the command line is for showing.
void nameService(ProcOrigin& o, const ProcRecord& r, const OriginFacts& f) {
    o.kind = OriginKind::Service;
    if (f.ownServices && !f.ownServices->empty()) {
        o.name = (*f.ownServices)[0];
        o.others = (u32)f.ownServices->size() - 1;
        o.target = OriginEntry{OriginEntry::Kind::Service, {}, o.name};
    } else {
        o.name = hist::hostedService(r, f.parent);
    }
}

void nameTask(ProcOrigin& o, const ProcRecord& r, const OriginFacts& f) {
    o.kind = OriginKind::ScheduledTask;
    u32 candidates = 0;
    const StartupItem* task = hist::closestItem(f.tasks, r, true, candidates);
    if (!task) return;
    o.target = hist::entryOf(*task);
    o.name = (o.target.where == L"\\" ? o.target.where : o.target.where + L"\\") + o.target.name;
    o.others = candidates - 1;
}

void nameComServer(ProcOrigin& o, const ProcRecord& r, const OriginFacts& f) {
    if (std::wstring app = hist::wordAfter(r.commandLine, hist::kServerNameTag); !app.empty()) {
        o.kind = OriginKind::PackagedApp;
        o.name = std::move(app);
        return;
    }
    o.kind = OriginKind::ComServer;
    if (hist::isWindowsProgram(r, L"System32\\dllhost.exe") || hist::isWindowsProgram(r, L"SysWOW64\\dllhost.exe"))
        o.name = f.comClass.empty() ? hist::comAppId(r.commandLine) : f.comClass;
}

void nameShellStart(ProcOrigin& o, const ProcRecord& r, const OriginFacts& f) {
    u32 candidates = 0;
    const StartupItem* item = hist::closestItem(f.startup, r, false, candidates);
    o.kind = item ? OriginKind::StartupEntry : OriginKind::Shell;
    if (!item) return;
    o.target = hist::entryOf(*item);
    o.name = item->name;
}

void nameParent(ProcOrigin& o, const ProcRecord& parent) {
    o.kind = OriginKind::Parent;
    o.name = parent.name;
    if (hist::isScriptHost(parent.name)) o.parentCommand = hist::cutText(parent.commandLine, hist::kExcerptChars);
}

}   // namespace

ProcOrigin describeOrigin(const ProcRecord& r, const OriginFacts& f) {
    using hist::Broker;
    ProcRecord described;   // (what the sentence is made from: the numbers of `r`, and the origin found here)
    described.ppid = r.ppid;
    described.creatorPid = r.creatorPid;
    described.creatorName = r.creatorName;
    ProcOrigin& o = described.origin;
    o.described = true;
    if (f.parent) o.parentName = f.parent->name;
    // the process that made it is not the one Windows recorded as its parent
    if (r.creatorPid && r.creatorPid != r.ppid) {
        o.kind = hist::contains(f.creatorServices, L"Appinfo") ? OriginKind::Elevation : OriginKind::Parent;
    } else if (!f.parent) {
        // a service is still recognisable by itself
        if (f.ownServices && !f.ownServices->empty()) nameService(o, r, f);
    } else {
        switch (hist::brokerOf(*f.parent, f.parentServices)) {
            case Broker::ServiceManager: nameService(o, r, f); break;
            case Broker::TaskScheduler: nameTask(o, r, f); break;
            case Broker::Wmi: o.kind = OriginKind::Wmi; break;
            case Broker::ComLauncher: nameComServer(o, r, f); break;
            case Broker::Elevation: o.kind = OriginKind::Elevation; break;
            case Broker::Shell: nameShellStart(o, r, f); break;
            case Broker::SignIn: o.kind = OriginKind::SignIn; break;
            case Broker::None: nameParent(o, *f.parent); break;
        }
    }
    o.name = hist::cutText(std::move(o.name), hist::kNameChars);
    if (!wellFormed(o.target)) o.target = {};
    o.detail = originSentence(described);
    return std::move(o);
}

}   // namespace tw
