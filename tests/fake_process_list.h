// The kernel's process list (see nt::ProcessWalk in core/nt.h), made by hand: for tests of what reads
// it and of the rules that go by it.
#pragma once

#include "harness.h"

#include "core/nt.h"

namespace tests {

// Entries as the kernel writes them: the process, its threads, its name, and how far it is to the next one.
class FakeList {
public:
    static constexpr size_t kEntry = sizeof(nt::SystemProcessInfo), kThread = sizeof(nt::SystemThreadInfo);

    FakeList() = default;
    FakeList(const FakeList&) = delete;   // (the names are found by their address)
    FakeList& operator=(const FakeList&) = delete;

    // Returns where the entry begins.
    size_t add(u32 pid, u32 threads, std::wstring_view name, u32 session = 0, i64 created = 0) {
        const size_t at = used_, text = at + kEntry + threads * kThread,
                     end = (text + (name.size() + 1) * sizeof(wchar_t) + 7) / 8 * 8;
        if (end > sizeof(room_)) abandon(L"the made-up process list is too small");
        if (last_ != kNone) entry(last_).NextEntryOffset = static_cast<ULONG>(at - last_);
        nt::SystemProcessInfo& p = entry(at);
        p.NumberOfThreads = threads;
        p.UniqueProcessId = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(pid));
        p.SessionId = session;
        p.CreateTime.QuadPart = created;
        wchar_t* const chars = reinterpret_cast<wchar_t*>(bytes() + text);
        memcpy(chars, name.data(), name.size() * sizeof(wchar_t));
        p.ImageName = {static_cast<USHORT>(name.size() * sizeof(wchar_t)),
                       static_cast<USHORT>((name.size() + 1) * sizeof(wchar_t)), chars};
        last_ = at;
        used_ = end;
        return at;
    }
    nt::SystemProcessInfo& entry(size_t at) { return *reinterpret_cast<nt::SystemProcessInfo*>(bytes() + at); }
    nt::SystemThreadInfo& thread(size_t at, size_t i) {
        return reinterpret_cast<nt::SystemThreadInfo*>(bytes() + at + kEntry)[i];
    }
    // The same list in another place, as the kernel would have written it there: the names point into it.
    void copyTo(std::vector<u8>& out) {
        out.assign(bytes(), bytes() + used_);
        for (size_t at = 0; at + kEntry <= used_;) {
            auto& p = *reinterpret_cast<nt::SystemProcessInfo*>(out.data() + at);
            p.ImageName.Buffer =
                reinterpret_cast<PWSTR>(out.data() + (reinterpret_cast<const u8*>(p.ImageName.Buffer) - bytes()));
            if (!p.NextEntryOffset) break;
            at += p.NextEntryOffset;
        }
    }
    u8* bytes() { return reinterpret_cast<u8*>(room_); }
    size_t size() const { return used_; }
    nt::ProcessWalk walk() { return nt::ProcessWalk(bytes(), used_, nt::SystemProcessInformation); }

private:
    static constexpr size_t kNone = ~size_t(0);
    u64 room_[1024] = {};
    size_t used_ = 0, last_ = kNone;
};

}   // namespace tests
