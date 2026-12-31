// The pictures the program draws (program icons, mostly), by number. UI thread only.
#pragma once

#include <vector>

#include "core/fileinfo_pixels.h"
#include "ui/base.h"

namespace ui {

// Whoever adds a picture owns it and gives it back with remove(). The store also keeps an eye on
// the total: beyond kMaxBytes the pictures drawn longest ago go, so a program that runs for weeks
// and sees thousands of executables does not hold on to all their icons. The number of a picture that
// is gone does not show some other picture: it draws nothing, and contains() says so.
class ImageStore {
public:
    static constexpr size_t kMaxBytes = 16u << 20;   // a thousand icons at 400% display scale, sixteen thousand at 100%

    using Image = tw::PixelImage;

    int add(Image img);    // returns its number (>= 1), or 0 when it is no picture
    void remove(int id);   // unknown numbers and 0 are ignored
    bool contains(int id) const { return lookUp(id) != nullptr; }
    // For drawing; counts as use. Valid until the next add() or remove().
    const Image* find(int id);

private:
    struct Slot {
        int id = 0;   // 0: free
        int nextId = 0;
        u64 lastUsed = 0;
        Image image;
    };
    const Slot* lookUp(int id) const;
    void release(Slot& s);
    void makeRoom(size_t bytes);
    void checkThread() const;   // debug builds stop when a second thread uses the store

    std::vector<Slot> slots_;
    std::vector<int> free_;   // indices of free slots
    size_t bytes_ = 0;
    u64 clock_ = 0;
    mutable DWORD thread_ = 0;   // the first to use it (for checkThread)
};

}   // namespace ui
