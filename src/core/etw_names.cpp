#include "core/etw_names.h"

#include "core/resilience.h"

namespace tw {

namespace {

constexpr u32 kHighestId = 0x7FFFFFFF;

// Memory an entry takes besides its characters: the list node, a node in each of the two tables
// and their share of the tables themselves.
constexpr u64 kEntryOverhead = 192;
u64 costOf(size_t characters) {
    return (u64)characters * sizeof(wchar_t) + kEntryOverhead;
}

// How many texts at most are forgotten to make room for one: many more would hold up everyone who
// waits for the tracer's lock.
constexpr size_t kForgetPerName = 64;

}   // namespace

// ================================================================ TraceNames
// What has to fit are the names of the files that are open - some hundred thousand on a busy machine
// - and those of the events that wait to be collected.
u64 TraceNames::limit() {
    constexpr u64 MB = 1024 * 1024;
    switch (budget()) {
        case Budget::Survival: return 6 * MB;
        case Budget::Lean: return 32 * MB;
        case Budget::Normal: return 96 * MB;
        case Budget::Full: return 192 * MB;
    }
    return 32 * MB;
}

void TraceNames::trim(size_t most, u64 allowed) {
    for (; most && bytes_ > allowed && !entries_.empty(); --most) {
        const Entry& oldest = entries_.back();
        byText_.erase(std::wstring_view(oldest.text));
        byId_.erase(oldest.id);
        bytes_ -= costOf(oldest.text.size());
        entries_.pop_back();
    }
}

u32 TraceNames::intern(std::wstring_view text) {
    if (text.empty()) return 0;
    // (events come in runs about one file)
    if (!entries_.empty() && entries_.front().text == text) return entries_.front().id;
    if (auto it = byText_.find(text); it != byText_.end()) {
        entries_.splice(entries_.begin(), entries_, it->second);
        return it->second->id;
    }
    trim(kForgetPerName, limit());
    u32 id = nextId_;
    while (byId_.count(id))
        id = id >= kHighestId ? 1 : id + 1;   // (only once all numbers have been used)
    nextId_ = id >= kHighestId ? 1 : id + 1;
    entries_.push_front(Entry{std::wstring(text), id, containsI(text, L"\\RtBackup\\EtwRT")});
    const auto it = entries_.begin();
    try {
        byText_.emplace(std::wstring_view(it->text), it);
        byId_.emplace(id, it);
    } catch (...) {   // out of memory: as if it had never been entered
        byText_.erase(std::wstring_view(it->text));
        entries_.pop_front();
        throw;
    }
    bytes_ += costOf(it->text.size());
    return id;
}

const std::wstring* TraceNames::find(u32 id) const {
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : &it->second->text;
}

bool TraceNames::use(u32 id) {
    auto it = byId_.find(id);
    if (it == byId_.end()) return false;
    entries_.splice(entries_.begin(), entries_, it->second);
    return true;
}

bool TraceNames::isOwnSpool(u32 id) const {
    auto it = byId_.find(id);
    return it != byId_.end() && it->second->ownSpool;
}

// ================================================================ DevicePaths
std::wstring DevicePaths::toDos(std::wstring_view ntPath) {
    constexpr std::wstring_view kVolume = L"\\Device\\HarddiskVolume";
    if (!startsWithI(ntPath, kVolume)) return ntPathToDos(ntPath);
    const size_t end = std::min(ntPath.find(L'\\', kVolume.size()), ntPath.size());
    const std::wstring_view device = ntPath.substr(0, end), rest = ntPath.substr(end);

    // A letter hardly ever changes; a volume without one may be about to get it.
    constexpr double kLetterHolds = 60, kNoLetterHolds = 5;   // seconds
    constexpr size_t kMostVolumes = 64;
    const double now = monotonicSeconds();
    Volume* volume = nullptr;
    for (Volume& v : volumes_)
        if (equalsI(v.device, device)) volume = &v;
    if (!volume) {
        if (volumes_.size() >= kMostVolumes) volumes_.clear();
        volume = &volumes_.emplace_back();
        volume->device = device;
    }
    if (!volume->asked || now - volume->askedAt > (volume->drive.empty() ? kNoLetterHolds : kLetterHolds)) {
        const std::wstring dos = ntPathToDos(device);
        volume->drive = equalsI(dos, device) ? std::wstring() : dos;
        volume->askedAt = now;
        volume->asked = true;
    }
    std::wstring out = volume->drive.empty() ? std::wstring(device) : volume->drive;
    out += rest;
    return out;
}

}   // namespace tw
