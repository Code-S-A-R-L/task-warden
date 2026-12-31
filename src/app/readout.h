// The figures shown outside the main window: a readout on the taskbar, and an overlay on
// full-screen programs. Both are small windows of this program (ui/strip.h) that never take the
// focus; nothing is injected into Explorer or into a game, and no graphics call of another program
// is hooked.
//
// What that means for each:
//   Taskbar readout   Windows 11 has no supported way to put content into the taskbar itself, so
//                     the readout is a window kept over the taskbar's free space, just left of the
//                     notification area. It is shown only where it covers nothing: the end of the
//                     taskbar's buttons is read through UI Automation, and items are dropped (or the
//                     readout hidden) when there is not room, and it stays hidden while it is not
//                     known where the buttons end. It hides while the taskbar is hidden or a
//                     full-screen program has the screen.
//   Overlay           Shown by the window manager on top of a program that fills the screen. That
//                     covers borderless and "full-screen optimised" programs. A program in true
//                     exclusive full screen draws straight to the display, past the window
//                     manager: nothing but code inside that program could draw over it, and this
//                     one stays out of other programs. Putting any window over a game also makes
//                     Windows compose the picture instead of handing the game's frames straight
//                     to the display, which can cost a little latency while the overlay is up.
#pragma once

#include "app/lane.h"
#include "core/ping.h"
#include "core/process.h"
#include "core/taskbar.h"
#include "ui/strip.h"
#include "ui/widget_menu.h"
#include "views/settings_store.h"
#include "views/severity.h"

namespace app {

namespace hooks {
class WindowAccess;   // src/hooks: only in a program made for tests
}

using tw::u32;
using tw::u64;
using tw::u8;

// In the order they are listed and laid out (two to a column on the taskbar: the pairs belong together).
enum class Gauge : u8 {
    CpuUsage,
    Ram,
    NetUp,
    NetDown,
    GpuUsage,
    GpuMemory,
    CpuLoad,
    CpuClock,
    GpuTemp,
    Ping,
    Link,   // what became of the latest pings, as a row of marks
    Disk,
    DiskSpace,   // how full the drive is that Windows is on
    Battery,
    Count
};

struct GaugeDef {
    const wchar_t* key;      // in the settings file
    const wchar_t* label;    // beside the value
    const wchar_t* menu;     // in the menus
    const wchar_t* widest;   // the widest value it shows, for a layout that does not jump about
};
const GaugeDef& gaugeDef(Gauge g);
u32 gaugesFromText(std::wstring_view list, u32 fallback);   // "cpu,ram,up" -> bit mask
std::wstring gaugesToText(u32 mask);
// A host name or an address: letters, digits, dots, hyphens, underscores, colons (IPv6).
bool plausibleHost(const std::wstring& host);

// One mark of Gauge::Link: an echo that was answered, with how quick it was, or one that was not.
struct LinkMark {
    bool answered = false;
    float slowness = 0;   // 0: at once ... 1: as slow as counts as very slow (see limits::kPingMs)
};

struct GaugeReading {
    std::wstring text;
    bool available = true;   // false: this machine has no such figure (no battery, no GPU sensor)
    Severity level = Severity::Fine;
    std::wstring label;            // what stands beside it in place of the gauge's own label; empty: that one
    std::vector<LinkMark> marks;   // Gauge::Link: drawn in place of the text, the oldest first
};
// How many marks Gauge::Link shows, and how wide they are together (DIPs).
inline constexpr size_t kLinkMarks = 24;
inline constexpr float kLinkMarkWidth = 3, kLinkMarkGap = 1;
inline constexpr float kLinkWidth = kLinkMarks * (kLinkMarkWidth + kLinkMarkGap) - kLinkMarkGap;

// Turns samples into the short texts both readouts show.
class Gauges {
public:
    // The program in front (for the overlay): its name and its own share.
    struct FrontProgram {
        std::wstring name;   // empty: there is none, or it is not in the sample
        float cpu = 0, gpu = 0;
        u64 memory = 0;
    };

    void update(const tw::Snapshot& snap);
    GaugeReading read(Gauge g) const;
    // Measuring the round trip to a host sends traffic to it: only while some readout shows it.
    // Empty: to nobody.
    void setPing(const std::wstring& host);
    void setBytesPerSecond(bool on) { bytesPerSecond_ = on; }   // network speeds as "1.2 MB/s" rather than "9.6 Mbps"
    void setFront(u32 pid) { frontPid_ = pid; }                 // whose figures front() has from the next sample on
    const FrontProgram& front() const { return front_; }

private:
    tw::SystemStats sys_;
    float loadAverage_ = 0;
    bool have_ = false;
    bool bytesPerSecond_ = false;
    u32 frontPid_ = 0;
    FrontProgram front_;
    tw::Pinger pinger_;
    std::wstring pinging_;   // the host being measured
};

enum class Corner : u8 { TopLeft, TopRight, BottomLeft, BottomRight };   // (the numbers are in settings files)

struct ReadoutOptions {
    bool taskbar = true;        // the readout on the taskbar
    u32 taskbarItems = 0;       // Gauge bits
    bool overlay = false;       // the overlay on full-screen programs (off as it comes)
    bool overlayShown = true;   // toggled by the hotkey; not kept
    u32 overlayItems = 0;
    Corner overlayCorner = Corner::TopLeft;
    std::wstring overlayHotkey;   // "Ctrl+Shift+F10"
    std::wstring pingHost;        // "google.com"
    bool bytesPerSecond = false;

    void load(const SettingsStore& from);
    void store(SettingsStore& to) const;
};

class Readouts {
public:
    // `graphics`: what the two windows draw with; it has to last longer than this.
    // `allowed`: this copy may put windows on the screen besides its own (App::Leave::readouts).
    // `store`: where the options are
    // kept. Making it only reads them. It begins to show something, and to say something through the
    // functions below, with the first tick or sample: by then those have been set.
    Readouts(ui::RenderContext& graphics, HWND mainWindow, bool allowed, SettingsStore& store);
    ~Readouts();
    Readouts(const Readouts&) = delete;
    Readouts& operator=(const Readouts&) = delete;

    void setOptions(const ReadoutOptions& next);
    // as they are now. (Whoever writes here has to call applyOptions; setOptions does both)
    ReadoutOptions opt;
    // keeps them, and brings what is there in line with them: only what has changed is touched
    void applyOptions();
    void onSnapshot(const tw::Snapshot& snap);   // every sample
    void onTick();                               // a few times a second: places, hides, keeps in front
    void onColoursChanged();                     // Windows' colours have changed, the taskbar's perhaps
    bool onHotkey(int id);                       // WM_HOTKEY
    // The choices, for the right-click menu of the readout and for the Settings menu.
    void addTaskbarMenu(ui::MenuItem& parent) { addTaskbarItems(parent, false); }
    void addOverlayMenu(ui::MenuItem& parent);

    std::function<void()> onOpen;                               // the readout was clicked: bring the main window up
    std::function<void()> onAskPingHost;                        // "Ping host..." was chosen
    std::function<void(const std::wstring&, bool)> onMessage;   // something to tell the user (text, is an error)
    // How many pixels beside the taskbar's buttons the readout may use, given what was measured (nothing: it
    // is not known where the buttons end). Null: what was measured.
    std::function<std::optional<LONG>(std::optional<LONG> measured)> roomFor;

private:
    friend class hooks::WindowAccess;

    // ---- bringing in line with the options
    bool barWanted() const { return allowed_ && opt.taskbar; }
    bool overlayWanted() const { return allowed_ && opt.overlay; }
    void sync();
    void syncWindows();
    void syncPing();
    void syncHotkey();
    void addTaskbarItems(ui::MenuItem& parent, bool onReadout);
    std::wstring menuLabel(Gauge g) const;
    void showReadoutMenu(POINT screen);

    // ---- the taskbar readout
    using Cell = std::pair<Gauge, GaugeReading>;
    struct Column {
        float label = 0, value = 0;   // widths
    };
    std::vector<Cell> cells(u32 items) const;
    std::vector<Column> measureColumns(const std::vector<Cell>& cells, int rows, float scale);
    void drawBar(ui::Canvas& c, const std::vector<Cell>& cells, const std::vector<Column>& columns, size_t shown,
                 int rows, float rowHeight) const;
    void placeTaskbar();
    void tickTaskbar();
    // `settled`: only a new sample, or news about the taskbar, can change it: no need to look again
    // at every tick.
    void hideBar(const wchar_t* why, bool settled);
    void lookForWindows();
    void askButtons(const tw::TaskbarPlace& place);

    // ---- the overlay
    struct FullScreen {
        HWND window = nullptr;
        RECT screen{};   // the monitor it fills
        DWORD pid = 0;
    };
    static std::optional<FullScreen> fullScreenProgram();
    float overlayScale(const FullScreen& over);
    void placeOverlay();
    void hideOverlay(const wchar_t* why);

    static constexpr int kHotkeyId = 0x7457;   // RegisterHotKey id of the overlay's hotkey

    HWND main_ = nullptr;
    bool allowed_ = false;
    SettingsStore& store_;
    bool started_ = false;
    Gauges gauges_;
    ui::StripWindow bar_, overlay_;
    std::wstring hotkey_;   // the one that is registered; empty: none
    // the one Windows did not give us: not asked for again until another is chosen
    std::wstring hotkeyRefused_;

    // Where the taskbar's buttons end, and whether it is light, as last read on the probe's lane.
    struct Buttons {
        std::atomic<bool> pending{false}, known{false};
        std::atomic<LONG> end{0};
        std::atomic<bool> light{false};
    };
    std::shared_ptr<Buttons> buttons_ = std::make_shared<Buttons>();
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    // (A lane of its own: UI Automation waits for Explorer, and must keep nothing else waiting.)
    Lane probe_{L"" TW_PRODUCT_NAME L" taskbar probe", Lane::Apartment::Multithreaded};
    double buttonsAskedAt_ = -1e9, windowsSeenAt_ = 0;
    u64 windowsStamp_ = 0, askedStamp_ = ~0ull;   // changes when a window that has a taskbar button comes or goes
    RECT askedBar_{};
    bool askAgain_ = false;        // whatever is known is out of date
    tw::TaskbarPlace place_;       // where the taskbar was when the readout was last placed
    RECT barWanted_{};             // where the readout goes when the taskbar can be seen there
    bool barSettled_ = false;      // (see hideBar)
    HWND overlayOver_ = nullptr;   // the full-screen window the overlay was last shown over
    // What was last shown, and why nothing was.
    int barColumns_ = 0;
    LONG barFree_ = 0;
    std::wstring barWhyHidden_, overlayWhyHidden_;
};

}   // namespace app
