// Prints what the core modules find out about a file, a process or this computer, for looking at and
// for comparing with other tools. Not a test: it decides nothing, and it changes nothing.
// Built with the tests (-DTW_BUILD_TESTS=ON). What tw.exe can show (modules, handles, environment,
// locks, ports) is not repeated here.
//
//   coreprobe file <file> ...                        version resource, signature, hash, tab-separated
//   coreprobe icon <file> <size> <out.png> [zoom]    its icon, on a dark and on a light ground
//   coreprobe default-icon <size> <out.png> [zoom]   the icon for programs without one
//   coreprobe logo <package> <size> <out.png> [zoom] the logo of a packaged app, by full or family name
//   coreprobe sheet <out.png> <zoom> <item> ...      many of them in one picture; an item is
//                                                    "icon|<file>|<size>", "logo|<package>|<size>" or "default|<size>"
//   coreprobe packages <family>                      full names of the installed packages of a family
//   coreprobe bench <folder> <count>                 how long each question takes, over the programs of a folder
//   coreprobe process <pid>                          protections, priorities, job, token, windows
//   coreprobe waits <tid>                            what a thread is waiting for
//   coreprobe hang                                   does asking for the name of a busy pipe hang on this Windows?
//   coreprobe services | startup | connections       everything there is, tab-separated
//
// Exit code: 0 done, 1 it did not work, 2 the command line was not understood.
#include "core/fileinfo.h"
#include "core/netconn.h"
#include "core/png.h"
#include "core/procdetail.h"
#include "core/services.h"
#include "core/startup.h"

#include <appmodel.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>

using namespace tw;

namespace {

// What other programs wrote goes to the console without its control characters: they would be orders
// to it. (That also keeps a row on one line and a column in its place.)
std::wstring clean(std::wstring s) {
    for (wchar_t& c : s)
        if (c < 0x20 || (c >= 0x7F && c < 0xA0)) c = L' ';
    return s;
}
void row(const std::vector<std::wstring>& columns) {
    std::wstring line;
    for (size_t i = 0; i < columns.size(); ++i)
        line += (i ? L"\t" : L"") + clean(columns[i]);
    wprintf(L"%s\n", line.c_str());
}
std::wstring yesNo(bool v) {
    return v ? L"yes" : L"no";
}

int failed(const std::wstring& why) {
    wprintf(L"%s\n", clean(why).c_str());
    return 1;
}

bool number(const std::wstring& text, u32 lowest, u32 highest, u32& out) {
    if (text.empty() || text.size() > 10 || text.find_first_not_of(L"0123456789") != std::wstring::npos) return false;
    const u64 v = wcstoull(text.c_str(), nullptr, 10);
    if (v < lowest || v > highest) return false;
    out = static_cast<u32>(v);
    return true;
}
constexpr u32 kLargestIcon = 1024, kLargestZoom = 64;

using Arguments = std::vector<std::wstring>;   // without the command itself
constexpr int kNotUnderstood = 2;

// ---------------------------------------------------------------- pictures
// Pictures are put together as opaque 0x00RRGGBB pixels.
struct Picture {
    int w, h;
    std::vector<u32> px;
    Picture(int width, int height, u32 fill) : w(width), h(height), px(static_cast<size_t>(width) * height, fill) {}
};

// Draws an icon enlarged, over a dark ground or a light checkerboard.
void draw(Picture& to, int left, int top, const IconPixels& icon, int zoom, bool dark) {
    for (int y = 0; y < icon.h * zoom && top + y < to.h; ++y)
        for (int x = 0; x < icon.w * zoom && left + x < to.w; ++x) {
            const u8* s = &icon.bgra[(static_cast<size_t>(y / zoom) * icon.w + x / zoom) * 4];
            const u32 ground = dark ? 0x20 : ((x / 8 + y / 8) & 1) ? 0xC8 : 0xFF;
            const auto over = [&](u8 colour) {
                return std::min(255u, colour + ground * (255u - s[3]) / 255u);
            };
            to.px[static_cast<size_t>(top + y) * to.w + left + x] = over(s[2]) << 16 | over(s[1]) << 8 | over(s[0]);
        }
}
int save(const Picture& p, const std::wstring& path) {
    return pngWriteFile(path.c_str(), p.px.data(), p.w, p.h, p.w) ? 0 : failed(L"cannot write " + path);
}

// How the pixels are spread, and a number to tell two pictures apart by.
void describe(const std::wstring& what, const IconPixels& icon) {
    size_t clear = 0, partial = 0, opaque = 0, wrong = 0;
    u64 hash = 14695981039346656037ull;
    for (size_t i = 0; i + 3 < icon.bgra.size(); i += 4) {
        const u8* p = &icon.bgra[i];
        ++(p[3] == 0 ? clear : p[3] == 255 ? opaque : partial);
        wrong += p[0] > p[3] || p[1] > p[3] || p[2] > p[3];
        for (int c = 0; c < 4; ++c)
            hash = (hash ^ p[c]) * 1099511628211ull;
    }
    row({what, format(L"%dx%d", icon.w, icon.h),
         format(L"%zu transparent, %zu partly, %zu opaque, %zu not premultiplied", clear, partial, opaque, wrong),
         format(L"%016llx", hash)});
}

std::vector<std::wstring> packagesOfFamily(const std::wstring& family) {
    UINT32 count = 0, length = 0;
    const UINT32 which = PACKAGE_FILTER_HEAD | PACKAGE_FILTER_DIRECT;
    if (FindPackagesByPackageFamily(family.c_str(), which, &count, nullptr, &length, nullptr, nullptr) !=
            ERROR_INSUFFICIENT_BUFFER ||
        !count)
        return {};
    std::vector<PWSTR> names(count);
    std::vector<wchar_t> buffer(length);
    if (FindPackagesByPackageFamily(family.c_str(), which, &count, names.data(), &length, buffer.data(), nullptr) !=
        ERROR_SUCCESS)
        return {};
    return std::vector<std::wstring>(names.begin(), names.begin() + count);
}
bool logoOf(const std::wstring& name, u32 size, IconPixels& out) {   // of its first application, as its maker drew it
    const auto installed = packagesOfFamily(name);
    PackageLogo logo;
    if (!loadPackageLogo(installed.empty() ? name : installed.front(), std::wstring(), static_cast<int>(size), logo))
        return false;
    out = std::move(logo.image);
    return true;
}

int saveIcon(const std::wstring& what, bool ok, const IconPixels& icon, const std::wstring& path, u32 zoom) {
    if (!ok) return failed(what + L" has none");
    describe(what, icon);
    const int z = static_cast<int>(zoom), pad = 4;
    Picture p(icon.w * z * 2 + pad * 3, icon.h * z + pad * 2, 0x808080);
    draw(p, pad, pad, icon, z, true);
    draw(p, pad * 2 + icon.w * z, pad, icon, z, false);
    return save(p, path);
}

int probeIcon(const Arguments& a) {
    u32 size = 0, zoom = 1;
    if (a.size() < 3 || a.size() > 4 || !number(a[1], 1, kLargestIcon, size) ||
        (a.size() == 4 && !number(a[3], 1, kLargestZoom, zoom)))
        return kNotUnderstood;
    IconPixels icon;
    const bool ok = loadFileIcon(a[0], static_cast<int>(size), icon);
    return saveIcon(a[0], ok, icon, a[2], zoom);
}
int probeLogo(const Arguments& a) {
    u32 size = 0, zoom = 1;
    if (a.size() < 3 || a.size() > 4 || !number(a[1], 1, kLargestIcon, size) ||
        (a.size() == 4 && !number(a[3], 1, kLargestZoom, zoom)))
        return kNotUnderstood;
    IconPixels icon;
    const bool ok = logoOf(a[0], size, icon);
    return saveIcon(a[0], ok, icon, a[2], zoom);
}
int probeDefaultIcon(const Arguments& a) {
    u32 size = 0, zoom = 1;
    if (a.size() < 2 || a.size() > 3 || !number(a[0], 1, kLargestIcon, size) ||
        (a.size() == 3 && !number(a[2], 1, kLargestZoom, zoom)))
        return kNotUnderstood;
    IconPixels icon;
    const bool ok = loadDefaultAppIcon(static_cast<int>(size), icon);
    return saveIcon(L"a program without an icon", ok, icon, a[1], zoom);
}

// One column for each item: above on a dark ground, below on a light one. What is missing is red.
int probeSheet(const Arguments& a) {
    u32 zoom = 1;
    if (a.size() < 3 || a.size() > 200 || !number(a[1], 1, kLargestZoom, zoom)) return kNotUnderstood;
    std::vector<std::pair<bool, IconPixels>> icons;
    u32 largest = 1;
    for (size_t i = 2; i < a.size(); ++i) {
        const auto parts = split(a[i], L'|');
        const bool isDefault = parts.size() == 2 && parts[0] == L"default";
        u32 size = 0;
        if ((!isDefault && (parts.size() != 3 || (parts[0] != L"icon" && parts[0] != L"logo"))) ||
            !number(parts.back(), 1, kLargestIcon, size)) {
            wprintf(L"not an item: %s\n", clean(a[i]).c_str());
            return kNotUnderstood;
        }
        IconPixels icon;
        const bool ok = isDefault             ? loadDefaultAppIcon(static_cast<int>(size), icon)
                        : parts[0] == L"icon" ? loadFileIcon(parts[1], static_cast<int>(size), icon)
                                              : logoOf(parts[1], size, icon);
        if (ok)
            describe(a[i], icon);
        else
            row({a[i], L"none"});
        largest = std::max(largest, size);
        icons.emplace_back(ok, std::move(icon));
    }
    const int z = static_cast<int>(zoom), pad = 6, cell = static_cast<int>(largest) * z + pad;
    if (static_cast<u64>(cell) * icons.size() * cell > (64u << 20)) return failed(L"that picture would be too large");
    Picture p(pad + cell * static_cast<int>(icons.size()), pad + cell * 2, 0x606060);
    for (size_t i = 0; i < icons.size(); ++i) {
        const int x = pad + cell * static_cast<int>(i);
        if (!icons[i].first) {
            for (int y = 0; y < 4 * z; ++y)
                for (int dx = 0; dx < 4 * z; ++dx)
                    p.px[static_cast<size_t>(std::min(pad + y, p.h - 1)) * p.w + std::min(x + dx, p.w - 1)] = 0xFF0000;
            continue;
        }
        draw(p, x, pad, icons[i].second, z, true);
        draw(p, x, pad + cell, icons[i].second, z, false);
    }
    return save(p, a[0]);
}

int probePackages(const Arguments& a) {
    if (a.size() != 1) return kNotUnderstood;
    const auto names = packagesOfFamily(a[0]);
    for (const auto& n : names)
        row({n});
    return names.empty() ? failed(L"no package of this family is installed for this user") : 0;
}

// ---------------------------------------------------------------- files
const wchar_t* stateName(SignState s) {
    switch (s) {
        case SignState::Unknown: return L"unknown";
        case SignState::Valid: return L"valid";
        case SignState::Unsigned: return L"unsigned";
        case SignState::Invalid: return L"invalid";
        case SignState::Error: return L"error";
    }
    return L"?";
}

int probeFile(const Arguments& a) {
    if (a.empty()) return kNotUnderstood;
    row({L"file", L"description", L"company", L"product", L"file version", L"product version", L"original name",
         L"copyright", L"signature", L"signer", L"by catalogue", L"SHA-256"});
    for (const auto& file : a) {
        VersionInfo v;
        readVersionInfo(file, v);
        const SignatureInfo s = verifySignature(file);
        std::wstring hash;
        sha256File(file, hash);
        row({file, v.description, v.company, v.productName, v.fileVersion, v.productVersion, v.originalName,
             v.copyright, stateName(s.state), s.signer, yesNo(s.catalogSigned), hash});
    }
    return 0;
}

int probeBench(const Arguments& a) {
    u32 count = 0;
    if (a.size() != 2 || !number(a[1], 1, 100000, count)) return kNotUnderstood;
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((a[0] + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return failed(a[0] + L": " + errorMessage(GetLastError()));
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            (endsWithI(fd.cFileName, L".exe") || endsWithI(fd.cFileName, L".dll")))
            files.push_back(a[0] + L"\\" + fd.cFileName);
    } while (files.size() < count && FindNextFileW(find, &fd));
    FindClose(find);
    if (files.empty()) return failed(L"there are no programs in " + a[0]);

    struct Question {
        const wchar_t* name;
        void (*ask)(const std::wstring&);
        std::vector<double> ms;
    } questions[] = {
        {L"version resource",
         [](const std::wstring& f) {
             VersionInfo v;
             readVersionInfo(f, v);
         },
         {}},
        {L"signature", [](const std::wstring& f) { verifySignature(f); }, {}},
        {L"signature, again", [](const std::wstring& f) { verifySignature(f); }, {}},
        {L"icon, 16 pixels",
         [](const std::wstring& f) {
             IconPixels p;
             loadFileIcon(f, 16, p);
         },
         {}},
        {L"SHA-256",
         [](const std::wstring& f) {
             std::wstring hex;
             sha256File(f, hex);
         },
         {}},
        {L"default icon",
         [](const std::wstring&) {
             IconPixels p;
             loadDefaultAppIcon(24, p);
         },
         {}},
    };
    for (const auto& file : files)
        for (auto& q : questions) {
            const double t0 = monotonicSeconds();
            q.ask(file);
            q.ms.push_back((monotonicSeconds() - t0) * 1000.0);
        }
    wprintf(L"%zu files\n", files.size());
    row({L"question", L"mean ms", L"median", L"90 %", L"longest"});
    for (auto& q : questions) {
        std::sort(q.ms.begin(), q.ms.end());
        double sum = 0;
        for (const double v : q.ms)
            sum += v;
        row({q.name, format(L"%.2f", sum / static_cast<double>(q.ms.size())), format(L"%.2f", q.ms[q.ms.size() / 2]),
             format(L"%.2f", q.ms[q.ms.size() * 9 / 10]), format(L"%.2f", q.ms.back())});
    }
    return 0;
}

// ---------------------------------------------------------------- processes
int probeProcess(const Arguments& a) {
    u32 pid = 0;
    if (a.size() != 1 || !number(a[0], 1, 0xFFFFFFFF, pid)) return kNotUnderstood;
    const ProcRef target = ProcRef::byNumber(pid);
    ProcessExtra x;
    const InspectResult looked = readProcessExtra(target, x);
    if (!looked.ok()) return failed(looked.message);
    const auto known = [](bool asked, const std::wstring& answer) {
        return asked ? answer : std::wstring(L"(not told)");
    };
    row({L"DEP", known(x.known.dep, yesNo(x.dep) + (x.depPermanent ? L", permanent" : L""))});
    row({L"ASLR", known(x.known.aslr, yesNo(x.aslr) + (x.highEntropyAslr ? L", high entropy" : L""))});
    row({L"control-flow guard", known(x.known.cfg, yesNo(x.cfg))});
    row({L"shadow stacks", known(x.known.cet, yesNo(x.cet))});
    row({L"dynamic code forbidden", known(x.known.dynamicCode, yesNo(x.dynamicCodeProhibited))});
    row({L"win32k calls forbidden", known(x.known.win32k, yesNo(x.win32kDisabled))});
    row({L"job", known(x.known.job, x.isInJob ? L"yes " + x.jobName : std::wstring(L"no"))});
    row({L"debugged", known(x.known.debugged, yesNo(x.beingDebugged))});
    row({L"GDI and USER objects", known(x.known.guiObjects, format(L"%u, %u", x.gdiObjects, x.userObjects))});
    row({L"I/O priority", known(x.known.ioPriority, std::to_wstring(x.ioPriority))});
    row({L"page priority", known(x.known.pagePriority, std::to_wstring(x.pagePriority))});
    row({L"affinity", known(x.known.affinity, format(L"%llX of %llX", x.affinityMask, x.systemAffinityMask))});
    row({L"DPI awareness", x.dpiAwareness});

    TokenInfo t;
    if (const InspectResult r = readToken(target, t); !r.ok()) {
        row({L"token", r.message});
    } else {
        row({L"user", t.user, t.userSid});
        row({L"integrity", t.integrity, t.elevationType,
             known(t.known.elevated, t.elevated ? L"elevated" : L"not elevated"),
             known(t.known.sessionId, format(L"session %u", t.sessionId))});
        for (const auto& g : t.groups)
            row({L"group", g.name, g.sid, g.flags});
        for (const auto& p : t.privileges)
            row({L"privilege", p.name, p.enabled ? L"on" : L"off", p.enabledByDefault ? L"on by default" : L"",
                 p.description});
    }
    std::vector<WindowInfo> windows;
    if (const InspectResult r = enumProcessWindows(target, windows, true); !r.ok()) row({L"windows", r.message});
    for (const auto& w : windows)
        row({w.topLevel ? L"window" : L"child window", format(L"%p", static_cast<void*>(w.hwnd)),
             format(L"thread %u", w.tid), w.visible ? L"visible" : L"hidden", w.hung ? L"HUNG" : L"",
             format(L"%ld,%ld %ldx%ld", w.rect.left, w.rect.top, w.rect.right - w.rect.left,
                    w.rect.bottom - w.rect.top),
             w.className, w.title});
    return 0;
}

int probeWaits(const Arguments& a) {
    ThreadRef thread;
    if (a.size() != 1 || !number(a[0], 1, 0xFFFFFFFF, thread.tid)) return kNotUnderstood;
    std::vector<WaitNode> chain;
    bool deadlock = false;
    const InspectResult r = analyzeWaitChain(thread, chain, deadlock);
    if (!r.ok()) return failed(r.message);
    for (const auto& n : chain)
        row({n.objectType, n.status, n.pid ? format(L"process %u, thread %u", n.pid, n.tid) : std::wstring(),
             n.processName, n.objectName, n.waitTimeMs ? format(L"for %u ms", n.waitTimeMs) : std::wstring()});
    wprintf(deadlock ? L"these wait for each other: a deadlock\n" : L"no deadlock\n");
    return 0;
}

// Whether asking the kernel for the name of a pipe that somebody reads from really blocks here. It is
// why the handle scan asks such questions on a thread of their own.
int probeHang(const Arguments& a) {
    if (!a.empty()) return kNotUnderstood;
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject")));
    const std::wstring name = format(L"\\\\.\\pipe\\TaskWardenTest_%lu_hang", GetCurrentProcessId());
    const Handle server(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX,
                                         PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0,
                                         nullptr));
    const Handle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!query || !server || !client) return failed(L"no pipe: " + errorMessage(GetLastError()));
    std::thread reader([&] {
        char b[16];
        DWORD n = 0;
        ReadFile(server.get(), b, sizeof(b), &n, nullptr);
    });
    Sleep(200);
    std::atomic<bool> answered{false};
    std::thread asking([&] {
        constexpr int kObjectName = 1;
        std::vector<u64> buffer(0x2000);
        ULONG length = 0;
        query(server.get(), kObjectName, buffer.data(), static_cast<ULONG>(buffer.size() * sizeof(u64)), &length);
        answered = true;
    });
    Sleep(1000);
    wprintf(answered ? L"the question was answered at once\n" : L"after one second there is no answer: it hangs\n");
    DWORD written = 0;
    WriteFile(client.get(), "x", 1, &written, nullptr);   // ends the read, and with it what waits for it
    reader.join();
    asking.join();
    return 0;
}

// ---------------------------------------------------------------- lists
int probeServices(const Arguments& a) {
    if (!a.empty()) return kNotUnderstood;
    const ServiceList list = listServices(ServiceKinds::Both, ServiceDetail::Full);
    row({L"name", L"display name", L"state", L"process", L"start", L"type", L"account", L"group", L"path",
         L"description"});
    for (const auto& s : list.items)
        row({s.name, s.displayName, serviceStateName(s.state), std::to_wstring(s.pid),
             serviceStartTypeName(s.startType, s.delayedStart, s.triggerStart), serviceTypeName(s.type), s.account,
             s.group, s.binaryPath, s.description});
    return list.error ? failed(list.message) : 0;
}

const wchar_t* sourceName(StartupItem::Source s) {
    switch (s) {
        case StartupItem::Source::RegistryRun: return L"Run";
        case StartupItem::Source::RegistryRunOnce: return L"RunOnce";
        case StartupItem::Source::StartupFolder: return L"folder";
        case StartupItem::Source::ScheduledTask: return L"task";
        case StartupItem::Source::PackagedApp: return L"packaged app";
    }
    return L"?";
}
int probeStartup(const Arguments& a) {
    if (!a.empty()) return kNotUnderstood;
    row({L"kind", L"name", L"enabled", L"switch", L"for everybody", L"location", L"value or file", L"command",
         L"program"});
    for (const auto& i : enumStartupItems())
        row({sourceName(i.source), i.name, yesNo(i.enabled), yesNo(i.canToggle), yesNo(i.allUsers), i.location,
             i.valueName, i.command, i.imagePath});
    return 0;
}

int probeConnections(const Arguments& a) {
    if (!a.empty()) return kNotUnderstood;
    u32 error = 0;
    row({L"protocol", L"local", L"remote", L"state", L"process", L"made at", L"service", L"key"});
    for (const auto& c : enumConnections(&error)) {
        const std::wstring remote = connRemoteAddress(c);
        row({protoName(c.proto), connLocalAddress(c) + L":" + std::to_wstring(c.localPort),
             remote.empty() ? remote : remote + L":" + std::to_wstring(c.remotePort), tcpStateName(c.state),
             std::to_wstring(c.pid), fmtFileTime(c.createTime), portServiceName(c.localPort, c.isTcp()),
             format(L"%016llx", c.key())});
    }
    return error ? failed(errorMessage(error)) : 0;
}

const struct {
    const wchar_t *name, *arguments;
    int (*run)(const Arguments&);
} kCommands[] = {{L"file", L"<file> ...", probeFile},
                 {L"icon", L"<file> <size> <out.png> [zoom]", probeIcon},
                 {L"default-icon", L"<size> <out.png> [zoom]", probeDefaultIcon},
                 {L"logo", L"<package> <size> <out.png> [zoom]", probeLogo},
                 {L"sheet", L"<out.png> <zoom> <icon|file|size, logo|package|size or default|size> ...", probeSheet},
                 {L"packages", L"<family>", probePackages},
                 {L"bench", L"<folder> <count>", probeBench},
                 {L"process", L"<pid>", probeProcess},
                 {L"waits", L"<tid>", probeWaits},
                 {L"hang", L"", probeHang},
                 {L"services", L"", probeServices},
                 {L"startup", L"", probeStartup},
                 {L"connections", L"", probeConnections}};

}   // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_U8TEXT);
    int code = kNotUnderstood;
    if (argc > 1)
        for (const auto& c : kCommands)
            if (!wcscmp(argv[1], c.name)) code = c.run(Arguments(argv + 2, argv + argc));
    if (code == kNotUnderstood)
        for (const auto& c : kCommands)
            wprintf(L"%s coreprobe %s %s\n", &c == kCommands ? L"usage:" : L"      ", c.name, c.arguments);
    return code;
}
