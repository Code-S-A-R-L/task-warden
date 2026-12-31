// Coming forward when asked for (Ctrl+Shift+Esc): in front of whatever has the screen, a hung
// full-screen program included - and when even that cannot be seen, on the rescue screen.
//
// The course of it:
//   summon()     shows the window, above whatever is in the way ("the culprit"), and has the culprit
//                selected in the process list;
//   onTick()     looks a moment later whether that worked - are we in front, does the screen show
//                us? - asks again, or goes to the rescue screen; and steps back down from "always on
//                top" once the culprit has gone or is out of the way;
//   summon()     again within seconds, with nothing the user did having reached the window: they
//                cannot see or use us, whatever Windows says. The rescue screen it is.
#pragma once

#include "app/summon_foreground.h"
#include "core/process.h"

namespace app {

using tw::u32;

class App;
class Instance;
class MainWindow;

class Summoner {
public:
    Summoner(App& app, MainWindow& window) : app_(app), win_(window) {}

    // How other copies of the program reach this one; told that we are alive whenever they ask.
    void setInstance(Instance& instance) { instance_ = &instance; }

    // `wasInFront`: the window that had the foreground before ours was shown, when the caller knows it.
    void summon(HWND wasInFront);
    void onTick(double now);
    bool needsTick() const { return checkAt_ > 0 || topmost_; }
    void onSample(const tw::Snapshot& snap);

    // Something the user did has reached the window: they see it and can use it.
    void userActed() { userActed_ = true; }
    // The user has gone to another window.
    void onDeactivated(double now);
    // Did we press ALT ourselves a moment ago? Then it must not open our window menu.
    bool pressedAlt(double now) const { return now < ignoreAltUntil_; }

    // The rescue screen is opening: it takes over, with this process selected (0: none).
    u32 handOver();

private:
    // The window in the way when we were called, and what is known about it.
    struct Culprit {
        ForeignWindow window;
        bool hung = false;     // it had stopped responding
        bool covers = false;   // it fills the screen, or lies over us
        u32 pid = 0;           // its process, when that is one to offer for ending; else 0
    };
    void noteCulprit(HWND seen);
    void comeForward();
    void stepAbove();
    void stepDown();
    void check(double now);

    App& app_;
    MainWindow& win_;
    Instance* instance_ = nullptr;
    Culprit culprit_;
    bool hungFullScreen_ = false;   // a program that had stopped responding filled the screen we are on
    bool topmost_ = false;          // we went topmost for the occasion and must step back down afterwards
    double summonedAt_ = 0;
    double checkAt_ = 0;   // when to look whether it worked (0: nothing to look at)
    int retries_ = 0;
    bool userActed_ = true;   // has anything from the user reached the window since we were called?
    u32 selectPid_ = 0;       // process to select once it shows up in a sample
    // The process we were called for: the one that was hung or covered the screen. Kept when its window
    // has got out of the way (a full-screen program that loses the keyboard minimizes itself, and the
    // display may go on showing its last picture): the rescue screen selects it. 0: none.
    u32 calledFor_ = 0;
    double ignoreAltUntil_ = 0;
};

}   // namespace app
