// The installation this program made under the name it had before, "AppManager": recognised, carried
// over and removed. The name is one that other programs use as well, so nothing is touched that does
// not bear every mark of the real one.
#pragma once

#include "core/common.h"

namespace tw {

struct FormerInstall {
    bool found = false;      // something of that name is installed
    bool ours = false;       // ... and it is this program
    std::wstring doubt;      // found, and not ours: what speaks against it
    std::wstring dir;        // the folder it was always installed to
    std::wstring gui, cli;   // the two programs there
};
FormerInstall findFormerInstall(const std::wstring& dir);

// Removes the two program files, the folder if it is empty then, the entry under Apps, and the Start
// menu shortcut if it starts that program. Called when nothing points at the files any more, and
// only for an installation that is ours.
void removeFormerInstall(const FormerInstall& former, const std::wstring& startMenu, std::vector<std::wstring>& log);

}   // namespace tw
