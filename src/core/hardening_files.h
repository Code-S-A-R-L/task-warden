// Files that belong to this program, opened so that nobody can put another one in their place: the
// ones it keeps in a folder the user can write to (settings, history, the crash note), and the
// program file itself.
#pragma once

#include "core/common.h"

namespace tw {

// characters, the final zero included: what the kernel can name, and the longest command line
inline constexpr DWORD kPathCapacity = 32768;

// Opens a file of ours, refusing anything that is not a plain file of its own: a link to another
// file, or a file that has a second name somewhere else. `disposition` as for CreateFile; a file
// that is to be emptied (CREATE_ALWAYS) is emptied only after it has passed that test. A copy that
// has administrator rights also refuses when any folder on the way is a link, whoever made it:
// programs without those rights can write to our folder, and a link in its place would have an
// administrator's process read or write wherever it points. An invalid handle when the file could
// not be opened or was refused; GetLastError() says why.
HANDLE openOwnFile(const std::wstring& path, DWORD access, DWORD share, DWORD disposition);
inline HANDLE openOwnFileForWrite(const std::wstring& path, DWORD access, DWORD share, DWORD disposition) {
    return openOwnFile(path, access, share, disposition);
}

// The two halves of that, for a program that is about to fail and cannot use the heap any more: the
// folder is opened beforehand, and opening a file in it takes nothing but the kernel. The file is
// found through the folder's handle, so whatever becomes of the path meanwhile makes no difference.
HANDLE openOwnFolder(const std::wstring& dir);
HANDLE openOwnFileIn(HANDLE folder, const wchar_t* name, DWORD access, DWORD share, DWORD disposition) noexcept;

// The file this process runs from. A running program's file cannot be written to, but it can be
// renamed and another file given its name; so "the file at my own path" need not be the program that
// was started - and, for a copy with administrator rights, approved. This opens the real one and
// shows that it is: held open like this, it cannot be written to, renamed or replaced, nor can the
// folders it is in be renamed, until the handle is closed.
struct OwnImage {
    Handle file;         // open for reading
    std::wstring path;   // where it is, with no link left in it
};
// Empty on success, else what went wrong.
std::wstring holdOwnImage(OwnImage& image);

}   // namespace tw
