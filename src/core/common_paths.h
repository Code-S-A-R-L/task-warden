// Where things are: Windows, this program, the folder it keeps its files in, and the translation
// of the kernel's own path names.
#pragma once

#include <string>
#include <string_view>

#include "core/common_types.h"

namespace tw {

const std::wstring& windowsDir();   // C:\Windows
std::wstring exePath();             // full path of this executable; empty when it cannot be told
// The program file another process runs, at any length. `process` needs PROCESS_QUERY_LIMITED_INFORMATION.
// Empty when Windows will not say.
std::wstring processImagePath(HANDLE process);
std::wstring expandEnv(std::wstring_view s);   // fills in %variables%
// The path from the root on, at any length, by the rules of Windows: a relative one counts from the current
// folder, "." and ".." are worked out, "/" becomes "\". Goes by the text alone: nothing has to be there.
// Empty when it names nothing. (To hand it to a function that opens files: longPath in core/fileinfo_files.h.)
std::wstring fullPath(const std::wstring& path);
// \Device\HarddiskVolume3\x -> C:\x, and the other forms the kernel uses. A path that has no other
// form comes back as it is.
std::wstring ntPathToDos(std::wstring_view ntPath);
// Makes a folder and every folder on the way to it. True when it is there afterwards.
bool createFolders(const std::wstring& path);

// The folder this program keeps its files in, %APPDATA%\Task Warden. It exists when this returns;
// the first time, the settings kept under the program's former name are copied into it.
// EMPTY when there is no such folder: nothing says where the profile is, it could not be created,
// or it is not safe to use. The caller then keeps nothing on disk - never build a path on an empty
// answer: "\history" is a folder in the root of the current drive.
// A copy with administrator rights does not ask the environment, which its starter controls.
std::wstring appDataDir();

}   // namespace tw
