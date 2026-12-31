#include "core/history_record.h"

#include "core/etw.h"
#include "core/fileinfo.h"

namespace tw {

const wchar_t* originKindName(OriginKind k) {
    switch (k) {
        case OriginKind::Parent: return L"Program";
        case OriginKind::Shell: return L"Windows shell";
        case OriginKind::StartupEntry: return L"Startup entry";
        case OriginKind::Service: return L"Service";
        case OriginKind::ScheduledTask: return L"Scheduled task";
        case OriginKind::Wmi: return L"WMI";
        case OriginKind::ComServer: return L"COM";
        case OriginKind::PackagedApp: return L"Packaged app";
        case OriginKind::Elevation: return L"Elevation";
        case OriginKind::SignIn: return L"Sign-in";
        default: return L"Unknown";
    }
}

const wchar_t* signStateName(SignState s) {
    switch (s) {
        case SignState::Unknown: return L"not checked";
        case SignState::Valid: return L"valid";
        case SignState::Unsigned: return L"not signed";
        case SignState::Invalid: return L"invalid";
        default: return L"file not readable";
    }
}

bool wellFormed(const OriginEntry& e) {
    if (e.where.size() > hist::kPathChars || e.name.size() > hist::kNameChars) return false;
    switch (e.kind) {
        case OriginEntry::Kind::None: return e.where.empty() && e.name.empty();
        case OriginEntry::Kind::Service:   // the service manager allows 256 characters, and no slashes
            return e.where.empty() && !e.name.empty() && e.name.size() <= 256 &&
                   e.name.find_first_of(L"\\/") == std::wstring::npos;
        case OriginEntry::Kind::Task:
            return !e.where.empty() && e.where[0] == L'\\' && !e.name.empty() &&
                   e.name.find(L'\\') == std::wstring::npos;
        case OriginEntry::Kind::Startup: return !e.where.empty() && !e.name.empty();
        default: return false;
    }
}

std::wstring ProcOrigin::entryText() const {
    switch (target.kind) {
        case OriginEntry::Kind::Service: return L"service|" + target.name;
        case OriginEntry::Kind::Task: return L"task|" + target.where + L"|" + target.name;
        case OriginEntry::Kind::Startup: return L"startup|" + target.where + L"|" + target.name;
        default: return {};
    }
}

bool sameFacts(const ProcOrigin& a, const ProcOrigin& b) {
    return a.described == b.described && a.kind == b.kind && a.others == b.others && a.name == b.name &&
           a.target == b.target && a.parentName == b.parentName && a.parentCommand == b.parentCommand;
}

std::wstring originLabel(const ProcOrigin& o) {
    const std::wstring kind = originKindName(o.kind);
    return o.name.empty() ? kind : kind + L": " + o.name;
}

std::optional<double> ProcRecord::lifetime(u64 now) const {
    if (endKind == EndKind::NotSeen) return std::nullopt;
    const u64 until = endKind == EndKind::Running ? now : end;
    return until > start ? (double)(until - start) / (double)kFileTimeSecond : 0.0;
}

bool ProcRecord::startedAt(u64 createTime) const {
    return startFromEvent ? sameStart(start, createTime) : start == createTime;
}

u64 recordId(u64 start, u32 pid) {
    u64 x = (start ^ ((u64)pid << 40)) * 0x9E3779B97F4A7C15ull;
    x ^= x >> 31;
    x *= 0xC2B2AE3D27D4EB4Full;
    x ^= x >> 29;
    return x ? x : 1;
}

std::wstring originSentence(const ProcRecord& r) {
    const ProcOrigin& o = r.origin;
    if (!o.described) return {};
    const std::wstring parent =
        o.parentName.empty() ? format(L"process %u", r.ppid) : format(L"%s (process %u)", o.parentName.c_str(), r.ppid);
    const std::wstring creator = r.creatorName.empty()
                                     ? format(L"process %u", r.creatorPid)
                                     : format(L"%s (process %u)", r.creatorName.c_str(), r.creatorPid);
    const bool madeByOther = r.creatorPid && r.creatorPid != r.ppid;
    switch (o.kind) {
        case OriginKind::Elevation:
            if (!madeByOther)
                return L"Started with administrator rights by the service that handles User Account Control prompts.";
            return L"Started with administrator rights through a User Account Control prompt, asked for by " + parent +
                   L". Windows made it (" + creator + L") and recorded the program that asked as its parent.";
        case OriginKind::Parent: {
            if (madeByOther)
                return L"Made by " + creator + L", which named " + parent +
                       L" as its parent. The recorded parent is not the process that created it.";
            std::wstring s = L"Started by " + parent;
            if (!o.parentCommand.empty()) s += L", which was run as: " + o.parentCommand;
            return s + L".";
        }
        case OriginKind::Service: {
            if (o.name.empty()) return L"Started by the Service Control Manager as a service (which one is not known).";
            if (o.parentName.empty())
                return L"Runs the service " + o.name + L" (started by the Service Control Manager).";
            std::wstring s = L"Started by the Service Control Manager as the service " + o.name;
            if (o.others) s += format(L" (and %u more in the same process)", o.others);
            return s + L".";
        }
        case OriginKind::ScheduledTask: {
            if (o.name.empty())
                return L"Started by the Task Scheduler. No registered task was found that runs this program (it may "
                       L"have been deleted, or belong to another user).";
            std::wstring s = L"Started by the Task Scheduler for the task " + o.name;
            if (o.others) s += format(L" (%u tasks run this program; this is the closest match)", o.others + 1);
            return s + L".";
        }
        case OriginKind::Wmi:
            return L"Started through WMI (Win32_Process.Create), carried out by " + parent +
                   L". The program that asked WMI is not recorded with the process.";
        case OriginKind::PackagedApp:
            return L"Activated as a packaged app (" + o.name +
                   L") by the system's COM launcher, on behalf of whichever program asked for it.";
        case OriginKind::ComServer:
            if (o.name.empty())
                return L"Started by the system's COM launcher as a server for another program, which Windows does not "
                       L"record.";
            return L"Started by the system's COM launcher to host " + o.name +
                   L" for another program, which Windows does not record.";
        case OriginKind::StartupEntry:
            return L"Started at sign-in by the startup entry " + o.name +
                   (o.target.where.empty() ? std::wstring() : L" (" + o.target.where + L")") + L".";
        case OriginKind::Shell:
            return L"Started from the Windows shell (Start menu, taskbar, desktop or a double-click in Explorer).";
        case OriginKind::SignIn:
            return L"Started by Windows itself (" + o.parentName + L") while starting up or signing in.";
        default:
            return r.ppid ? format(L"Its parent (process %u) had exited before this history began, so what started it "
                                   L"is not recorded.",
                                   r.ppid)
                          : std::wstring(L"Windows recorded no parent for it.");
    }
}

namespace hist {

std::wstring cutText(std::wstring text, size_t longest) {
    if (text.size() > longest) {
        text.resize(longest - 1);
        text += L'\u2026';
    }
    std::replace(text.begin(), text.end(), L'\0', L' ');
    return text;
}

void cutTexts(ProcRecord& r) {
    auto cut = [](std::wstring& text, size_t longest) {
        if (text.size() > longest || text.find(L'\0') != std::wstring::npos) text = cutText(std::move(text), longest);
    };
    if (r.path.size() > kPathChars) r.pathGuessed = true;   // (what is left of it names no file)
    cut(r.path, kPathChars);
    cut(r.name, kNameChars);
    cut(r.commandLine, kCommandLineChars);
    cut(r.user, kNameChars);
    cut(r.creatorName, kNameChars);
}

}   // namespace hist
}   // namespace tw
