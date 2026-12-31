// Scripted runs: drives the main window from a list of steps (the switch "do"), takes the picture of a run
// that is drawn off screen ("screenshot"), fails on request ("debug-hang", "debug-crash"), and writes down
// what the copy on the rescue screen saw ("rescue-test").
//
// The switches are in app_switches.cpp, what else they bring about in app_run.cpp.
#pragma once

#include "app/seams.h"
#include "hooks/app_drawing.h"
#include "hooks/app_failures.h"
#include "hooks/app_window.h"
#include "ui/controls.h"

namespace app::hooks {

class ScriptDriver final : public WindowAttendant {
public:
    ScriptDriver(MainWindow& window, TestDrawing& drawing) : win_(window), access_(window), drawing_(drawing) {}

    // What the program ends with, beside the codes in app/main.cpp and app_run.cpp.
    static constexpr int kNoPicture = 3;    // the picture of a run off screen could not be saved
    static constexpr int kStepMissed = 5;   // a step did not find what it names, or was not understood
    static constexpr int kClipFaults = 6;   // a frame did not take back a drawing area it had set (Canvas::clipFaults)

    // Runs a ';'-separated list of steps (see step()) and logs menus, toasts and what steps say to a
    // file, which is begun afresh unless `append`.
    //
    // A step that does not find what it names, or finds it disabled, is the last: the rest of the script
    // was written for a window in which it is there. The program then ends, with kStepMissed. (A step with
    // a question mark in front of it - "?page:Find" - may find nothing. That is logged, and the script
    // goes on.)
    void run(const std::wstring& script, const std::wstring& logPath, bool append);
    // Once the script is through, `delayMs` have passed and that many samples have been shown: saves
    // a picture of the window and ends the program.
    void scheduleScreenshot(const std::wstring& path, int delayMs, int minSamples);
    void hangAfter(int ms);               // stops taking messages, to exercise the replacement of a hung copy
    void crashAfter(int ms, Crash how);   // on the window's thread
    // The copy on the rescue screen writes down what it saw, then leaves by itself.
    void reportRescueAfter(int ms, const std::wstring& file);

    int endCode() const;          // see above; 0: nothing went wrong
    ui::u32 clipFaults() const;   // in all that was drawn for the window

    // ---- WindowAttendant
    void onSample(int page) override;
    void onToast(const std::wstring& text, bool error) override;
    bool onTimer(UINT_PTR id) override;
    int onDestroyed() noexcept override { return end(); }

private:
    int end() noexcept;   // the run is over: writes down, once, what can only be said now
    void step(const std::wstring& text);
    void carryOut(const std::wstring& text);
    bool finished() const;
    void log(const std::wstring& line) const;
    void report(const std::wstring& line, bool found);   // what became of a step that names something
    void missed();
    void drop();   // the rest of the script

    // The first running process that a script means by an id or a name; 0: there is none.
    u32 processFromText(const std::wstring& text) const;
    int pageFromText(const std::wstring& text) const;   // its name, or "#" and its identifier; -1: there is none
    ui::Widget* inFront();   // where controls are looked for: the open dialog, or else the page
    ui::Button* findButton(const std::wstring& wanted);
    // A place in the window, "x,y", or "#id,down": so far below the upper edge of the control with that
    // identifier, in its middle. `more`: receives a further number behind it, which has to be there then.
    // False: this is no place, or there is no such control.
    bool placeFromText(const std::wstring& text, ui::Point& at, float* more = nullptr);
    void clickAt(ui::Point at, ui::MouseButton::Id button, int clicks, ui::Mods mods);
    // False: `at` is no place.
    bool clickText(const std::wstring& at, ui::MouseButton::Id button, int clicks, ui::Mods mods);
    void selectRow(const std::wstring& what);
    void selectTab(const std::wstring& wanted);
    void expectSelected(u32 pid);               // the last step unless exactly this process is selected
    void expectSays(const std::wstring& arg);   // "#id,text": the last step unless this button says that
    void logState();
    void logColumns();
    void spin(int ms);
    void takeScreenshot();
    void showSamples();
    void reportRescue();

    MainWindow& win_;
    WindowAccess access_;
    TestDrawing& drawing_;
    WindowPicture picture_;

    std::wstring logPath_;
    std::vector<std::wstring> steps_;
    size_t next_ = 0;
    double waitUntil_ = 0;
    bool mayMiss_ = false;   // the step under way may find nothing
    bool missed_ = false;    // a step has not found what it names
    int choicesSeen_ = 0;    // of TestDrawing::choicesMissed
    bool ended_ = false;     // end() has been called
    int failNext_ = -1;      // the page that is to throw when it gets its next sample
    Crash crash_ = Crash::AccessViolation;

    std::wstring shotPath_;
    u64 shotMinSamples_ = 0;
    double shotNotBefore_ = 0;
    bool samplesShown_ = false;
    std::wstring rescueFile_;
};

}   // namespace app::hooks
