#include "ui/canvas_images.h"

#include <climits>

namespace ui {

namespace {
// A number is the slot (counted from 1) in the low bits and, above them, how many pictures the
// slot has had before: the number of a picture that is gone matches nothing.
constexpr int kSlotBits = 18, kMaxSlots = (1 << kSlotBits) - 1;
constexpr int kMaxSide = 4096;
}   // namespace

void ImageStore::checkThread() const {
#ifndef NDEBUG
    if (!thread_) thread_ = GetCurrentThreadId();
    if (thread_ == GetCurrentThreadId()) return;
    OutputDebugStringW(L"The image store was used from a second thread.\n");
    __debugbreak();
#endif
}

const ImageStore::Slot* ImageStore::lookUp(int id) const {
    checkThread();
    if (id <= 0) return nullptr;
    const int index = (id & kMaxSlots) - 1;
    return index >= 0 && index < (int)slots_.size() && slots_[(size_t)index].id == id ? &slots_[(size_t)index]
                                                                                      : nullptr;
}

const ImageStore::Image* ImageStore::find(int id) {
    Slot* s = const_cast<Slot*>(lookUp(id));
    if (!s) return nullptr;
    s->lastUsed = ++clock_;
    return &s->image;
}

int ImageStore::add(Image img) {
    checkThread();
    if (img.w <= 0 || img.h <= 0 || img.w > kMaxSide || img.h > kMaxSide) return 0;
    const size_t bytes = (size_t)img.w * (size_t)img.h * 4;
    if (img.bgra.size() < bytes) return 0;
    makeRoom(img.bgra.size());
    if (free_.empty()) {
        if ((int)slots_.size() >= kMaxSlots) return 0;
        // so that release() never has to allocate
        if (free_.capacity() <= slots_.size()) free_.reserve(slots_.size() * 2 + 16);
        slots_.emplace_back();
        slots_.back().nextId = (int)slots_.size();
        free_.push_back((int)slots_.size() - 1);
    }
    Slot& s = slots_[(size_t)free_.back()];
    free_.pop_back();
    s.id = s.nextId;
    s.nextId = s.id > INT_MAX - (1 << kSlotBits) ? (s.id & kMaxSlots) : s.id + (1 << kSlotBits);
    s.lastUsed = ++clock_;
    s.image = std::move(img);
    bytes_ += s.image.bgra.size();
    return s.id;
}

void ImageStore::remove(int id) {
    if (Slot* s = const_cast<Slot*>(lookUp(id))) release(*s);
}

void ImageStore::release(Slot& s) {
    bytes_ -= s.image.bgra.size();
    s.image = Image{};
    s.id = 0;
    free_.push_back((int)(&s - slots_.data()));
}

// Down to three quarters at once, so that this is not done again for the very next picture.
void ImageStore::makeRoom(size_t bytes) {
    if (bytes_ + bytes <= kMaxBytes) return;
    std::vector<Slot*> byAge;
    byAge.reserve(slots_.size());
    for (Slot& s : slots_)
        if (s.id) byAge.push_back(&s);
    std::sort(byAge.begin(), byAge.end(), [](const Slot* a, const Slot* b) { return a->lastUsed < b->lastUsed; });
    for (Slot* s : byAge) {
        if (bytes_ + bytes <= kMaxBytes / 4 * 3) break;
        release(*s);
    }
}

}   // namespace ui
