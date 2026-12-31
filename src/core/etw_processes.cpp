#include "core/etw_processes.h"

#include "core/etw_parse.h"

namespace tw {

namespace {

constexpr size_t kGoneKept = 512;   // for whoever asks late: the history, a page that shows events
// more than any machine runs; what is over it are ends that were never reported
constexpr size_t kMostPresent = 16384;
constexpr u8 kImagesToLookAt = 8;

}   // namespace

TracedProcesses::Process& TracedProcesses::enter(u32 pid, u64 when) {
    if (present_.size() >= kMostPresent) {
        // The half nothing has been heard of for longest goes.
        std::vector<u64> seen;
        seen.reserve(present_.size());
        for (const auto& [id, p] : present_)
            seen.push_back(p.lastSeen);
        const auto middle = seen.begin() + (ptrdiff_t)(seen.size() / 2);
        std::nth_element(seen.begin(), middle, seen.end());
        const u64 limit = *middle;
        std::erase_if(present_, [&](const auto& entry) { return entry.second.lastSeen <= limit; });
    }
    Process& p = present_[pid];
    p = Process{};
    p.pid = pid;
    if (!++lastSerial_) ++lastSerial_;
    p.serial = lastSerial_;
    p.firstSeen = p.lastSeen = when;
    return p;
}

void TracedProcesses::retire(std::unordered_map<u32, Process>::iterator it, u64 when) {
    Process& p = it->second;
    p.ended = std::max(when, p.started);
    gone_.push_back(std::move(p));
    present_.erase(it);
    if (gone_.size() > kGoneKept) gone_.pop_front();
}

void TracedProcesses::start(u32 pid, u64 when, const std::wstring& name) {
    if (auto it = present_.find(pid); it != present_.end()) {
        // Listed as running and reported as started: it began while the list was being made.
        if (it->second.listed && it->second.started && sameStart(it->second.started, when)) {
            it->second.imagesToLookAt = kImagesToLookAt;
            return;
        }
        // The end of the previous owner of the id was not reported. All that is known is that it
        // was after the last that was heard of it.
        retire(it, it->second.lastSeen);
    }
    Process& p = enter(pid, when);
    p.started = when;
    p.name = name;
    p.imagesToLookAt = kImagesToLookAt;
}

void TracedProcesses::running(u32 pid, u64 created, u64 when, const std::wstring& name) {
    if (auto it = present_.find(pid); it != present_.end()) {
        // It was reported as started, or did something, before its turn in the list came.
        Process& p = it->second;
        p.listed = true;
        if (!p.started) p.started = created;
        if (p.name.empty()) p.name = name;
        return;
    }
    Process& p = enter(pid, when);
    p.started = created;
    p.listed = true;
    p.name = name;
}

void TracedProcesses::end(u32 pid, u64 when) {
    if (auto it = present_.find(pid); it != present_.end()) retire(it, when);
}

bool TracedProcesses::wantsImage(u32 pid) const {
    auto it = present_.find(pid);
    return it != present_.end() && it->second.imagesToLookAt && it->second.image.empty();
}

void TracedProcesses::image(u32 pid, const std::wstring& path) {
    auto it = present_.find(pid);
    if (it == present_.end() || !it->second.imagesToLookAt || !it->second.image.empty()) return;
    Process& p = it->second;
    --p.imagesToLookAt;
    // A process without a name to compare with has not been seen starting: then nothing says that
    // these are its first images, and none is taken.
    if (!p.name.empty() && etwparse::sameProgram(path, p.name)) p.image = path;
}

TraceIo& TracedProcesses::io(u32 pid, u64 when) {
    if (auto it = present_.find(pid); it != present_.end()) {
        it->second.lastSeen = std::max(it->second.lastSeen, when);
        return it->second.io;
    }
    // What a process has set going can still be finished right after it has ended.
    for (auto it = gone_.rbegin(); it != gone_.rend(); ++it)
        if (it->pid == pid && (when <= it->ended || sameStart(when, it->ended))) return it->io;
    return enter(pid, when).io;   // its start was not reported
}

u32 TracedProcesses::serialOf(u32 pid) const {
    auto it = present_.find(pid);
    return it == present_.end() ? 0 : it->second.serial;
}

const TracedProcesses::Process* TracedProcesses::at(u32 pid, u64 when) const {
    // In this order: the one that was running then; the one that started just after (a process is
    // created a moment before the event that says so); the one that had ended just before.
    const Process* started = nullptr;
    const Process* ended = nullptr;
    u64 startedAt = 0;
    const auto look = [&](const Process& p) {
        if (p.pid != pid) return false;
        // One that was listed has been there since before the trace, whatever is known of its start;
        // one nobody announced has been there since something was heard of it.
        const u64 from = p.started ? p.started : p.listed ? 0 : p.firstSeen;
        if (when < from) {
            if (sameStart(from, when) && (!started || from < startedAt)) {
                started = &p;
                startedAt = from;
            }
        } else if (p.ended && when > p.ended) {
            if (sameStart(when, p.ended) && (!ended || p.ended > ended->ended)) ended = &p;
        } else {
            return true;
        }
        return false;
    };
    if (auto it = present_.find(pid); it != present_.end() && look(it->second)) return &it->second;
    for (auto it = gone_.rbegin(); it != gone_.rend(); ++it)
        if (look(*it)) return &*it;
    return started ? started : ended;
}

}   // namespace tw
