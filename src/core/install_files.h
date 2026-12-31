// The program files of an installation: put in place, all of them or none, and removed again - also
// while a copy is running from them. Windows does not let a running program's file be overwritten
// or deleted, but it lets it be renamed: the old file steps aside under another name, the copy that
// is running carries on from it, and it is removed once nothing uses it any more.
#pragma once

#include <initializer_list>

#include "core/common.h"

namespace tw {

bool programExists(const std::wstring& path);   // a file, not a folder
// Is what is at `path` the very file that is open as `file` (not one that looks the same)?
bool isSameFile(HANDLE file, const std::wstring& path);

// One program file on its way into the installation.
struct ProgramFile {
    std::wstring target;   // where it goes
    std::wstring staged;   // the copy beside that, waiting to be renamed into place
    std::wstring aside;    // what was at `target` before, under its other name
    bool placed = false;
    bool oldInUse = false;   // what is `aside` could not be removed: a copy is running from it
};
// Copies an open file to `file.staged`. The copy is made where only somebody with the rights to
// install can write, so what is checked there is what gets installed. Returns an error message, or
// nothing.
std::wstring stageFile(HANDLE source, ProgramFile& file);
// Renames all of the staged files into place, or, when one of them cannot be, puts back what was
// there. Returns an error message, which also says whether everything is as it was, or nothing.
std::wstring placeFiles(std::vector<ProgramFile>& files);
// Deletes staged copies that did not get into place.
void dropStaged(const std::vector<ProgramFile>& files);

enum class Removal : u8 {
    Gone,
    AtRestart,   // in use: out of the way already, deleted when Windows next starts
    NotOurs,     // a folder that holds files of somebody else's: left as it is
    Failed,
};
Removal removeProgramFile(const std::wstring& file);
// Removes the folder if nothing is left in it but files of these names that stepped aside.
Removal removeProgramFolder(const std::wstring& dir, std::initializer_list<const wchar_t*> names);
// Deletes what earlier installs left of the files with these names. (Still running: stays for the next time.)
void sweepAside(const std::wstring& dir, std::initializer_list<const wchar_t*> names);

}   // namespace tw
