// The places in src/app where a program made for tests takes part: all of them, in one list.
//
// What does so is in src/hooks, which is linked into taskwarden-test.exe and not into the program that is
// handed out. That one has a null for `attendant`, and an empty instance suffix, and no code that could
// change either: apart from src/hooks only main.cpp, instance.cpp and mainwindow.cpp include this header,
// which CMakeLists.txt checks.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/common_types.h"
#include "core/set_once.h"

namespace ui {
class Seam;   // ui/seams.h
}

namespace app {

class App;
struct Args;
class MainWindow;
class MoreSwitches;   // app/args.h

// Attends to one window, for as long as that is there. Everything on the window's thread.
class WindowAttendant {
public:
    virtual ~WindowAttendant() = default;
    // The page at this place in the rail is about to be given a sample. What is thrown here counts as
    // thrown by the page.
    virtual void onSample(int /*page*/) {}
    virtual void onToast(const std::wstring& /*text*/, bool /*error*/) {}   // the window is about to show this
    virtual bool onTimer(UINT_PTR /*id*/) { return false; }                 // true: it was one of its own
    // The native window has gone. What the program is to end with.
    virtual int onDestroyed() noexcept { return 0; }
};

// Attends to one run of the program, from its command line to its exit code. The functions are called in
// the order in which they stand here, and those that are not needed are not called: a run that installs
// something has no window.
class Attendant {
public:
    // ---- the command line
    virtual MoreSwitches& switches() = 0;
    // The command line has been read. Why it is not carried out, in words; empty: it is.
    virtual std::wstring refusal(const Args& args) = 0;
    // What was done, and what went wrong, in a run that changes something without a window.
    virtual void report(const std::vector<std::wstring>& log, const std::wstring& error) = 0;

    // ---- before there is a window
    virtual void begin() = 0;                      // before anything else happens
    virtual bool restartsAfterCrash() const = 0;   // or does a crash end the program?
    virtual bool lacksWindowing() const = 0;       // Windows' windowing libraries are not to be had
    virtual void beforeWindow() = 0;
    virtual bool standsAlone() const = 0;   // it neither looks for another copy nor lets others find it
    virtual ui::Seam& drawing() = 0;        // what takes part in it: ui/seams.h
    // The application has been made and told what `args` say of it, but has not read its settings.
    virtual void prepare(App& app) = 0;

    // ---- the window
    virtual std::unique_ptr<WindowAttendant> attend(MainWindow& window) = 0;   // it has no native window yet
    virtual void windowIsUp(MainWindow& window, const Args& args) = 0;         // and shows what `args` ask for
    // The window has gone and the application has wound up, but both are still there. What the program is
    // to end with; `code`: what it would end with.
    virtual int finished(MainWindow& window, int code) = 0;

protected:
    ~Attendant() = default;
};

namespace seam {

extern Attendant* attendant;                       // main.cpp
extern tw::SetOnce<std::wstring> instanceSuffix;   // instance.cpp: see app::instanceSuffix

}   // namespace seam
}   // namespace app
