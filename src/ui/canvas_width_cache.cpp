#include "ui/canvas_width_cache.h"

#include <new>

namespace ui {

namespace {
constexpr size_t kFirstSlots = 256, kMostSlots = 8192;   // per generation; half of them can be in use
constexpr size_t kMostChars = 128 * 1024;                // per generation
constexpr size_t kProbes = 16;                           // how far from its place an entry is looked for
size_t home(u64 key, size_t slots) {
    return (size_t)(key ^ (key >> 32)) & (slots - 1);
}
}   // namespace

const WidthCache::Entry* WidthCache::Generation::find(std::wstring_view s, Font f, u64 key) const {
    if (slots.empty()) return nullptr;
    const size_t mask = slots.size() - 1;
    size_t i = home(key, slots.size());
    for (size_t n = 0; n < kProbes; ++n, i = (i + 1) & mask) {
        const Entry& e = slots[i];
        if (!e.length) return nullptr;
        if (e.key == key && e.font == f && e.length == s.size() &&
            s == std::wstring_view(chars.data() + e.at, e.length))
            return &e;
    }
    return nullptr;
}

// With every place near its own taken (many texts made to have the same checksum) the entry takes
// the first of them: one text is forgotten, the search stays short.
void WidthCache::Generation::place(const Entry& e) {
    const size_t mask = slots.size() - 1, first = home(e.key, slots.size());
    size_t i = first;
    for (size_t n = 0; n < kProbes; ++n, i = (i + 1) & mask) {
        if (slots[i].length) continue;
        slots[i] = e;
        ++count;
        return;
    }
    slots[first] = e;
}

void WidthCache::Generation::empty() {
    std::fill(slots.begin(), slots.end(), Entry{});
    chars.clear();
    count = 0;
}

bool WidthCache::find(std::wstring_view s, Font f, u64 key, float& width) {
    if (const Entry* e = now_.find(s, f, key)) {
        width = e->width;
        return true;
    }
    if (const Entry* e = before_.find(s, f, key)) {
        width = e->width;
        add(s, f, key, width);   // in use: it survives the next clear-out
        return true;
    }
    return false;
}

void WidthCache::add(std::wstring_view s, Font f, u64 key, float width) noexcept {
    if (s.empty() || s.size() > 0xFFFF) return;
    try {
        insert(s, f, key, width);
    } catch (const std::bad_alloc&) {
        clear();
    }
}

void WidthCache::insert(std::wstring_view s, Font f, u64 key, float width) {
    if (now_.chars.size() + s.size() > kMostChars || now_.count * 2 >= kMostSlots) turnOver();
    if (now_.slots.empty()) {
        now_.slots.resize(kFirstSlots);
    } else if (now_.count * 2 >= now_.slots.size()) {
        std::vector<Entry> old(now_.slots.size() * 2);
        old.swap(now_.slots);
        now_.count = 0;
        for (const Entry& e : old)
            if (e.length) now_.place(e);
    }
    Entry e;
    e.key = key;
    e.at = (u32)now_.chars.size();
    e.length = (u16)s.size();
    e.font = f;
    e.width = width;
    now_.chars.append(s);
    now_.place(e);
}

// What has been asked for lately becomes the older half; the older half goes.
void WidthCache::turnOver() {
    std::swap(now_, before_);
    now_.empty();
}

void WidthCache::clear() {
    now_.empty();
    before_.empty();
}

}   // namespace ui
