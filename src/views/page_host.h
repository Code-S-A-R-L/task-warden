// What a page may ask of the window it is in, and all it may ask of it. The main window implements this
// (app/mainwindow.h); a test gives a page one of its own. For the window's thread, and not for a destructor:
// when the program ends, the pages are destroyed by a window that is itself on its way out.
#pragma once

#include "core/common.h"

namespace ui {
class Window;
}

namespace app {

// Asking for the name of a file to save to.
struct SaveAs {
    std::wstring title;       // of the dialog
    std::wstring name;        // the one suggested
    std::wstring typeLabel;   // "CSV files"
    std::wstring extension;   // "csv"
};

class PageHost {
public:
    virtual ~PageHost() = default;

    // ---- saying something, and asking
    // A message that shows for a moment.
    virtual void say(const std::wstring& text, bool error = false) = 0;
    // What dialogs and questions are opened over, also those of work whose page may have gone meanwhile.
    virtual ui::Window& window() = 0;
    // `done` gets the full path once the user has chosen one, and is not called when they have not. It is
    // always called later, from the message loop.
    virtual void pickSaveFile(const SaveAs& what, std::function<void(const std::wstring&)> done) = 0;
    // Runs something that needs the shell (open a folder, show properties, launch a program) or that may
    // wait for the user (an administrator question), on a thread of its own. `action` returns an error
    // message, or nothing on success; errors are shown to the user. `onSuccess` and then `always`
    // (whatever the outcome) are called on the window's thread.
    virtual void shellAction(std::function<std::wstring()> action, std::function<void()> onSuccess = {},
                             std::function<void()> always = {}) = 0;

    // ---- going somewhere else
    virtual void goToProcess(tw::u32 pid) = 0;   // selects it in the process list
    virtual void goToService(const std::wstring& name) = 0;

    // ---- the search box, which belongs to the page that is shown
    virtual void focusSearch(wchar_t initial = 0) = 0;          // `initial`: typed already
    virtual void setSearchText(const std::wstring& text) = 0;   // what the box shows; the page is not told

    // ---- the program
    virtual bool listsHeld() const = 0;   // the lists are to stand still while Ctrl is down
    virtual void runNewTask() = 0;
    virtual void restartElevated() = 0;
    // Capture from boot (core/bootcapture.h): explains what turning it on or off does, and asks. `changed`
    // is called once that is through, whatever the outcome (not when the answer was no).
    virtual void toggleBootCapture(std::function<void()> changed) = 0;
    // The one option that is set from pages too: remote addresses are shown with their host names.
    virtual void setResolveAddresses(bool on) = 0;
};

}   // namespace app
