// What the lists show about program files - description, company, version, icon, signature - as the pages
// ask for it. The program looks it up in the background and keeps it (app/file_cache.h). For the window's
// thread.
#pragma once

#include "core/fileinfo.h"

namespace app {

struct FileFacts {
    std::wstring description, company, version;
    int icon = 0;   // ui::ImageStore id; 0 = none
    tw::SignState sign = tw::SignState::Unknown;
    std::wstring signer;
    bool loaded = false;   // version info and icon have been attempted
    bool queued = false;
    bool signQueued = false;
};

// A file is known by its path and, for a packaged app, the full name of its package, whose logo it is
// shown with. All three questions take the same two; asked with the same two they are about the same
// FileFacts. A returned reference is good until the caller returns to the message loop.
class ProgramFiles {
public:
    virtual ~ProgramFiles() = default;
    // Returns the (possibly not yet loaded) facts for an image; loading happens in the background.
    virtual const FileFacts& facts(std::wstring_view path, std::wstring_view package = {}) = 0;
    // Icon to draw for an image: its own icon, the package logo, or the generic application icon.
    // Until that is there, one that is blank (so that the text beside it does not move later).
    virtual int icon(std::wstring_view path, std::wstring_view package = {}) = 0;
    // Has the signature verified; it is in FileFacts::sign and signer when it is done.
    virtual void requestSignature(std::wstring_view path, std::wstring_view package = {}) = 0;
};

}   // namespace app
