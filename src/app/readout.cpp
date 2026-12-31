#include "app/readout.h"

#include <cmath>

#include "app/summon_foreground.h"
#include "core/common_paths.h"

namespace app {

using tw::equalsI;
using tw::format;
using tw::TaskbarPlace;
using ui::Align;
using ui::Canvas;
using ui::Font;
using ui::Rect;
using ui::Theme;
using ui::VAlign;

namespace {

const GaugeDef kDefs[(int)Gauge::Count] = {
    {L"cpu", L"CPU", L"CPU usage", L"100%"},
    {L"ram", L"RAM", L"Memory in use", L"100%"},
    {L"up", L"\u2191", L"Network: sending", L"999.9 Mbps"},
    {L"down", L"\u2193", L"Network: receiving", L"999.9 Mbps"},
    {L"gpu", L"GPU", L"GPU usage", L"100%"},
    {L"vram", L"VRAM", L"GPU memory in use", L"99.9 GB"},
    {L"load", L"Load", L"CPU load  (one-minute average)", L"999.9"},
    {L"clock", L"Clock", L"CPU frequency", L"9.99 GHz"},
    {L"temp", L"Temp", L"GPU temperature", L"100 \u00B0C"},
    {L"ping", L"Ping", L"Ping", L"9999 ms"},
    {L"link", L"Net", L"Connectivity", L""},
    {L"disk", L"Disk", L"Disk activity  (busiest disk)", L"100%"},
    {L"space", L"Space", L"Disk space used", L"100%"},
    {L"battery", L"Batt", L"Battery", L"100%"},
};
const wchar_t kWidestByteRate[] = L"999.9 MB/s";

constexpr u32 bit(Gauge g) {
    return 1u << (int)g;
}
constexpr u32 kDefaultTaskbarItems = bit(Gauge::CpuUsage) | bit(Gauge::Ram) | bit(Gauge::NetUp) | bit(Gauge::NetDown);
constexpr u32 kDefaultOverlayItems =
    bit(Gauge::CpuUsage) | bit(Gauge::Ram) | bit(Gauge::GpuUsage) | bit(Gauge::GpuMemory) | bit(Gauge::GpuTemp);
const wchar_t* const kHotkeyChoices[] = {L"Ctrl+Shift+F10", L"Ctrl+Shift+F11", L"Ctrl+Alt+F10", L"Ctrl+Alt+Shift+O"};
const wchar_t* const kCornerNames[] = {L"Top left", L"Top right", L"Bottom left", L"Bottom right"};
constexpr int kProbeSlot = 1;   // on the probe's lane: only the latest question matters
constexpr u32 kPingEverySeconds = 5;
constexpr size_t kLongestHost = 253;
// What the two windows are called. Shown nowhere, but another copy finds them by it (and so do tests).
constexpr wchar_t kBarTitle[] = L"Task Warden taskbar readout", kOverlayTitle[] = L"Task Warden overlay";
constexpr wchar_t kOtherCopy[] = L"another copy of Task Warden shows its own";

// How often the end of the taskbar's buttons is read again (seconds).
constexpr double kAskAgainAfter = 0.7;         // at the soonest, while windows come and go
constexpr double kAskAnywayAfter = 20.0;       // although nothing has changed that we would know of
constexpr double kLookForWindowsAfter = 1.5;   // without a sample, which does the same
constexpr double kAnswerTooOld = 30.0;         // no answer for this long: what was known before is not to be relied on
// Room (DIPs) beside the readout for one more button, which a program that has just been started is
// about to get.
constexpr float kRoomForAButton = 56;

bool has(u32 mask, Gauge g) {
    return (mask & bit(g)) != 0;
}

// A key by its name: A-Z, 0-9, F1-F24 and a few others. 0: not one of them.
UINT keyNamed(const std::wstring& name) {
    if (name.size() == 1) {
        const wchar_t ch = name[0] >= L'a' && name[0] <= L'z' ? (wchar_t)(name[0] - 32) : name[0];
        // (these are their own key codes)
        return (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') ? (UINT)ch : 0;
    }
    if ((name[0] == L'F' || name[0] == L'f') && name.size() <= 3 &&
        std::all_of(name.begin() + 1, name.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) {
        const int n = _wtoi(name.c_str() + 1);
        return n >= 1 && n <= 24 ? (UINT)(VK_F1 + n - 1) : 0;
    }
    static const std::pair<const wchar_t*, UINT> kNamed[] = {{L"Pause", VK_PAUSE},  {L"Insert", VK_INSERT},
                                                             {L"Home", VK_HOME},    {L"End", VK_END},
                                                             {L"PageUp", VK_PRIOR}, {L"PageDown", VK_NEXT}};
    for (auto& [text, vk] : kNamed)
        if (equalsI(name, text)) return vk;
    return 0;
}

struct KeyCombination {
    UINT modifiers = 0, key = 0;
};
// "Ctrl+Shift+F10". Nothing: not a combination that can be registered.
std::optional<KeyCombination> parseHotkey(const std::wstring& text) {
    KeyCombination k;
    for (const std::wstring& raw : tw::split(text, L'+', false)) {
        const std::wstring part = tw::trim(raw);
        if (part.empty()) return std::nullopt;
        if (equalsI(part, L"Ctrl") || equalsI(part, L"Control"))
            k.modifiers |= MOD_CONTROL;
        else if (equalsI(part, L"Alt"))
            k.modifiers |= MOD_ALT;
        else if (equalsI(part, L"Shift"))
            k.modifiers |= MOD_SHIFT;
        else if (equalsI(part, L"Win"))
            k.modifiers |= MOD_WIN;
        else if (const UINT vk = keyNamed(part); vk && !k.key)
            k.key = vk;
        else
            return std::nullopt;   // no key we know, or a second one
    }
    // A bare key (or one with only Shift) would be taken away from every other program.
    if (!k.key || !(k.modifiers & (MOD_CONTROL | MOD_ALT | MOD_WIN))) return std::nullopt;
    return k;
}

// Light inks at full brightness (a strip's Ink look turns brightness into opacity).
ui::Color inkFor(const Theme& t, Severity s) {
    return s == Severity::Critical ? ui::Color{1.f, 0.45f, 0.40f, 1.f}
           : s == Severity::High   ? ui::Color{1.f, 0.78f, 0.30f, 1.f}
                                   : t.text;
}

// The colour of a mark of Gauge::Link: from green over yellow to orange as the answer took longer, red for
// none. At full brightness, as an Ink picture needs it.
ui::Color markColor(const LinkMark& m) {
    if (!m.answered) return ui::Color{1.f, 0.36f, 0.32f, 1.f};
    constexpr ui::Color kQuick{0.30f, 1.f, 0.42f, 1.f}, kMiddling{1.f, 0.90f, 0.25f, 1.f},
        kSlow{1.f, 0.58f, 0.20f, 1.f};
    constexpr float kTurn = 0.4f;   // of the way from quick to very slow: where it is yellow
    const bool early = m.slowness < kTurn;
    const ui::Color &a = early ? kQuick : kMiddling, &b = early ? kMiddling : kSlow;
    const float t = early ? m.slowness / kTurn : (m.slowness - kTurn) / (1 - kTurn);
    const float r = a.r + (b.r - a.r) * t, g = a.g + (b.g - a.g) * t, bl = a.b + (b.b - a.b) * t;
    const float top = std::max({r, g, bl});
    return ui::Color{r / top, g / top, bl / top, 1.f};
}

// The marks of Gauge::Link at the right of `box`, the newest last. One that was answered is as high as
// `height`, one that was not is short: told apart without its colour, too. Where there is no mark yet, a dot.
// They stand on whole pixels.
void drawMarks(Canvas& c, const Rect& box, const std::vector<LinkMark>& marks, float height) {
    const float scale = c.scale();
    const float width = std::max(2.f, std::round(kLinkMarkWidth * scale)),
                gap = std::max(1.f, std::round(kLinkMarkGap * scale));
    const float high = std::max(3.f, std::round(height * scale)),
                low = std::max(2.f, std::round(height * scale * 0.4f));
    const float bottom = std::round((box.y + (box.h + height) / 2) * scale);
    float right = std::round((box.x + box.w) * scale);
    const ui::Color none{0.36f, 0.36f, 0.36f, 1.f};
    for (size_t i = 0; i < kLinkMarks; ++i, right -= width + gap) {
        const bool there = i < marks.size();
        const LinkMark mark = there ? marks[marks.size() - 1 - i] : LinkMark{};
        const float h = !there ? std::max(1.f, std::round(scale)) : mark.answered ? high : low;
        c.fill(Rect{(right - width) / scale, (bottom - h) / scale, width / scale, h / scale},
               there ? markColor(mark) : none);
    }
}

// Which windows have a button on the taskbar, folded into a number that does not depend on their
// order (which changes with every click). Another window of the same program counts, too.
u64 stampOfTaskbarWindows() {
    u64 stamp = 0;
    EnumWindows(
        [](HWND w, LPARAM out) -> BOOL {
            if (!IsWindowVisible(w)) return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
            if (!(ex & WS_EX_APPWINDOW) && ((ex & WS_EX_TOOLWINDOW) || GetWindow(w, GW_OWNER))) return TRUE;
            u64 h = (u64)(ULONG_PTR)w * 0x9E3779B97F4A7C15ull;
            h ^= h >> 32;
            *reinterpret_cast<u64*>(out) += h * 0xD6E8FEB86659FD93ull;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&stamp));
    return stamp;
}

bool samePlace(const TaskbarPlace& a, const TaskbarPlace& b) {
    return a.found == b.found && a.bar == b.bar && a.horizontal == b.horizontal && a.onScreen == b.onScreen &&
           a.dpi == b.dpi && EqualRect(&a.barRect, &b.barRect) && a.trayRect.left == b.trayRect.left;
}

// Does another copy of this program - one that came up beside this one, see app/instance.h - show a
// window of this name already? Both would be in the same place, and neither could be read. Of two
// that show theirs at the same moment, the one with the lower process id goes on doing so.
bool shownByAnotherCopy(const wchar_t* title, bool shownByUs) {
    constexpr int kMost = 16;   // windows of that name that are looked at
    const DWORD self = GetCurrentProcessId();
    HWND w = nullptr;
    for (int i = 0; i < kMost; ++i) {
        w = FindWindowExW(nullptr, w, nullptr, title);
        if (!w) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid && pid != self && IsWindowVisible(w) && (!shownByUs || pid < self)) return true;
    }
    return false;
}

int pixels(float dips, float scale) {
    return (int)std::lround(dips * scale);
}

// The taskbar readout's layout, in DIPs.
constexpr float kBarPad = 6, kBarGap = 14, kBarLabelGap = 5, kBarMarkHeight = 11;

// What stands beside a reading: the gauge's label, unless the reading names something itself (a drive).
const wchar_t* labelOf(const std::pair<Gauge, GaugeReading>& cell) {
    return cell.second.label.empty() ? gaugeDef(cell.first).label : cell.second.label.c_str();
}

}   // namespace

const GaugeDef& gaugeDef(Gauge g) {
    return kDefs[(int)g < (int)Gauge::Count ? (int)g : 0];
}

u32 gaugesFromText(std::wstring_view list, u32 fallback) {
    u32 mask = 0;
    bool any = false;
    for (const std::wstring& raw : tw::split(list, L',')) {
        const std::wstring key = tw::trim(raw);
        if (key.empty()) continue;
        any = true;
        for (int i = 0; i < (int)Gauge::Count; ++i)
            if (equalsI(key, kDefs[i].key)) mask |= 1u << i;
    }
    return any ? mask : fallback;   // (an empty setting is "not set"; "none" is a list that names nothing)
}

std::wstring gaugesToText(u32 mask) {
    std::wstring s;
    for (int i = 0; i < (int)Gauge::Count; ++i)
        if ((mask >> i) & 1u) s += (s.empty() ? L"" : L",") + std::wstring(kDefs[i].key);
    return s.empty() ? L"none" : s;
}

bool plausibleHost(const std::wstring& host) {
    return !host.empty() && host.size() <= kLongestHost && std::all_of(host.begin(), host.end(), [](wchar_t ch) {
        return iswalnum(ch) || ch == L'.' || ch == L'-' || ch == L':' || ch == L'_';
    });
}

// ================================================================ gauges
void Gauges::update(const tw::Snapshot& snap) {
    sys_ = snap.sys;
    loadAverage_ = snap.totals.loadAverage;
    have_ = true;
    front_ = FrontProgram{};
    if (const tw::ProcRow* p = frontPid_ ? snap.find(frontPid_) : nullptr; p && p->id) {
        front_.name = p->id->name;
        front_.cpu = p->cpu;
        front_.gpu = p->gpu;
        front_.memory = p->privateWs;
    }
}

void Gauges::setPing(const std::wstring& host) {
    if (host == pinging_) return;
    pinging_ = host;
    if (host.empty()) pinger_.stop();
    // (no thread to be had: tried again the next time)
    else if (!pinger_.start(host, kPingEverySeconds))
        pinging_.clear();
}

GaugeReading Gauges::read(Gauge g) const {
    GaugeReading r;
    if (!have_) {
        r.text = L"\u2013";
        return r;
    }
    const auto none = [&] {
        r.available = false;
        return r;
    };
    const auto percent = [&](float v, const Limits& limits) {
        r.text = format(L"%.0f%%", v);
        r.level = severityOf(v, limits);
        return r;
    };
    switch (g) {
        case Gauge::CpuUsage: return percent(sys_.cpu.usage, limits::kCpuPct);
        case Gauge::Ram: return percent(sys_.mem.usedPct, limits::kMemoryPct);
        case Gauge::NetUp:
        case Gauge::NetDown: {
            double bytes = 0;
            for (const tw::NetStats& n : sys_.nets)
                bytes += g == Gauge::NetUp ? n.sendBps : n.recvBps;
            r.text = bytesPerSecond_ ? tw::fmtRate(bytes) : tw::fmtBitRate(bytes * 8);
            return r;
        }
        case Gauge::GpuUsage: {
            if (sys_.gpus.empty()) return none();
            float busiest = 0;
            for (const tw::GpuStats& gpu : sys_.gpus)
                busiest = std::max(busiest, gpu.usage);
            return percent(busiest, limits::kGpuPct);
        }
        case Gauge::GpuMemory: {
            const tw::GpuStats* biggest = nullptr;   // the adapter with the most memory of its own: the one games use
            for (const tw::GpuStats& gpu : sys_.gpus)
                if (gpu.dedicatedTotal && (!biggest || gpu.dedicatedTotal > biggest->dedicatedTotal)) biggest = &gpu;
            if (!biggest) return none();
            r.text = tw::fmtNumber((double)biggest->dedicatedUsed / 1073741824.0, 1) + L" GB";
            r.level = severityOf((float)(100.0 * (double)biggest->dedicatedUsed / (double)biggest->dedicatedTotal),
                                 limits::kGpuMemoryPct);
            return r;
        }
        case Gauge::CpuLoad:
            r.text = tw::fmtNumber(loadAverage_, 1);
            r.level = severityOf(loadAverage_ / (float)std::max<size_t>(1, sys_.cpu.coreUsage.size()),
                                 limits::kLoadPerProcessor);
            return r;
        case Gauge::CpuClock:
            if (sys_.cpu.currentMHz <= 0) return none();
            r.text = tw::fmtNumber(sys_.cpu.currentMHz / 1000.0, 2) + L" GHz";
            return r;
        case Gauge::GpuTemp: {
            float hottest = -1;
            for (const tw::GpuStats& gpu : sys_.gpus)
                hottest = std::max(hottest, gpu.temperatureC);
            if (hottest < 0) return none();
            r.text = format(L"%.0f \u00B0C", hottest);
            r.level = severityOf(hottest, limits::kGpuCelsius);
            return r;
        }
        case Gauge::Ping:
            switch (pinger_.state()) {
                case tw::Pinger::State::Ok:
                    r.text = format(L"%u ms", pinger_.milliseconds());
                    r.level = severityOf((float)pinger_.milliseconds(), limits::kPingMs);
                    break;
                case tw::Pinger::State::NoAnswer:
                    r.text = L"lost";
                    r.level = Severity::Critical;
                    break;
                case tw::Pinger::State::NoAddress:
                    r.text = L"no host";
                    r.level = Severity::Critical;
                    break;
                case tw::Pinger::State::Unavailable: return none();
                default: r.text = L"\u2026"; break;
            }
            return r;
        case Gauge::Link: {
            if (pinger_.state() == tw::Pinger::State::Unavailable) return none();
            const tw::Pinger::History past = pinger_.history();
            for (size_t i = past.count > kLinkMarks ? past.count - kLinkMarks : 0; i < past.count; ++i) {
                const tw::Pinger::Echo& echo = past.echoes[i];
                r.marks.push_back({echo.answered, std::min(1.f, (float)echo.ms / limits::kPingMs.critical)});
            }
            // (In words as well, for whoever is told the figures and does not see them.)
            const bool lost = !r.marks.empty() && !r.marks.back().answered;
            r.text = r.marks.empty() ? L"\u2026" : lost ? L"lost" : L"ok";
            if (lost) r.level = Severity::Critical;
            return r;
        }
        case Gauge::DiskSpace: {
            // The drive Windows is on: the one that matters when it fills up.
            const std::wstring& windows = tw::windowsDir();
            const wchar_t drive = windows.empty() ? L'C' : (wchar_t)towupper(windows[0]);
            for (const tw::DiskStats& d : sys_.disks)
                for (const tw::VolumeInfo& v : d.volumes) {
                    if (v.letter.empty() || towupper(v.letter[0]) != drive || !v.total) continue;
                    r.label = v.letter;
                    return percent((float)(100.0 - 100.0 * (double)v.free / (double)v.total), limits::kVolumeUsedPct);
                }
            return none();
        }
        case Gauge::Disk: {
            if (sys_.disks.empty()) return none();
            float busiest = 0;
            for (const tw::DiskStats& d : sys_.disks)
                busiest = std::max(busiest, d.activePct);
            return percent(busiest, limits::kDiskActivePct);
        }
        case Gauge::Battery:
            if (!sys_.battery.present) return none();
            r.text = sys_.battery.percent < 0 ? std::wstring(L"?") : format(L"%d%%", sys_.battery.percent);
            if (sys_.battery.charging) r.text += L"+";
            if (!sys_.battery.onAc && sys_.battery.percent >= 0)
                r.level = severityBelow((float)sys_.battery.percent, limits::kBatteryPct);
            return r;
        default: return none();
    }
}

// ================================================================ options
void ReadoutOptions::load(const SettingsStore& s) {
    taskbar = s.get(setting::readoutShow);
    taskbarItems = gaugesFromText(s.get(setting::readoutItems), kDefaultTaskbarItems);
    overlay = s.get(setting::overlayEnabled);
    overlayItems = gaugesFromText(s.get(setting::overlayItems), kDefaultOverlayItems);
    overlayCorner = (Corner)s.get(setting::overlayCorner);
    overlayHotkey = s.get(setting::overlayHotkey);
    if (!parseHotkey(overlayHotkey)) overlayHotkey = setting::overlayHotkey.def;
    pingHost = tw::trim(s.get(setting::pingHost));
    if (!plausibleHost(pingHost)) pingHost = setting::pingHost.def;
    bytesPerSecond = s.get(setting::bytesPerSecond);
}

void ReadoutOptions::store(SettingsStore& s) const {
    s.set(setting::readoutShow, taskbar);
    s.set(setting::readoutItems, gaugesToText(taskbarItems));
    s.set(setting::overlayEnabled, overlay);
    s.set(setting::overlayItems, gaugesToText(overlayItems));
    s.set(setting::overlayCorner, (int)overlayCorner);
    s.set(setting::overlayHotkey, overlayHotkey);
    s.set(setting::pingHost, pingHost);
    s.set(setting::bytesPerSecond, bytesPerSecond);
}

// ================================================================ the two windows
Readouts::Readouts(ui::RenderContext& graphics, HWND mainWindow, bool allowed, SettingsStore& store)
    : main_(mainWindow), allowed_(allowed), store_(store), bar_(graphics), overlay_(graphics) {
    opt.load(store_);
}

Readouts::~Readouts() {
    *alive_ = false;
    if (!hotkey_.empty()) UnregisterHotKey(main_, kHotkeyId);
    gauges_.setPing({});
}

void Readouts::setOptions(const ReadoutOptions& next) {
    opt = next;
    applyOptions();
}

void Readouts::applyOptions() {
    opt.store(store_);
    sync();
}

// Each part compares what is wanted with what there is, and does nothing when they agree.
void Readouts::sync() {
    started_ = true;
    gauges_.setBytesPerSecond(opt.bytesPerSecond);
    syncPing();
    syncWindows();
    syncHotkey();
    placeTaskbar();
    placeOverlay();
}

void Readouts::syncPing() {
    constexpr u32 kPinged = bit(Gauge::Ping) | bit(Gauge::Link);
    const bool shown =
        (barWanted() && (opt.taskbarItems & kPinged)) || (overlayWanted() && (opt.overlayItems & kPinged));
    gauges_.setPing(shown ? opt.pingHost : std::wstring());
}

void Readouts::syncWindows() {
    if (!barWanted())
        bar_.destroy();
    else if (!bar_.hwnd()) {
        ui::StripWindow::Params p;
        p.look = ui::StripWindow::Look::Ink;
        p.title = kBarTitle;
        bar_.create(p);
        bar_.onClick = [this](bool rightButton, POINT screen) {
            if (rightButton)
                showReadoutMenu(screen);
            else if (onOpen)
                onOpen();
        };
    }
    if (!overlayWanted())
        overlay_.destroy();
    else if (!overlay_.hwnd()) {
        ui::StripWindow::Params p;
        p.look = ui::StripWindow::Look::Panel;
        p.clickThrough = true;   // a game's clicks stay the game's
        p.opacity = 205;
        p.title = kOverlayTitle;
        overlay_.create(p);
    }
}

void Readouts::syncHotkey() {
    const std::wstring wanted = overlayWanted() ? opt.overlayHotkey : std::wstring();
    if (wanted == hotkey_) return;
    if (!hotkey_.empty()) UnregisterHotKey(main_, kHotkeyId);
    hotkey_.clear();
    if (wanted.empty()) {
        hotkeyRefused_.clear();   // (switched on again, it is worth another try)
        return;
    }
    if (wanted == hotkeyRefused_) return;
    const std::optional<KeyCombination> k = parseHotkey(wanted);
    if (k && RegisterHotKey(main_, kHotkeyId, k->modifiers | MOD_NOREPEAT, k->key)) {
        hotkey_ = wanted;
        hotkeyRefused_.clear();
        return;
    }
    hotkeyRefused_ = wanted;
    if (onMessage)
        onMessage(L"The overlay's hotkey " + wanted +
                      L" is already taken by another program. Choose another under Settings.",
                  true);
}

bool Readouts::onHotkey(int id) {
    if (id != kHotkeyId) return false;
    opt.overlayShown = !opt.overlayShown;
    placeOverlay();
    return true;
}

void Readouts::onSnapshot(const tw::Snapshot& snap) {
    if (!started_) sync();
    if (!barWanted() && !overlayWanted()) return;
    if (barWanted()) lookForWindows();
    gauges_.update(snap);
    placeTaskbar();
    placeOverlay();
}

void Readouts::onTick() {
    if (!started_) sync();
    tickTaskbar();
    if (!overlayWanted() || !overlay_.hwnd()) return;
    // Between samples only what cannot wait: appear and disappear with the full-screen program, and
    // stay in front of it.
    const std::optional<FullScreen> over = opt.overlayShown ? fullScreenProgram() : std::nullopt;
    if (over.has_value() != overlay_.visible() || (over && over->window != overlayOver_))
        placeOverlay();
    else if (over)
        overlay_.keepInFrontOf(over->window);
}

void Readouts::onColoursChanged() {
    askAgain_ = true;
    if (started_ && barWanted()) placeTaskbar();   // (which asks, and comes again with the answer)
}

// ================================================================ the taskbar readout
void Readouts::lookForWindows() {
    windowsStamp_ = stampOfTaskbarWindows();   // when that changes, the taskbar's buttons have
    windowsSeenAt_ = tw::monotonicSeconds();
}

// Between samples: follow the taskbar at once when it hides, moves or is pushed back by a
// full-screen program, and step in front of it again after it has been clicked.
void Readouts::tickTaskbar() {
    if (!barWanted() || !bar_.hwnd()) return;
    const TaskbarPlace place = tw::locateTaskbar();
    if (!samePlace(place, place_)) return placeTaskbar();
    // At a slow update speed, or while updates are paused, a new window must not have to wait for a
    // sample until the readout gets off its button.
    if (tw::monotonicSeconds() - windowsSeenAt_ > kLookForWindowsAfter) {
        lookForWindows();
        if (windowsStamp_ != askedStamp_ && !buttons_->pending) return placeTaskbar();
    }
    if (barSettled_) return;
    const bool usable = !IsRectEmpty(&barWanted_) && !tw::taskbarCoveredAt(place.bar, barWanted_, bar_.hwnd());
    if (usable != bar_.visible())
        placeTaskbar();
    else if (usable)
        bar_.keepInFrontOf(place.bar);
}

void Readouts::hideBar(const wchar_t* why, bool settled) {
    bar_.hide();
    barWhyHidden_ = why;
    barColumns_ = 0;
    barSettled_ = settled;
}

void Readouts::askButtons(const TaskbarPlace& place) {
    const double now = tw::monotonicSeconds(), age = now - buttonsAskedAt_;
    if (buttons_->pending) {
        if (age > kAnswerTooOld) buttons_->known = false;   // Explorer does not answer
        return;
    }
    const bool changed = windowsStamp_ != askedStamp_ || !EqualRect(&place.barRect, &askedBar_);
    if (!askAgain_ && age < (changed ? kAskAgainAfter : kAskAnywayAfter)) return;
    askAgain_ = false;
    buttons_->pending = true;
    buttonsAskedAt_ = now;
    askedStamp_ = windowsStamp_;
    askedBar_ = place.barRect;
    // UI Automation calls into Explorer, which answers when it likes, and the colour is in the
    // registry: never on this thread.
    probe_.postLatest(
        kProbeSlot,
        [buttons = buttons_, bar = place.bar, trayLeft = place.trayRect.left] {
            buttons->light = tw::taskbarIsLight(bar);
            LONG end = 0;
            const bool known = tw::taskbarButtonsEnd(bar, trayLeft, end);
            buttons->end = end;
            buttons->known = known;
        },
        // (Runs whatever becomes of the question, so that the next one can always be asked.)
        [buttons = buttons_, alive = std::weak_ptr<bool>(alive_), this](Lane::Outcome outcome) {
            if (outcome != Lane::Outcome::Done) buttons->known = false;
            buttons->pending = false;
            ui::Window::postMain([alive, this] {
                if (const auto live = alive.lock(); live && *live) placeTaskbar();
            });
        });
}

std::vector<Readouts::Cell> Readouts::cells(u32 items) const {
    std::vector<Cell> out;
    for (int i = 0; i < (int)Gauge::Count; ++i) {
        if (!has(items, (Gauge)i)) continue;
        GaugeReading r = gauges_.read((Gauge)i);
        if (r.available) out.emplace_back((Gauge)i, std::move(r));
    }
    return out;
}

// Columns of `rows` cells; each as wide as its widest label plus its widest possible value.
std::vector<Readouts::Column> Readouts::measureColumns(const std::vector<Cell>& shown, int rows, float scale) {
    Canvas& measure = bar_.measure(scale);
    std::vector<Column> columns((shown.size() + (size_t)rows - 1) / (size_t)rows);
    for (size_t i = 0; i < shown.size(); ++i) {
        const GaugeDef& def = gaugeDef(shown[i].first);
        const bool rate = shown[i].first == Gauge::NetUp || shown[i].first == Gauge::NetDown;
        Column& c = columns[i / (size_t)rows];
        c.label = std::max(c.label, measure.textWidth(labelOf(shown[i]), Font::Small));
        c.value = std::max(
            c.value, shown[i].first == Gauge::Link
                         ? kLinkWidth
                         : measure.textWidth(rate && opt.bytesPerSecond ? kWidestByteRate : def.widest, Font::Body));
    }
    return columns;
}

void Readouts::drawBar(Canvas& c, const std::vector<Cell>& shown, const std::vector<Column>& columns, size_t count,
                       int rows, float rowHeight) const {
    const Theme& t = c.theme();
    float left = kBarPad;
    for (size_t col = 0; col < count; ++col) {
        const Column& w = columns[col];
        for (int row = 0; row < rows; ++row) {
            const size_t index = col * (size_t)rows + (size_t)row;
            if (index >= shown.size()) break;
            const auto& [gauge, reading] = shown[index];
            const float top = rowHeight * (float)row;
            c.text(labelOf(shown[index]), Rect{left, top, w.label, rowHeight}, t.text2, Font::Small, Align::Left,
                   VAlign::Center, false);
            const Rect value{left + w.label + kBarLabelGap, top, w.value, rowHeight};
            if (gauge == Gauge::Link)
                drawMarks(c, value, reading.marks, std::min(kBarMarkHeight, rowHeight - 4));
            else
                c.text(reading.text, value, inkFor(t, reading.level), Font::Body, Align::Right, VAlign::Center, false);
        }
        left += w.label + kBarLabelGap + w.value + kBarGap;
    }
}

void Readouts::placeTaskbar() {
    if (!barWanted() || !bar_.hwnd()) return hideBar(L"off", true);
    const TaskbarPlace place = place_ = tw::locateTaskbar();
    if (!place.found) return hideBar(L"no taskbar", true);
    if (!place.horizontal) return hideBar(L"the taskbar is vertical", true);
    if (!place.onScreen) return hideBar(L"the taskbar is hidden", true);
    const LONG barWidth = place.barRect.right - place.barRect.left,
               barHeight = place.barRect.bottom - place.barRect.top;
    // (a right-to-left taskbar)
    if (place.trayRect.left - place.barRect.left < barWidth / 2)
        return hideBar(L"the notification area is on the left", true);
    const bool windowsChanged = windowsStamp_ != askedStamp_;
    askButtons(place);

    const float scale = (float)place.dpi / 96.f;
    const int rows = barHeight >= pixels(40, scale) ? 2 : 1;
    const std::vector<Cell> shown = cells(opt.taskbarItems);
    if (shown.empty()) return hideBar(L"nothing to show", true);
    const std::vector<Column> columns = measureColumns(shown, rows, scale);
    const auto widthOf = [&](size_t count) {
        float w = 2 * kBarPad;
        for (size_t i = 0; i < count; ++i)
            w += columns[i].label + kBarLabelGap + columns[i].value + (i ? kBarGap : 0);
        return pixels(w, scale);
    };

    // Never over a taskbar button: between where the buttons end and the notification area. Where
    // they end has to be known for that; there is no safe guess.
    const LONG rightEdge = place.trayRect.left - pixels(6, scale);
    std::optional<LONG> beside;
    if (buttons_->known) beside = rightEdge - (buttons_->end + pixels(8, scale));
    if (roomFor) beside = roomFor(beside);
    if (!beside) return hideBar(L"it is not known where the taskbar's buttons end", true);
    const LONG room = *beside;
    size_t count = columns.size();
    while (count > 0 && widthOf(count) > room)
        --count;
    barFree_ = room;
    if (count == 0) return hideBar(L"no room beside the taskbar's buttons", true);
    const int width = widthOf(count);
    // A program has just opened or closed a window and the new end of the buttons is not in yet:
    // unless there is room to spare for another button, step aside until it is.
    if (windowsChanged && buttons_->pending && room - width < pixels(kRoomForAButton, scale))
        return hideBar(L"waiting for the taskbar's new layout", true);

    const int height = std::max(1, (int)barHeight - 2 * pixels(2, scale));
    const int x = (int)rightEdge - width, y = (int)place.barRect.top + ((int)barHeight - height) / 2;
    // Only where the taskbar itself can be seen: under a program that fills the screen it cannot,
    // and a readout shown there would float over that program.
    barWanted_ = RECT{x, y, x + width, y + height};
    if (tw::taskbarCoveredAt(place.bar, barWanted_, bar_.hwnd()))
        return hideBar(L"a full-screen program has the screen", false);
    if (shownByAnotherCopy(kBarTitle, bar_.visible())) return hideBar(kOtherCopy, true);
    const float rowHeight = (float)height / scale / (float)rows;
    if (!bar_.show(x, y, width, height, scale, buttons_->light,
                   [&](Canvas& c) { drawBar(c, shown, columns, count, rows, rowHeight); }))
        return hideBar(L"Windows could not show the window", true);
    barWhyHidden_.clear();
    barColumns_ = (int)count;
    barSettled_ = false;
    bar_.keepInFrontOf(place.bar);
}

// ================================================================ the overlay
// The program in front, if it is in full screen (and it is not a part of Windows, or this program).
std::optional<Readouts::FullScreen> Readouts::fullScreenProgram() {
    FullScreen f;
    f.window = GetForegroundWindow();
    if (!f.window || !GetWindowThreadProcessId(f.window, &f.pid) || f.pid == GetCurrentProcessId()) return std::nullopt;
    if (isShellSurface(f.window) || !fillsItsScreen(f.window)) return std::nullopt;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(f.window, MONITOR_DEFAULTTONEAREST), &mi)) return std::nullopt;
    f.screen = mi.rcMonitor;
    return f;
}

// The scale of the screen the overlay is shown on. A window takes on the scale of the screen it is
// moved to, so it is asked for its own - after it has been moved there, once: moved for every sample,
// a visible overlay would jump to that place and back.
float Readouts::overlayScale(const FullScreen& over) {
    const HMONITOR there = MonitorFromWindow(over.window, MONITOR_DEFAULTTONEAREST);
    if (MonitorFromWindow(overlay_.hwnd(), MONITOR_DEFAULTTONULL) != there) {
        overlay_.hide();
        SetWindowPos(overlay_.hwnd(), nullptr, over.screen.left, over.screen.top, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    }
    const UINT dpi = GetDpiForWindow(overlay_.hwnd());
    return (float)(dpi ? dpi : 96) / 96.f;
}

void Readouts::hideOverlay(const wchar_t* why) {
    overlay_.hide();
    overlayWhyHidden_ = why;
}

void Readouts::placeOverlay() {
    if (!overlayWanted() || !overlay_.hwnd()) return hideOverlay(L"off");
    if (!opt.overlayShown) return hideOverlay(L"switched off with the hotkey");
    const std::optional<FullScreen> over = fullScreenProgram();
    if (!over) return hideOverlay(L"no full-screen program in front");
    if (shownByAnotherCopy(kOverlayTitle, overlay_.visible())) return hideOverlay(kOtherCopy);
    overlayOver_ = over->window;
    gauges_.setFront(over->pid);

    const Gauges::FrontProgram& front = gauges_.front();
    const bool head = !front.name.empty();   // two lines above the others: the program in front, over its own figures
    const std::wstring headText =
        head ? format(L"CPU %.0f%%   GPU %.0f%%   %s", front.cpu, front.gpu, tw::fmtBytes(front.memory).c_str())
             : std::wstring();
    const std::vector<Cell> lines = cells(opt.overlayItems);
    if (lines.empty() && !head) return hideOverlay(L"nothing to show");

    constexpr float kPad = 10, kLine = 19, kLabelGap = 14, kMargin = 14;
    const float scale = overlayScale(*over);
    Canvas& measure = overlay_.measure(scale);
    float labelWidth = 0, valueWidth = 0, headWidth = 0;
    for (const Cell& line : lines) {
        labelWidth = std::max(labelWidth, measure.textWidth(labelOf(line), Font::Body));
        valueWidth = std::max(
            valueWidth, line.first == Gauge::Link ? kLinkWidth : measure.textWidth(line.second.text, Font::BodyBold));
    }
    if (head)
        headWidth = std::max(measure.textWidth(front.name, Font::BodyBold), measure.textWidth(headText, Font::Small));
    const float bodyWidth = std::max(labelWidth + kLabelGap + valueWidth, headWidth);
    const int width = pixels(bodyWidth + 2 * kPad, scale);
    const int height = pixels((float)(lines.size() + (head ? 2 : 0)) * kLine + 2 * kPad - 4, scale);
    const int margin = pixels(kMargin, scale);
    const RECT& screen = over->screen;
    const bool atRight = opt.overlayCorner == Corner::TopRight || opt.overlayCorner == Corner::BottomRight;
    const bool atBottom = opt.overlayCorner == Corner::BottomLeft || opt.overlayCorner == Corner::BottomRight;
    const int x = atRight ? (int)screen.right - margin - width : (int)screen.left + margin;
    const int y = atBottom ? (int)screen.bottom - margin - height : (int)screen.top + margin;
    const bool ok = overlay_.show(x, y, width, height, scale, false, [&](Canvas& c) {
        const Theme& t = c.theme();
        float top = kPad - 2;
        if (head) {
            c.text(front.name, Rect{kPad, top, bodyWidth, kLine}, t.text, Font::BodyBold);
            c.text(headText, Rect{kPad, top + kLine, bodyWidth, kLine}, t.text2, Font::Small);
            top += 2 * kLine;
        }
        for (const Cell& line : lines) {
            const GaugeReading& reading = line.second;
            c.text(labelOf(line), Rect{kPad, top, labelWidth, kLine}, t.text2, Font::Body);
            if (line.first == Gauge::Link)
                drawMarks(c, Rect{kPad, top, bodyWidth, kLine}, reading.marks, kBarMarkHeight);
            else
                c.text(reading.text, Rect{kPad, top, bodyWidth, kLine}, severityColor(t, reading.level, t.text),
                       Font::BodyBold, Align::Right);
            top += kLine;
        }
    });
    if (!ok) return hideOverlay(L"Windows could not show the window");
    overlayWhyHidden_.clear();
    // (a full-screen window that is itself "always on top" would otherwise cover it)
    overlay_.keepInFrontOf(over->window);
}

// ================================================================ menus
// What a gauge is called in the menus, with what it is about where that can differ: the host, the drive.
std::wstring Readouts::menuLabel(Gauge g) const {
    std::wstring label = gaugeDef(g).menu;
    if (g == Gauge::Ping || g == Gauge::Link) label += L"  (" + opt.pingHost + L")";
    if (const std::wstring drive = gauges_.read(g).label; !drive.empty()) label += L"  (" + drive + L")";
    return label;
}

// `onReadout`: this is the readout's own menu, where the first choice can only mean to hide it.
void Readouts::addTaskbarItems(ui::MenuItem& parent, bool onReadout) {
    ui::MenuItem& show = parent.add(onReadout ? L"Hide this readout" : L"Show on the taskbar", [this] {
        opt.taskbar = !opt.taskbar;
        applyOptions();
        if (!opt.taskbar && onMessage) onMessage(L"Readout hidden. Settings > Taskbar readout brings it back.", false);
    });
    show.named(L"readout.show");
    if (!onReadout) show.check(opt.taskbar);
    parent.sep();
    for (int i = 0; i < (int)Gauge::Count; ++i) {
        const Gauge g = (Gauge)i;
        std::wstring label = menuLabel(g);
        if (!gauges_.read(g).available) label += L"  \u2013 not available on this computer";
        parent
            .add(label,
                 [this, g] {
                     opt.taskbarItems ^= bit(g);
                     applyOptions();
                 })
            .named(std::wstring(L"readout.") + gaugeDef(g).key)
            .check(has(opt.taskbarItems, g));
    }
    parent.sep();
    parent
        .add(L"Ping host: " + opt.pingHost + L"\u2026",
             [this] {
                 if (onAskPingHost) onAskPingHost();
             })
        .named(L"readout.pinghost");
    parent
        .add(L"Network speeds in bytes per second",
             [this] {
                 opt.bytesPerSecond = !opt.bytesPerSecond;
                 applyOptions();
             })
        .named(L"readout.bytes")
        .check(opt.bytesPerSecond);
}

void Readouts::addOverlayMenu(ui::MenuItem& parent) {
    parent
        .add(L"Show over full-screen programs",
             [this] {
                 opt.overlay = !opt.overlay;
                 opt.overlayShown = true;
                 applyOptions();
                 // (When the hotkey was refused, that has just been said.)
                 if (opt.overlay && !hotkey_.empty() && onMessage)
                     onMessage(opt.overlayHotkey + L" switches the overlay off and on. Not over exclusive full screen.",
                               false);
             })
        .named(L"overlay.show")
        .check(opt.overlay);
    ui::MenuItem& keys = parent.add(L"Hotkey  (" + opt.overlayHotkey + L")");
    const auto choose = [this](const wchar_t* keysText) {
        hotkeyRefused_.clear();   // chosen by hand: tried, even if it was refused before
        opt.overlayHotkey = keysText;
        applyOptions();
    };
    bool listed = false;
    for (const wchar_t* choice : kHotkeyChoices) {
        const bool current = equalsI(opt.overlayHotkey, choice);
        listed = listed || current;
        keys.add(choice, [choose, choice] { choose(choice); }).radioCheck(current);
    }
    if (!listed) keys.add(opt.overlayHotkey + L"  (from the settings file)").radioCheck(true);
    ui::MenuItem& corners = parent.add(std::wstring(L"Corner  (") + kCornerNames[(int)opt.overlayCorner] + L")");
    for (int i = 0; i < (int)std::size(kCornerNames); ++i) {
        const Corner corner = (Corner)i;
        corners
            .add(kCornerNames[i],
                 [this, corner] {
                     opt.overlayCorner = corner;
                     applyOptions();
                 })
            .named(format(L"overlay.corner.%d", i))
            .radioCheck(opt.overlayCorner == corner);
    }
    parent.sep();
    for (int i = 0; i < (int)Gauge::Count; ++i) {
        const Gauge g = (Gauge)i;
        std::wstring label = menuLabel(g);
        parent
            .add(label,
                 [this, g] {
                     opt.overlayItems ^= bit(g);
                     applyOptions();
                 })
            .named(std::wstring(L"overlay.") + gaugeDef(g).key)
            .check(has(opt.overlayItems, g));
    }
}

void Readouts::showReadoutMenu(POINT screen) {
    ui::Menu m;
    m.add(L"Open Task Warden",
          [this] {
              if (onOpen) onOpen();
          })
        .named(L"readout.open")
        .makeDefault();
    m.sep();
    addTaskbarItems(m.root, true);
    // no menu to be had: the same choices are under Settings
    if (!m.popupAtScreen(bar_.graphics(), bar_.hwnd(), screen) && onOpen) onOpen();
}

}   // namespace app
