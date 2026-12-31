// A command line as the registry keeps them - a sign-in entry, the program that stands in for Task
// Manager - taken apart. Used by the installer and by the list of start-up entries (core/startup_parse.h).
#pragma once

#include "core/common.h"

namespace tw {

struct CommandParts {
    std::wstring program;     // without quotes
    std::wstring arguments;   // everything after it, without the spaces around
};
// Goes by the text alone and looks at no disk: the program may be gone, or never have been there.
//   "C:\x y\app.exe" --flag   ->  C:\x y\app.exe  and  --flag
//   C:\x y\app.exe --flag     ->  the same: without quotes the program ends at the first ".exe" that
//                                 has nothing or a space after it (C:\a.exe.bak\b.exe is one path)
//   notepad file.txt          ->  notepad  and  file.txt
CommandParts splitCommand(std::wstring_view command);

}   // namespace tw
