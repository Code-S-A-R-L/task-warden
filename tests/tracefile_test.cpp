// Tests for reading a recorded trace (core/tracefile, core/tracefile_events): two kinds of event into one
// record for each process, and a trace that breaks off. The events are made up in memory. One case has
// Windows write a real file: a trace of this program's own events, in a session that no other program can
// see and that needs no rights, cut short afterwards.
#include "harness.h"
#include "samples.h"

#include "core/etw_session.h"
#include "core/tracefile_events.h"

#include <evntprov.h>
#include <tdh.h>

using namespace tests;
using namespace samples;
using tracefile::LayoutItem;
using tracefile::LifeReader;

namespace {

using Field = tracefile::Field;   // (not the one of samples)

constexpr u64 kSecond = 10'000'000;
constexpr u64 kStart = 134'000'000'000'000'000;   // some day in 2025, as Windows counts
// the kernel's own process events
constexpr GUID kKernelProcess = {0x3d6fa8d0, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};

// An event as Windows hands it to whoever reads a trace.
struct Event {
    Bytes payload;
    EVENT_RECORD record{};
    Event(const GUID& provider, u16 id, u8 opcode, u8 version, u64 time, Bytes data, u32 loggedBy = 0xFFFFFFFF)
        : payload(std::move(data)) {
        record.EventHeader.ProviderId = provider;
        record.EventHeader.Flags = EVENT_HEADER_FLAG_64_BIT_HEADER;
        record.EventHeader.TimeStamp.QuadPart = static_cast<LONGLONG>(time);
        record.EventHeader.ProcessId = loggedBy;
        record.EventHeader.EventDescriptor.Id = id;
        record.EventHeader.EventDescriptor.Opcode = opcode;
        record.EventHeader.EventDescriptor.Version = version;
        cut(payload.size());
    }
    void cut(size_t bytes) {   // the record ends after so many
        payload.resize(bytes);
        payload.shrink_to_fit();
        record.UserData = payload.data();
        record.UserDataLength = static_cast<USHORT>(payload.size());
    }
};
// Of process 4242 (see samples::processEvent).
Event kernelEvent(u8 opcode, u64 time, const wchar_t* commandLine = L"tool.exe --flag", u32 loggedBy = 0xFFFFFFFF) {
    return Event(kKernelProcess, 0, opcode, 4, time, processEvent(4, true, "tool.exe", commandLine), loggedBy);
}
// The same from the documented provider, laid out as this test says (layoutOf).
enum : u16 { ProcessStart = 1, ProcessStop = 2, ProcessRunning = 15 };
Event providerEvent(u16 id, u64 time, u64 created, u32 exitCode = 0, u32 pid = 4242) {
    Bytes b;
    put32(b, pid);
    put(b, &created, sizeof(created));
    put32(b, 17);
    put32(b, 1);
    put32(b, exitCode);
    putWide(b, L"C:\\Folder\\tool.exe");
    return Event(kKernelProcessProvider, id, 0, 3, time, b);
}
bool layoutOf(EVENT_RECORD&, std::vector<LayoutItem>& items) {
    items = {{TDH_INTYPE_UINT32, Field::ProcessId}, {TDH_INTYPE_FILETIME, Field::CreateTime},
             {TDH_INTYPE_UINT32, Field::ParentId},  {TDH_INTYPE_UINT32, Field::SessionId},
             {TDH_INTYPE_UINT32, Field::ExitCode},  {TDH_INTYPE_UNICODESTRING, Field::ImageName}};
    return true;
}

void testFolding() {
    LifeReader reader(layoutOf);
    // A start, told by both; the end, told by both; and once more the same id, a moment later.
    for (Event e :
         {providerEvent(ProcessStart, kStart + 50, kStart), kernelEvent(1, kStart + 200, L"tool.exe --flag", 99),
          kernelEvent(2, kStart + 5 * kSecond), providerEvent(ProcessStop, kStart + 5 * kSecond + 90, 0, 7),
          kernelEvent(1, kStart + 6 * kSecond, L"tool.exe again")}) {
        e.record.UserData = e.payload.data();   // (the copy's own)
        reader.onEvent(e.record);
    }
    std::vector<ProcLife> lives;
    const TraceReading r = reader.finish(ERROR_SUCCESS, {}, lives);
    if (!CHECK(r.error.empty() && r.incomplete.empty() && lives.size() == 3)) return;
    const ProcLife &start = lives[0], &end = lives[1], &again = lives[2];
    // the time the provider gives, to the tick
    CHECK(start.what == ProcLife::What::Start && start.pid == 4242 && start.ppid == 17 && start.time == kStart);
    CHECK(start.imagePath == L"C:\\Folder\\tool.exe" && start.commandLine == L"tool.exe --flag" &&
          start.userSid == L"S-1-5-21-1-2-3-1001" && start.creatorPid == 99);
    CHECK(end.what == ProcLife::What::End && end.time == kStart + 5 * kSecond && end.exitCode == 0xC0000005);
    CHECK(again.what == ProcLife::What::Start && again.commandLine == L"tool.exe again" &&
          again.time == kStart + 6 * kSecond);
}

// The record that was being written when the computer went off: the events before it stand, and it is said
// that there is something missing.
void testBrokenOff() {
    const Event whole = kernelEvent(1, kStart);
    for (const size_t cut : {size_t(0), size_t(1), size_t(8), size_t(31), size_t(35)}) {
        LifeReader reader(layoutOf);
        Event first = kernelEvent(1, kStart), last = kernelEvent(2, kStart + kSecond);
        last.cut(cut);
        reader.onEvent(first.record);
        reader.onEvent(last.record);
        std::vector<ProcLife> lives;
        const TraceReading r = reader.finish(ERROR_FILE_CORRUPT, L"noted before.", lives);
        expect(r.error.empty() && lives.size() == 1 && lives[0].commandLine == L"tool.exe --flag",
               format(L"an end cut after %zu bytes: the start before it stands", cut), r.error);
        expect(r.incomplete.starts_with(L"noted before. ") && r.incomplete.find(L"in part") != std::wstring::npos &&
                   r.incomplete.find(L"1 process events") != std::wstring::npos,
               L"and it is said that something is missing", r.incomplete);
    }
    // Cut anywhere: never more than there was, and nothing is taken for what it is not.
    int wrong = 0;
    for (size_t n = 0; n < whole.payload.size(); ++n) {
        LifeReader reader(layoutOf);
        Event e = kernelEvent(1, kStart);
        e.cut(n);
        reader.onEvent(e.record);
        std::vector<ProcLife> lives;
        const TraceReading r = reader.finish(ERROR_SUCCESS, {}, lives);
        const std::wstring command = L"tool.exe --flag";
        if (lives.empty())
            wrong += r.incomplete.empty();
        else
            wrong += lives.size() != 1 || lives[0].pid != 4242 ||
                     command.compare(0, lives[0].commandLine.size(), lives[0].commandLine) != 0;
    }
    CHECK(wrong == 0);
    for (size_t n = 0; n < providerEvent(ProcessStart, kStart, kStart).payload.size(); ++n) {
        LifeReader reader(layoutOf);
        Event e = providerEvent(ProcessStart, kStart, kStart);
        e.cut(n);
        reader.onEvent(e.record);
        std::vector<ProcLife> lives;
        const TraceReading r = reader.finish(ERROR_SUCCESS, {}, lives);
        wrong += n < 4 ? !lives.empty() || r.incomplete.empty()
                       : lives.size() != 1 || lives[0].pid != 4242 ||
                             !std::wstring(L"C:\\Folder\\tool.exe").starts_with(lives[0].imagePath);
    }
    CHECK(wrong == 0);

    // Nothing at all could be read: that is an error, and not an empty trace.
    LifeReader reader(layoutOf);
    std::vector<ProcLife> lives(3);
    const TraceReading none = reader.finish(ERROR_FILE_CORRUPT, {}, lives);
    CHECK(!none.error.empty() && lives.empty());
    CHECK(tracefile::breaksOff(65536 * 3 + 1, 65536) && tracefile::breaksOff(65535, 65536) &&
          !tracefile::breaksOff(65536 * 3, 65536) && !tracefile::breaksOff(0, 65536) && !tracefile::breaksOff(5, 0));
}

void testOddEvents() {
    int asked = 0;
    LifeReader reader([&asked](EVENT_RECORD&, std::vector<LayoutItem>&) {
        ++asked;
        return false;   // the manifest cannot be had
    });
    for (int i = 0; i < 100; ++i) {
        Event e = providerEvent(ProcessStart, kStart, kStart);
        reader.onEvent(e.record);
    }
    CHECK(asked > 0 && asked < 20);   // not asked for ever
    Event other = providerEvent(3, kStart, kStart), listing = kernelEvent(4, kStart), foreign = kernelEvent(1, kStart),
          narrowOne = kernelEvent(1, kStart), nobody = providerEvent(ProcessStart, kStart, kStart, 0, 0);
    foreign.record.EventHeader.ProviderId.Data1 ^= 1;
    narrowOne.record.EventHeader.Flags = EVENT_HEADER_FLAG_32_BIT_HEADER;
    for (Event* e : {&other, &listing, &foreign, &narrowOne})
        reader.onEvent(e->record);
    reader.lost();
    std::vector<ProcLife> lives;
    const TraceReading r = reader.finish(ERROR_SUCCESS, {}, lives);
    expect(lives.empty() && r.incomplete.find(L"102 process events") != std::wstring::npos,
           L"what cannot be understood is counted, what is about something else is not", r.incomplete);
    LifeReader known(layoutOf);
    known.onEvent(nobody.record);
    known.finish(ERROR_SUCCESS, {}, lives);
    CHECK(lives.empty());   // process 0 neither starts nor ends

    CHECK(tracefile::fieldNamed(L"ProcessID") == Field::ProcessId &&
          tracefile::fieldNamed(L"ImageName") == Field::ImageName &&
          tracefile::fieldNamed(L"processid") == Field::Other && tracefile::fieldNamed(L"") == Field::Other);
}

// The names by which the trace sessions of different copies of the program are told apart. None is started here.
void testSessionNames() {
    std::unordered_set<std::wstring> names;
    for (const OwnSession kind :
         {OwnSession::KernelTrace, OwnSession::NameRundown, OwnSession::BootTrial, OwnSession::BootTrialKernel})
        for (int i = 0; i < 3; ++i) {
            const SessionIdentity id = newSessionIdentity(kind);
            names.insert(id.name);
            expect(!sessionOwnerIsGone(id.name), L"the session of a copy that runs is left alone: " + id.name);
            // The same name of a process that does not exist.
            const std::wstring pid = std::to_wstring(GetCurrentProcessId());
            std::wstring stranger = id.name;
            const size_t at = stranger.rfind(pid);
            if (!CHECK(at != std::wstring::npos)) return;
            stranger.replace(at, pid.size(), std::to_wstring(kNoSuchPid));
            expect(sessionOwnerIsGone(stranger), L"that of one that has gone is not: " + stranger);
        }
    CHECK(names.size() == 12);
    const std::wstring gone = std::to_wstring(kNoSuchPid);
    const std::wstring ours = L"Task Warden Kernel Trace ";
    const std::vector<std::wstring> others{L"NT Kernel Logger",
                                           L"",
                                           L"Somebody's Trace " + gone,
                                           ours,
                                           ours + L"x",
                                           ours + gone + L"x",
                                           ours + gone + L".",
                                           ours + L"99999999999999999999"};
    for (const std::wstring& other : others)
        expect(!sessionOwnerIsGone(other), L"no session of this program: \"" + other + L"\"");
}

// A file that Windows has written: whole, and cut short in the middle of a buffer.
void testFileCutShort() {
    if (!haveDll(L"advapi32.dll") || !haveDll(L"tdh.dll"))
        return skip(L"a trace file cut short", L"this Windows has no tracing interface");
    const TempFolder folder(L"trace");
    const std::wstring file = folder.file(L"own.etl");
    // A provider of this test's own. Only the process that has registered it can start a private session for it.
    GUID provider{0x6b2f0a51, 0x3d1c, 0x4c52, {0x8e, 0x11, 0, 0, 0, 0, 0, 0}};
    const u32 pid = GetCurrentProcessId();
    memcpy(&provider.Data4[4], &pid, sizeof(pid));
    REGHANDLE registered = 0;
    if (EventRegister(&provider, nullptr, nullptr, &registered) != ERROR_SUCCESS)
        return skip(L"a trace file cut short", L"no provider can be registered");
    const ScopeExit unregister{[&] {
        EventUnregister(registered);
    }};
    const std::wstring name = kPrefix + std::to_wstring(pid);
    TraceProperties p;
    p->Wnode.Guid = provider;
    p->BufferSize = 64;
    p->LogFileMode = EVENT_TRACE_FILE_MODE_SEQUENTIAL | EVENT_TRACE_PRIVATE_LOGGER_MODE | EVENT_TRACE_PRIVATE_IN_PROC;
    if (!p.setFile(file)) abandon(L"the path of the temporary folder is too long");
    TRACEHANDLE session = 0;
    if (const ULONG rc = StartTraceW(&session, name.c_str(), p.get()); rc != ERROR_SUCCESS)
        return skip(L"a trace file cut short", L"Windows starts no private session here: " + errorMessage(rc));
    ULONG rc =
        EnableTraceEx2(session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, 0, 0, 0, nullptr);
    const EVENT_DESCRIPTOR descriptor{1, 0, 0, TRACE_LEVEL_INFORMATION, 0, 0, 0};
    std::vector<u8> data(1000, 0x5A);
    for (int i = 0; i < 300 && rc == ERROR_SUCCESS; ++i) {
        EVENT_DATA_DESCRIPTOR part;
        EventDataDescCreate(&part, data.data(), static_cast<ULONG>(data.size()));
        rc = EventWrite(registered, &descriptor, 1, &part);
    }
    TraceProperties ended;
    ended->Wnode.Guid = provider;
    ended->LogFileMode = EVENT_TRACE_PRIVATE_LOGGER_MODE | EVENT_TRACE_PRIVATE_IN_PROC;
    ControlTraceW(session, nullptr, ended.get(), EVENT_TRACE_CONTROL_STOP);
    if (rc != ERROR_SUCCESS || !fileExists(file))
        return skip(L"a trace file cut short", L"nothing was recorded: " + errorMessage(rc));

    std::vector<ProcLife> lives;
    const TraceReading whole = readProcessTrace({file}, lives);
    expect(whole.error.empty() && whole.incomplete.empty() && lives.empty(),
           L"a whole file, with nothing in it about processes", whole.error + L" " + whole.incomplete);
    const std::vector<u8> bytes = readFile(file);
    note(L"%zu bytes were recorded", bytes.size());
    if (!CHECK(bytes.size() > 100'000)) return;
    const std::wstring cut = folder.file(L"cut.etl");
    writeFile(cut, std::vector<u8>(bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(bytes.size() / 2 + 1234)));
    const TraceReading part = readProcessTrace({cut}, lives);
    expect(!part.error.empty() || part.incomplete.find(L"cut.etl breaks off") != std::wstring::npos,
           L"of a file that breaks off it is said that something is missing", part.error + L" " + part.incomplete);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"tracefile_test",
                    {{L"folding", L"two reports of one start or end into one", testFolding},
                     {L"broken-off", L"a trace that ends in the middle of a record", testBrokenOff},
                     {L"odd-events", L"events that cannot be understood, or are about something else", testOddEvents},
                     {L"session-names", L"whose trace session it is, by its name", testSessionNames},
                     {L"file-cut-short", L"a file that Windows has written, cut in the middle", testFileCutShort}});
}
