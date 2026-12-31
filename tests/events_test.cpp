// Tests for core/event_store, core/event_filter and core/filter_words: recorded trace events within a
// fixed amount of memory, and the words typed to find some of them. Everything is made up in memory.
#include "harness.h"

#include "core/event_filter.h"
#include "core/event_store.h"
#include "core/filter_words.h"

using namespace tests;

namespace {

TraceEvent event(u32 pid, EvOp op, EvClass cls, u32 status = 0) {
    TraceEvent e;
    e.pid = pid;
    e.op = op;
    e.cls = cls;
    e.status = status;
    e.path = 777;   // the tracer's own number, which means nothing here
    return e;
}
const TraceEvent kRead = event(12, EvOp::FileRead, EvClass::File);

void fill(EventStore& store, size_t events, const wchar_t* what = L"file") {
    for (size_t i = 0; i < events; ++i)
        store.add(kRead, format(L"C:\\folder\\%s %zu", what, i), L"program.exe");
}

// ---------------------------------------------------------------- the store
void testNumbers() {
    EventStore store;
    CHECK(store.empty() && store.first() == store.next() && !store.find(0) && !store.find(1) && store.bytes() == 0 &&
          store.snapshot().empty());
    fill(store, 5000);   // (more than two chunks)
    const u64 first = store.first();
    CHECK(store.size() == 5000 && store.next() == first + 5000);
    CHECK(!store.find(first - 1) && !store.find(store.next()) && !store.find(~0ull));
    const EventStore::Found one = store.find(first), last = store.find(store.next() - 1);
    CHECK(one && one.path() == L"C:\\folder\\file 0" && one.process() == L"program.exe" && one.event->e.pid == 12 &&
          one.event->e.path == 0);
    CHECK(last && last.path() == L"C:\\folder\\file 4999");
    int wrong = 0;
    for (u64 n = first; n < store.next(); ++n) {
        const EventStore::Found f = store.find(n);
        wrong += !f || f.path() != format(L"C:\\folder\\file %llu", n - first);
    }
    CHECK(wrong == 0);
    // A number is never used again.
    const u64 next = store.next();
    store.clear();
    CHECK(store.empty() && store.first() == next && store.bytes() == 0 && !store.find(next - 1));
    store.add(kRead, L"", L"");
    CHECK(store.first() == next && store.find(next) && store.find(next).path().empty() &&
          store.find(next).process().empty());
}

void testMemory() {
    EventStore store;
    fill(store, 5 * EventStore::kChunkEvents);
    const u64 all = store.bytes(), first = store.first();
    CHECK(store.keepWithin(all) == 0 && store.size() == 5 * EventStore::kChunkEvents);
    // One byte too much: the oldest chunk goes, and no other.
    CHECK(store.keepWithin(all - 1) == EventStore::kChunkEvents && store.first() == first + EventStore::kChunkEvents &&
          store.bytes() < all);
    CHECK(!store.find(first) && store.find(store.first()) && store.find(store.next() - 1));
    const u64 half = all / 2;
    store.keepWithin(half);
    const u64 left = store.bytes();
    expect(left <= half && left + all / 4 > half, L"no more goes than has to",
           format(L"%llu of %llu bytes, asked for %llu", left, all, half));
    store.keepWithin(0);
    expect(store.empty() && store.bytes() == 0, L"with the last event the last byte goes",
           format(L"%llu bytes", store.bytes()));
    // It carries on.
    fill(store, 10);
    CHECK(store.size() == 10 && store.bytes() > 0 && store.find(store.next() - 1).path() == L"C:\\folder\\file 9");

    // A text that two chunks mention outlives the first of them.
    store.clear();
    for (size_t i = 0; i < 2 * EventStore::kChunkEvents; ++i)
        store.add(kRead, i % 100 ? std::wstring(L"often") : format(L"rare %zu", i), L"program.exe");
    CHECK(store.chunks().size() == 2);
    const u64 both = store.bytes();
    CHECK(store.keepWithin(both - 1) == EventStore::kChunkEvents);
    int wrong = 0;
    for (u64 n = store.first(); n < store.next(); ++n) {
        const std::wstring& path = store.find(n).path();
        wrong += path != L"often" && !path.starts_with(L"rare ");
        wrong += store.find(n).process() != L"program.exe";
    }
    CHECK(wrong == 0);
    store.add(kRead, L"often", L"program.exe");
    CHECK(store.find(store.next() - 1).path() == L"often");
}

void testLimits() {
    EventStore store;
    // A text longer than any path is cut, not refused.
    store.add(kRead, std::wstring(40000, L'x'), L"p");
    CHECK(store.find(store.first()).path() == std::wstring(32767, L'x'));
    store.clear();
    for (size_t i = 0; i < EventStore::kMaxEvents + 3000; ++i)
        store.add(kRead, L"the same", L"program.exe");
    const size_t gone = store.keepWithin(~0ull);
    expect(store.size() <= EventStore::kMaxEvents && store.size() + EventStore::kChunkEvents > EventStore::kMaxEvents &&
               gone >= 3000,
           L"half a million events are kept, however little they take", format(L"%zu, %zu went", store.size(), gone));
    // Events with much text make small chunks, so that letting go of one is a small step.
    store.clear();
    for (int i = 0; i < 300; ++i)
        store.add(kRead, std::wstring(20000, static_cast<wchar_t>(L'a' + i % 26)) + std::to_wstring(i), L"p");
    size_t largest = 0;
    for (const auto& chunk : store.chunks())
        largest = std::max(largest, chunk->events.size());
    expect(largest < 100, L"a chunk ends early when it holds much text", format(L"%zu events in one", largest));
    CHECK(eventMemoryLimit() >= (4ull << 20) && eventMemoryLimit() <= (384ull << 20));
}

void testSnapshots() {
    EventStore store;
    fill(store, EventStore::kChunkEvents + 10);
    const EventSnapshot before = store.snapshot();
    CHECK(before.size() == 2 && before[1]->events.size() == 10);
    const auto text = [&] {
        return before[0]->path(before[0]->events[0]) + L"|" + before[1]->path(before[1]->events[9]) +
               std::to_wstring(before[1]->end());
    };
    const std::wstring then = text();
    fill(store, 5000, L"later");
    CHECK(before.size() == 2 && before[1]->events.size() == 10 && text() == then);
    store.keepWithin(0);
    fill(store, 100, L"much later");
    CHECK(before[1]->events.size() == 10 && text() == then);   // it holds what it was given
}

// ---------------------------------------------------------------- words
void testWords() {
    const auto taken = [](const wchar_t* typed) {   // -word for one that is excluded, and where quotes began
        std::wstring s;
        for (const FilterWord& w : filterWords(typed))
            s += (w.exclude ? L"-[" : L"[") + w.text +
                 (w.firstQuoted == FilterWord::kNotQuoted ? L"]" : format(L"]@%zu", w.firstQuoted));
        return s;
    };
    const auto check = [&](const wchar_t* typed, const wchar_t* wanted,
                           const std::source_location& at = std::source_location::current()) {
        expect(taken(typed) == wanted, std::wstring(L"typed: ") + typed, taken(typed) + L", wanted " + wanted, at);
    };
    check(L"", L"");
    check(L"    ", L"");
    check(L"one  two   three ", L"[one][two][three]");
    check(L"-x !y", L"-[x]-[y]");
    check(L"-", L"");   // somebody about to type
    check(L"!", L"");
    check(L"- x", L"[x]");
    check(L"\"two words\" z", L"[two words]@0[z]");
    check(L"-\"two words\"", L"-[two words]@0");
    check(L"\"-k\"", L"[-k]@0");   // in quotes it is a character like any other
    check(L"path:\"a b\"", L"[path:a b]@5");
    check(L"\"never closed", L"[never closed]@0");
    check(L"\"\"", L"");
    check(L"--type=renderer", L"[--type=renderer]");   // a switch on a command line, not "without -type"
    check(L"-\"--type\"", L"-[--type]@0");
    check(L"a-b !a!b", L"[a-b]-[a!b]");
    // A value put in quotes is read back as one word, whatever is in it.
    for (const wchar_t* value : {L"C:\\a b\\x.txt", L"-k", L"--x", L"!", L"a  b"}) {
        const auto words = filterWords(quotedWord(value));
        expect(words.size() == 1 && words[0].text == value && !words[0].exclude,
               std::wstring(L"a value in quotes: ") + value, taken(quotedWord(value).c_str()));
    }
    CHECK(quotedWord(L"a\"longer piece\"b") == L"\"longer piece\"" && quotedWord(L"") == L"\"\"");
}

void testFilter() {
    EventStore store;
    store.add(event(12, EvOp::FileRead, EvClass::File), L"C:\\a b\\x.txt", L"notepad.exe");
    store.add(event(4, EvOp::RegOpenKey, EvClass::Registry, 0xC0000022), L"HKLM\\Software", L"System");
    store.add(event(1234, EvOp::ProcessStart, EvClass::Process, kStatusUnknown), L"C:\\x\\cmd.exe /c dir", L"cmd.exe");
    store.add(event(12, EvOp::TcpConnect, EvClass::Network), L"10.0.0.2:50123 \u2192 1.2.3.4:443", L"notepad.exe");
    const u64 first = store.first();
    const EventSnapshot snap = store.snapshot();
    const auto matching = [&](const std::wstring& typed) {   // counted from 1
        std::vector<u64> numbers;
        EventFilter(typed).select(*snap[0], 0, numbers);
        std::wstring s;
        for (const u64 n : numbers)
            s += std::to_wstring(n - first + 1);
        return s;
    };
    const auto check = [&](const std::wstring& typed, const wchar_t* wanted, bool understood = true,
                           const std::source_location& at = std::source_location::current()) {
        const std::wstring got = matching(typed), problem = EventFilter(typed).problem();
        expect(got == wanted && problem.empty() == understood, L"filter: " + typed,
               L"events " + got + L", wanted " + wanted + L"  " + problem, at);
    };
    check(L"", L"1234");
    CHECK(EventFilter(L"").empty() && EventFilter(L" - ").empty() && !EventFilter(L"x").empty());
    check(L"NOTEPAD", L"14");
    check(L"notepad 443", L"4");
    check(L"443 -notepad", L"");
    check(L"!cmd", L"124");
    check(L"pid:12", L"14");
    check(L"-pid:4", L"134");
    check(L"pid:12x", L"", false);
    check(L"pid:-1", L"", false);
    check(L"pid:4294967296", L"", false);
    check(L"path:\"a b\"", L"1");
    check(L"path:notepad", L"");   // that is a program, not a path
    check(L"proc:cmd", L"3");
    check(L"process:system", L"2");
    check(L"op:registry", L"2");   // a class counts as an operation, when asked for one
    check(L"registry", L"");
    check(L"result:denied", L"2");
    check(L"denied", L"2");
    check(L"nothing:x", L"");   // no such column: looked for as it stands
    check(L"op:", L"");
    check(filterWord(L"path", L"C:\\a b\\x.txt", false), L"1");
    check(filterWord(L"path", L"C:\\a b\\x.txt", true), L"234");

    // From the middle on, for a list that has the beginning already.
    std::vector<u64> numbers{99};
    EventFilter(L"notepad").select(*snap[0], first + 1, numbers);
    CHECK((numbers == std::vector<u64>{99, first + 3}));
    EventFilter().select(*snap[0], first + 4, numbers);
    CHECK(numbers.size() == 2);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"events_test",
                    {{L"numbers", L"every event has a number of its own", testNumbers},
                     {L"memory", L"letting go of the oldest", testMemory},
                     {L"limits", L"long texts, many events", testLimits},
                     {L"snapshots", L"what has been handed out does not change", testSnapshots},
                     {L"words", L"the words of a filter box", testWords},
                     {L"filter", L"which events a filter finds", testFilter}});
}
