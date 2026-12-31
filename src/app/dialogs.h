// Asking for the name of a file to save to.
#pragma once

#include "ui/widget.h"
#include "views/page_host.h"

namespace app {

class App;

// Asks where to save a file: the system's dialog when the shell can provide one, otherwise (safe
// graphics, the rescue screen, shell unavailable) a plain prompt for the path. `done` runs with the
// full path once the user has chosen one, and not at all when they have not.
//
// Returns at once: the dialog has a thread of its own. `done` always runs later, on the UI thread,
// from its message loop, and only while there is a main window.
void pickSaveFile(App& app, ui::Window& w, const SaveAs& what, std::function<void(const std::wstring&)> done);

// ---- what the plain prompt makes of what is typed
// Begins with a drive or a share, so it does not depend on a current folder.
bool hasFolder(const std::wstring& path);
// What was typed, as a full path: a name goes into `folder`. Empty: it cannot be made one. (Never
// completed from the current folder, which is wherever this program happened to be started.)
std::wstring pathTyped(const std::wstring& typed, const std::wstring& folder);

}   // namespace app
