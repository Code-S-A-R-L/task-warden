// The widths of texts measured before. A page asks for hundreds of them in every frame, nearly all
// the same as in the frame before.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "ui/base.h"

namespace ui {

// The texts are kept along with their widths and compared: equal checksums alone would let one
// program choose a window title that borrows the width of another text. Everything lives in two
// flat blocks of memory that are reused, so a new text costs no allocation of its own. When there
// are too many, those not asked for since the last clear-out go.
class WidthCache {
public:
    static u64 keyOf(std::wstring_view s, Font f) { return std::hash<std::wstring_view>{}(s) * 31 + (u64)f; }
    bool find(std::wstring_view s, Font f, u64 key, float& width);
    // Never throws: without memory for it the width is just not remembered.
    void add(std::wstring_view s, Font f, u64 key, float width) noexcept;
    void clear();

private:
    struct Entry {
        u64 key = 0;
        u32 at = 0;       // where the text starts in `chars`
        u16 length = 0;   // 0: free (nobody asks for the width of nothing)
        Font font = Font::Body;
        float width = 0;
    };
    struct Generation {
        std::vector<Entry> slots;   // a power of two, at most half full
        std::wstring chars;
        size_t count = 0;
        const Entry* find(std::wstring_view s, Font f, u64 key) const;
        void place(const Entry& e);
        void empty();
    };
    void insert(std::wstring_view s, Font f, u64 key, float width);
    void turnOver();

    Generation now_, before_;
};

}   // namespace ui
