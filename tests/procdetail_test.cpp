// Tests for core/procdetail: what can be found out about one process - handles, modules, environment,
// token, windows, job, who has a file open, what a thread waits for - and closing a handle in it.
//
// The process that is looked at, and the only one a handle is ever closed in, is this program
// again, started in the role of a helper (see helperMain) and ended with the test. Processes of
// Windows are read from, never changed. tools\dev\coreprobe.cpp prints the same facts about any process.
#include "fake_process_list.h"
#include "harness.h"

#include "core/procdetail.h"
#include "core/procdetail_names.h"

#include <intrin.h>
#include <psapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include <set>

using namespace tests;

namespace {

u64 createdAt(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? fileTimeToU64(created) : 0;
}
ProcRef self() {
    return ProcRef(GetCurrentProcessId(), createdAt(GetCurrentProcess()));
}

// ---------------------------------------------------------------- the helper process
struct HelperInfo {
    u64 file = 0;             // its handles: a file it has for itself alone,
    u64 busyPipe = 0;         // a pipe with a thread of its own waiting in it,
    u64 protectedEvent = 0;   // and an event that is protected from being closed
};
std::wstring objectName(const std::wstring& tag, const wchar_t* what) {
    return std::wstring(kPrefix) + tag + L"_" + what;
}

// helper <file> <tag>: opens these things, says where they are, and waits to be told to go.
int helperMain(const std::wstring& file, const std::wstring& tag) {
    const HANDLE f = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    const std::wstring pipe = L"\\\\.\\pipe\\" + objectName(tag, L"pipe");
    const HANDLE server =
        CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                         4096, 4096, 0, nullptr);
    const HANDLE client =
        CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE || server == INVALID_HANDLE_VALUE || client == INVALID_HANDLE_VALUE) return 10;
    // A read that does not come back: asking for the name of this handle can hang inside the kernel.
    std::thread([server] {
        char b[16];
        DWORD n = 0;
        ReadFile(server, b, sizeof(b), &n, nullptr);
    }).detach();
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, objectName(tag, L"protected").c_str());
    if (!event || !SetHandleInformation(event, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE))
        return 11;
    const HANDLE section = OpenFileMappingW(FILE_MAP_WRITE, FALSE, objectName(tag, L"info").c_str());
    auto* info =
        section ? static_cast<HelperInfo*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(HelperInfo))) : nullptr;
    const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, objectName(tag, L"ready").c_str());
    const HANDLE quit = OpenEventW(SYNCHRONIZE, FALSE, objectName(tag, L"quit").c_str());
    if (!info || !ready || !quit) return 12;
    info->file = reinterpret_cast<ULONG_PTR>(f);
    info->busyPipe = reinterpret_cast<ULONG_PTR>(server);
    info->protectedEvent = reinterpret_cast<ULONG_PTR>(event);
    Sleep(150);   // the reader gets into its read
    SetEvent(ready);
    WaitForSingleObject(quit, 120000);
    ExitProcess(0);
}

class Helper {
public:
    explicit Helper(const TempFolder& folder, SECURITY_ATTRIBUTES* security = nullptr) {
        static std::atomic<int> serial{0};
        tag_ = format(L"%lu_%d_", GetCurrentProcessId(), ++serial) + randomTail();
        file = folder.file(L"helper " + tag_ + L".bin");
        section_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(HelperInfo),
                                          objectName(tag_, L"info").c_str()));
        ready_.reset(CreateEventW(nullptr, TRUE, FALSE, objectName(tag_, L"ready").c_str()));
        quit_.reset(CreateEventW(nullptr, TRUE, FALSE, objectName(tag_, L"quit").c_str()));
        if (!section_ || !ready_ || !quit_) abandon(L"no objects to talk to a helper: " + errorMessage(GetLastError()));
        ChildOptions options;
        options.folder = folder.path();
        options.security = security;
        process.start(exePath(), L"helper \"" + file + L"\" " + tag_, options);
        const HANDLE either[] = {ready_.get(), process.handle()};
        if (WaitForMultipleObjects(2, either, FALSE, 60000) != WAIT_OBJECT_0)
            abandon(format(L"the helper did not get ready (exit code %lu)", process.exitCode()));
        const void* view = MapViewOfFile(section_.get(), FILE_MAP_READ, 0, 0, sizeof(HelperInfo));
        if (!view) abandon(L"the helper's answer cannot be read: " + errorMessage(GetLastError()));
        memcpy(&info, view, sizeof(info));
        UnmapViewOfFile(view);
    }
    // Lets it end by itself.
    bool quit() {
        SetEvent(quit_.get());
        return process.waitForEnd(20000);
    }
    std::wstring protectedName() const { return objectName(tag_, L"protected"); }
    std::wstring pipeName() const { return objectName(tag_, L"pipe"); }
    HandleQuery query(bool namedOnly = true) const {
        HandleQuery q;
        q.pid = process.pid();
        q.created = process.created();
        q.namedOnly = namedOnly;
        return q;
    }

    std::wstring file;
    HelperInfo info;
    Child process;

private:
    static std::wstring randomTail() {
        return format(L"%llx", static_cast<unsigned long long>(nowFileTime() & 0xFFFFFF));
    }

    std::wstring tag_;
    Handle section_, ready_, quit_;
};

std::vector<HandleInfo> handlesOf(const Helper& helper, bool namedOnly = true) {
    std::vector<HandleInfo> out;
    const InspectResult r = enumHandles(helper.query(namedOnly), out);
    expect(r.ok(), L"the helper's handles can be listed", r.message);
    return out;
}
const HandleInfo* find(const std::vector<HandleInfo>& handles, u64 value) {
    const auto it =
        std::find_if(handles.begin(), handles.end(), [&](const HandleInfo& h) { return h.handle == value; });
    return it == handles.end() ? nullptr : &*it;
}
bool isLocked(const std::wstring& file) {
    const Handle h(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, 0, nullptr));
    return !h && GetLastError() == ERROR_SHARING_VIOLATION;
}

// ---------------------------------------------------------------- handles
void testHandles() {
    const TempFolder folder(L"handles");
    Helper helper(folder);
    const auto named = handlesOf(helper), all = handlesOf(helper, false);
    note(L"%zu handles, %zu of them with a name", all.size(), named.size());
    const HandleInfo *file = find(named, helper.info.file), *event = find(named, helper.info.protectedEvent);
    if (CHECK(file)) {
        expect(file->type == L"File" && equalsI(file->name, helper.file),
               L"the file it has open is listed with its path", file->type + L" " + file->name);
        CHECK(file->pid == helper.process.pid() && file->owner().created == helper.process.created() &&
              file->access != 0 && file->typeIndex != 0);
    }
    if (CHECK(event))
        expect(event->type == L"Event" && endsWithI(event->name, helper.protectedName()),
               L"its event is listed with its name", event->type + L" " + event->name);
    CHECK(std::none_of(named.begin(), named.end(), [](const HandleInfo& h) { return h.name.empty(); }));
    CHECK(all.size() > named.size() &&
          std::all_of(named.begin(), named.end(), [&](const HandleInfo& h) { return find(all, h.handle) != nullptr; }));

    HandleQuery q = helper.query();
    q.nameContains = toLower(baseName(helper.file)).substr(0, 20);
    std::vector<HandleInfo> found;
    CHECK(enumHandles(q, found).ok() && !found.empty() &&
          std::all_of(found.begin(), found.end(),
                      [&](const HandleInfo& h) { return containsI(h.name, q.nameContains); }));

    // Its number with another age is another process, which this one is not.
    q = helper.query();
    q.created -= 1;
    const InspectResult gone = enumHandles(q, found);
    expect(gone.failure == InspectFailure::Exited && found.empty() && !gone.message.empty(),
           L"nothing is listed for a process that had this number before", gone.message);
}

// The search through all processes: for the file, by a part of its name.
void testSearch() {
    const TempFolder folder(L"search");
    Helper helper(folder);
    HandleQuery q;
    std::wstring part = baseName(helper.file);
    for (wchar_t& c : part)
        if (c >= L'a' && c <= L'z') c -= 32;
    q.nameContains = part;
    size_t last = 0, total = 0;
    bool forward = true;
    q.progress = [&](size_t done, size_t of) {
        forward &= done >= last && done <= of;
        last = done;
        total = of;
    };
    std::vector<HandleInfo> found;
    const double t0 = monotonicSeconds();
    const InspectResult r = enumHandles(q, found);
    note(L"%zu handles of all processes looked at in %.1f s", total, monotonicSeconds() - t0);
    expect(r.ok() && forward && total > 0, L"all processes can be searched", r.message);
    CHECK(std::any_of(found.begin(), found.end(), [&](const HandleInfo& h) {
        return h.pid == helper.process.pid() && h.handle == helper.info.file && equalsI(h.name, helper.file);
    }));

    bool asked = false;
    HandleQuery stop;
    stop.cancelled = [&] {
        return asked = true;
    };
    const InspectResult cancelled = enumHandles(stop, found);
    expect(asked && cancelled.failure == InspectFailure::Cancelled && found.empty(), L"a search can be stopped",
           cancelled.message);
}

// Threads of this process that run code of this program. (Windows starts and ends threads of its own
// in every process, as it sees fit: those begin inside a library.)
size_t ownThreads() {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    constexpr int kStartAddress = 9;   // ThreadQuerySetWin32StartAddress
    MODULEINFO program{};
    if (!query || !K32GetModuleInformation(GetCurrentProcess(), GetModuleHandleW(nullptr), &program, sizeof(program)))
        abandon(L"the threads of this program cannot be counted");
    const auto from = reinterpret_cast<ULONG_PTR>(program.lpBaseOfDll), to = from + program.SizeOfImage;
    const Handle all(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    THREADENTRY32 t{};
    t.dwSize = sizeof(t);
    size_t count = 0;
    for (BOOL more = all && Thread32First(all.get(), &t); more; more = Thread32Next(all.get(), &t)) {
        if (t.th32OwnerProcessID != GetCurrentProcessId()) continue;
        const Handle thread(OpenThread(THREAD_QUERY_INFORMATION, FALSE, t.th32ThreadID));
        ULONG_PTR start = 0;
        if (thread && WaitForSingleObject(thread.get(), 0) != WAIT_OBJECT_0 &&
            query(thread.get(), kStartAddress, &start, sizeof(start), nullptr) >= 0)
            count += start >= from && start < to;
    }
    return count;
}

// A handle whose name cannot be asked for without hanging costs one thread, however often it is
// asked, and that thread ends once the kernel answers (here: when the helper goes).
void testHungHandle() {
    const TempFolder folder(L"hung");
    Helper helper(folder);
    const size_t before = ownThreads();
    std::vector<HandleInfo> handles;
    const InspectResult first = enumHandles(helper.query(), handles);
    expect(first.ok(), L"a process with such a handle can be listed", first.message);
    const HandleInfo* pipe = find(handles, helper.info.busyPipe);
    note(L"the busy pipe: %s", pipe ? L"its name could be asked for on this Windows" : L"no name, its question hangs");
    expect(pipe || !first.incomplete.empty(), L"a name that is missing is said to be missing", first.incomplete);
    const auto idlePipe = std::count_if(handles.begin(), handles.end(),
                                        [&](const HandleInfo& h) { return containsI(h.name, helper.pipeName()); });
    CHECK(idlePipe >= 1);   // the other end answers
    CHECK(eventually([&] { return ownThreads() <= before + 1; }));
    for (int i = 0; i < 20; ++i)
        enumHandles(helper.query(), handles);
    expect(eventually([&] { return ownThreads() <= before + 1; }),
           L"asking again and again leaves no more than one thread behind",
           format(L"%zu threads, %zu before", ownThreads(), before));
    CHECK(helper.quit());
    expect(eventually([&] { return ownThreads() <= before; }, 60000), L"and that one ends with what it hung on",
           format(L"%zu threads, %zu before", ownThreads(), before));
}

// ---------------------------------------------------------------- questions that hang on purpose
// The scan is given a question of the test's own: about one file it does not come back until it is told
// to, or until a time is up. The question is a plain function, so what it needs to know lies here.
struct Hang {
    FILE_ID_INFO file{};
    Handle answer{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<DWORD> limitMs{60000};
    std::atomic<int> asked{0}, inside{0};
};
Hang& hang() {
    static Hang h;
    return h;
}
LONG askSlowly(HANDLE handle, std::vector<u8>& buffer) {
    Hang& h = hang();
    FILE_ID_INFO id{};
    if (GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id)) && !memcmp(&id, &h.file, sizeof(id))) {
        ++h.asked;
        ++h.inside;
        WaitForSingleObject(h.answer.get(), h.limitMs);
        --h.inside;
    }
    return procdetail::queryObjectName(handle, buffer);
}

// A file that this program has open once, and the scan of this program's own handles with that question.
class SlowFile {
public:
    explicit SlowFile(const TempFolder& folder)
        : path(folder.file(L"slow.bin")), file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        Hang& h = hang();
        if (!file || !h.answer || !GetFileInformationByHandleEx(file.get(), FileIdInfo, &h.file, sizeof(h.file)))
            abandon(L"no file to ask about: " + errorMessage(GetLastError()));
        ResetEvent(h.answer.get());
        h.limitMs = 60000;
        h.asked = 0;
    }
    ~SlowFile() {
        SetEvent(hang().answer.get());
        eventually([] { return hang().inside == 0; });
    }
    const HandleInfo* in(const std::vector<HandleInfo>& handles) const {
        return find(handles, reinterpret_cast<ULONG_PTR>(file.get()));
    }

    const std::wstring path;
    const Handle file;
};
procdetail::HandleScanParts freshParts() {
    procdetail::HandleScanParts parts{std::make_shared<procdetail::TypeTable>(),
                                      std::make_shared<procdetail::HungRegistry>()};
    parts.query = &askSlowly;
    return parts;
}
InspectResult scanSelf(const procdetail::HandleScanParts& parts, std::vector<HandleInfo>& out) {
    HandleQuery q;
    q.pid = GetCurrentProcessId();
    q.created = self().created;
    q.namedOnly = false;
    return procdetail::enumHandlesWith(parts, q, out);
}

// These two cases count the questions that hang, in a scan of this very process. A case before them that
// has left one hanging has also left its duplicate of that handle here, where such a scan finds it and
// asks about it again (the program's own scans know their duplicates; the set of parts made here does
// not). So they come first in the list of cases, and say so when they are run after such a case.
bool nothingHangsYet() {
    if (procdetail::sharedScanParts().hung->size() == 0) return true;
    skip(L"counting the questions that hang",
         L"an earlier case has left some hanging in this process: run this case by its name");
    return false;
}

void testHungQuestion() {
    if (!nothingHangsYet()) return;
    const TempFolder folder(L"hung question");
    const SlowFile slow(folder);
    const procdetail::HandleScanParts parts = freshParts();
    std::vector<HandleInfo> handles;
    const double t0 = monotonicSeconds();
    InspectResult r = scanSelf(parts, handles);
    const double took = monotonicSeconds() - t0;
    const HandleInfo* it = slow.in(handles);
    expect(r.ok() && !r.incomplete.empty() && it && it->name.empty(),
           L"a scan ends without the answer, and says that a name is missing", r.message + r.incomplete);
    expect(took < 30, L"long before the answer comes", format(L"%.2f s", took));
    expect(hang().asked == 1 && parts.hung->size() == 1, L"the question was asked once, and is known to hang",
           format(L"asked %d times, %zu known to hang, %d inside", hang().asked.load(), parts.hung->size(),
                  hang().inside.load()));
    for (int i = 0; i < 5; ++i)
        r = scanSelf(parts, handles);
    it = slow.in(handles);
    expect(hang().asked == 1 && r.ok() && !r.incomplete.empty() && it && it->name.empty(),
           L"later scans do not ask again while the first question hangs",
           format(L"asked %d times", hang().asked.load()));
    // The answer comes after all.
    SetEvent(hang().answer.get());
    expect(eventually([&] { return parts.hung->size() == 0 && hang().inside == 0; }),
           L"with the answer, nothing hangs any more",
           format(L"%zu known to hang, %d inside", parts.hung->size(), hang().inside.load()));
    r = scanSelf(parts, handles);
    it = slow.in(handles);
    expect(r.ok() && it && equalsI(it->name, slow.path), L"and from then on the name is there",
           it ? it->name : L"the handle is not listed");
}

void testSlowQuestion() {
    if (!nothingHangsYet()) return;
    const TempFolder folder(L"slow question");
    const SlowFile slow(folder);
    // Slower than a scan waits at once, much quicker than what counts as hung. (Not told to answer: the time runs out.)
    hang().limitMs = 100;
    procdetail::HandleScanParts parts = freshParts();
    parts.timings.hungAfter = parts.timings.proneHungAfter = 60;
    std::vector<HandleInfo> handles;
    const InspectResult r = scanSelf(parts, handles);
    const HandleInfo* it = slow.in(handles);
    expect(r.ok() && r.incomplete.empty() && it && equalsI(it->name, slow.path),
           L"an answer that is late arrives all the same",
           r.message + r.incomplete + (it ? it->name : L"the handle is not listed"));
    // Two scans at the same time: the second waits for what the first has asked, and gets the name as well.
    std::atomic<int> named{0};
    std::vector<std::thread> scans;
    for (int i = 0; i < 2; ++i)
        scans.emplace_back([&] {
            std::vector<HandleInfo> found;
            if (!scanSelf(parts, found).ok()) return;
            const HandleInfo* own = slow.in(found);
            named += own && equalsI(own->name, slow.path);
        });
    for (std::thread& t : scans)
        t.join();
    expect(named == 2, L"two scans at once both get the name", format(L"%d did", named.load()));

    // With as many stuck questions as are allowed, no file is asked about: here that is none at all.
    procdetail::HandleScanParts strict = freshParts();
    strict.timings.maxStuck = 0;
    hang().asked = 0;
    const InspectResult none = scanSelf(strict, handles);
    it = slow.in(handles);
    expect(none.ok() && !none.incomplete.empty() && it && it->name.empty() && hang().asked == 0,
           L"with too many stuck, no file is asked about, and that is said", none.message + none.incomplete);
}

// ---------------------------------------------------------------- the kernel's process list, made by hand
// The ids, numbers of threads and names that a walk over the first `size` bytes gives, and whether it
// called the list damaged.
std::wstring walked(FakeList& list, size_t size, bool& damaged) {
    nt::ProcessWalk w(list.bytes(), size, nt::SystemProcessInformation);
    std::wstring seen;
    while (const nt::SystemProcessInfo* p = w.next()) {
        seen += format(L"%u:%zu:", static_cast<u32>(reinterpret_cast<ULONG_PTR>(p->UniqueProcessId)), w.threadCount()) +
                std::wstring(w.imageName()) + L" ";
        if (w.thread(w.threadCount()) || (w.threadCount() && !w.thread(w.threadCount() - 1))) seen += L"(threads) ";
        if (seen.size() > 1000) break;
    }
    if (w.next()) seen += L"(goes on)";
    damaged = w.damaged();
    return seen;
}

void testProcessWalk() {
    bool damaged = false;
    const auto check = [&](FakeList& list, size_t size, const wchar_t* wanted, bool isDamaged, const wchar_t* what,
                           const std::source_location& at = std::source_location::current()) {
        const std::wstring seen = walked(list, size, damaged);
        expect(seen == wanted && damaged == isDamaged, what, seen + (damaged ? L"damaged" : L"whole"), at);
    };
    const auto three = [](FakeList& list) {
        list.add(0, 1, L"");
        const size_t second = list.add(4, 2, L"System");
        list.add(100, 0, L"a program.exe");
        return second;
    };
    const wchar_t *const all = L"0:1: 4:2:System 100:0:a program.exe ", *const two = L"0:1: 4:2:System ";
    {
        FakeList list;
        check(list, 0, L"", true, L"an empty answer");
        list.add(7, 1, L"one.exe");
        check(list, list.size(), L"7:1:one.exe ", false, L"one process");
        check(list, FakeList::kEntry - 1, L"", true, L"less than one process");
        check(list, FakeList::kEntry + FakeList::kThread - 1, L"", true, L"a thread that is not all there");
    }
    {
        FakeList list;
        three(list);
        check(list, list.size(), all, false, L"three processes");
    }
    // The way to the next one: too short, crooked, past the end, exactly at the end.
    for (const ULONG offset : {ULONG(1), ULONG(FakeList::kEntry), ULONG(FakeList::kEntry + 2 * FakeList::kThread - 8),
                               ULONG(0xFFFFFFFF), ULONG(0x80000000)}) {
        FakeList list;
        const size_t second = three(list);
        list.entry(second).NextEntryOffset = offset;
        check(list, list.size(), two, true, format(L"a step of %lu bytes ends the walk", offset).c_str());
    }
    {
        FakeList list;
        const size_t second = three(list);
        list.entry(second).NextEntryOffset += 4;
        check(list, list.size(), two, true, L"a step that is no multiple of 8 ends the walk");
        list.entry(second).NextEntryOffset = static_cast<ULONG>(list.size() - second);
        check(list, list.size(), two, true, L"a step to the very end ends the walk");
    }
    for (const ULONG threads : {ULONG(0xFFFFFFFF), ULONG(0x80000000), ULONG(100)}) {
        FakeList list;
        const size_t second = three(list);
        list.entry(second).NumberOfThreads = threads;
        check(list, list.size(), L"0:1: ", true,
              format(L"%lu threads in a list of %zu bytes", threads, list.size()).c_str());
    }
    // A name that lies outside the list is no name; the walk goes on.
    const auto nameAt = [&](const u8* from, USHORT length, const wchar_t* what) {
        FakeList list;
        const size_t second = three(list);
        nt::UStr& name = list.entry(second).ImageName;
        if (from)
            name.Buffer = reinterpret_cast<PWSTR>(const_cast<u8*>(from));
        else
            name.Buffer = reinterpret_cast<PWSTR>(list.bytes() + list.size() - 4);
        name.Length = length;
        check(list, list.size(), L"0:1: 4:2: 100:0:a program.exe ", false, what);
    };
    nameAt(nullptr, 6, L"a name that runs past the end");
    nameAt(reinterpret_cast<const u8*>(all), 6, L"a name somewhere else in memory");
    nameAt(reinterpret_cast<const u8*>(ULONG_PTR(16)), 0xFFFE, L"a name at an address that nothing has");
    nameAt(reinterpret_cast<const u8*>(~ULONG_PTR(0)), 0xFFFE, L"a name at the last address there is");
    // The longer form, with more about each thread.
    {
        FakeList list;
        const size_t at = list.add(9, 2, L"x.exe");
        nt::ProcessWalk shorter(list.bytes(), list.size(), nt::SystemExtendedProcessInformation);
        CHECK(!shorter.next() && shorter.damaged());   // two of its threads do not fit in the room of the short form
        FakeList longer;
        longer.add(9, 4, L"x.exe");
        longer.entry(at).NumberOfThreads = 2;   // (four short ones take more room than two long ones)
        nt::ProcessWalk w(longer.bytes(), longer.size(), nt::SystemExtendedProcessInformation);
        CHECK(w.next() && w.threadCount() == 2 && w.extendedThread(1) && !w.extendedThread(2) &&
              w.thread(1) == &w.extendedThread(1)->ThreadInfo && !w.next() && !w.damaged());
    }
}

// ---------------------------------------------------------------- closing a handle
void testClose() {
    const TempFolder folder(L"close");
    Helper helper(folder);
    const auto handles = handlesOf(helper);
    const HandleInfo *file = find(handles, helper.info.file), *event = find(handles, helper.info.protectedEvent);
    if (!CHECK(file && event)) return;
    CHECK(isLocked(helper.file));

    // Not the handle that was listed, or not the process: nothing is closed.
    const auto refused = [&](const wchar_t* what, const ProcRef& target, const HandleInfo& handle) {
        const InspectResult r = closeRemoteHandle(target, handle);
        expect(!r.ok() && !r.message.empty() && isLocked(helper.file),
               std::wstring(what) + L": refused, and the file stays open", r.message);
        return r.failure;
    };
    ProcRef earlier = helper.process.ref();
    earlier.created -= 1;
    CHECK(refused(L"an earlier process with this number", earlier, *file) == InspectFailure::Exited);
    HandleInfo other = *file;
    other.access ^= 1;
    refused(L"the same number, opened with other access", helper.process.ref(), other);
    other = *file;
    other.typeIndex = event->typeIndex;
    refused(L"the same number, another kind of object", helper.process.ref(), other);
    other = *file;
    other.handle = 0x7FFFFFF0;
    refused(L"a number that stands for nothing", helper.process.ref(), other);
    refused(L"a handle that is protected from being closed", helper.process.ref(), *event);

    const InspectResult closed = closeRemoteHandle(helper.process.ref(), *file);
    expect(closed.ok() && closed.message.empty() && !isLocked(helper.file),
           L"the listed handle is closed, and the file is free", closed.message);
    const auto now = handlesOf(helper);
    const HandleInfo* reused = find(now, helper.info.file);
    CHECK((!reused || !equalsI(reused->name, helper.file)) && find(now, helper.info.protectedEvent));
    const InspectResult twice = closeRemoteHandle(helper.process.ref(), *file);
    expect(!twice.ok() && !twice.message.empty(), L"closing it a second time fails", twice.message);
    CHECK(helper.process.running() && helper.quit() && helper.process.exitCode() == 0);
}

// Something waits in this handle, so that closing it may wait as well.
void testCloseBusy() {
    const TempFolder folder(L"busy");
    Helper helper(folder);
    const auto handles = handlesOf(helper, false);
    const HandleInfo* pipe = find(handles, helper.info.busyPipe);
    if (!CHECK(pipe)) return;
    const double t0 = monotonicSeconds();
    const InspectResult r = closeRemoteHandle(helper.process.ref(), *pipe);
    note(L"answered after %.1f s: %s", monotonicSeconds() - t0, r.ok() ? L"closed" : r.message.c_str());
    const auto now = handlesOf(helper, false);
    const HandleInfo* still = find(now, helper.info.busyPipe);
    const bool open = still && still->typeIndex == pipe->typeIndex && still->access == pipe->access;
    expect(r.ok() ? !open : !r.message.empty(), L"it is closed when that is the answer",
           open ? L"still open" : L"gone");
    CHECK(helper.process.running() && helper.quit());
}

// A process that does not let this one at its handles.
void testCloseRefused() {
    const TempFolder folder(L"refused");
    PSECURITY_DESCRIPTOR sd = nullptr;
    // Everybody may do everything but copy handles (PROCESS_DUP_HANDLE, 0x40).
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(D;;0x40;;;WD)(A;;0x1FFFBF;;;WD)", SDDL_REVISION_1,
                                                              &sd, nullptr))
        abandon(L"no access list: " + errorMessage(GetLastError()));
    const ScopeExit release{[&] {
        LocalFree(sd);
    }};
    SECURITY_ATTRIBUTES closed{sizeof(closed), sd, FALSE};
    Helper helper(folder, &closed);
    HandleInfo file;
    file.pid = helper.process.pid();
    file.handle = helper.info.file;
    file.access = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
    if (Handle(OpenProcess(PROCESS_DUP_HANDLE, FALSE, helper.process.pid()))) {
        skip(L"a process that refuses access to its handles",
             L"the debug privilege of this administrator goes past its access list");
    } else {
        const InspectResult r = closeRemoteHandle(helper.process.ref(), file);
        expect(r.failure == InspectFailure::AccessDenied && !r.message.empty() && isLocked(helper.file),
               L"nothing is closed in a process that does not allow it", r.message);
    }
    file.pid = kNoSuchPid;
    const InspectResult nobody = closeRemoteHandle(ProcRef::byNumber(kNoSuchPid), file);
    expect(!nobody.ok() && !nobody.message.empty(), L"a process that does not exist", nobody.message);
    CHECK(helper.process.running());
    // The kernel's own process: refused for what it is, whatever this program's rights are. (With a number
    // that no process has a handle under, so that nothing would come of it if it were not.)
    HandleInfo none;
    none.pid = kPidSystem;
    none.handle = 0x7FFFFFF0;
    const InspectResult vital = closeRemoteHandle(ProcRef::byNumber(kPidSystem), none);
    expect(vital.failure == InspectFailure::Refused && !vital.message.empty(), L"a process Windows cannot run without",
           vital.message);
}

// ---------------------------------------------------------------- who has a file open
void testLocks() {
    const TempFolder folder(L"locks");
    Helper helper(folder);
    std::vector<LockingProcess> lockers;
    const InspectResult r = findLockingProcesses(helper.file, lockers);
    expect(r.ok() && lockers.size() == 1 && lockers[0].pid == helper.process.pid() &&
               lockers[0].startTime == helper.process.created() && !lockers[0].appName.empty(),
           L"the helper, and nobody else, has its file open",
           r.message.empty() ? format(L"%zu processes", lockers.size()) : r.message);
    writeFile(folder.file(L"free.txt"), "nobody has this open");
    CHECK(findLockingProcesses(folder.file(L"free.txt"), lockers).ok() && lockers.empty());
    for (const std::wstring& path :
         {folder.path(), folder.file(L"missing.txt"), std::wstring(), std::wstring(40000, L'x')}) {
        const InspectResult bad = findLockingProcesses(path, lockers);
        expect(!bad.ok() && !bad.message.empty() && lockers.empty(),
               L"a folder, a missing file, no file: refused with a reason", bad.message);
    }
    // The Restart Manager refuses files that protected processes of Windows use; there is another way for those.
    const InspectResult ntdll = findLockingProcesses(windowsDir() + L"\\System32\\ntdll.dll", lockers);
    const bool us = std::any_of(lockers.begin(), lockers.end(), [](const LockingProcess& l) {
        return l.pid == GetCurrentProcessId() && l.startTime == self().created;
    });
    expect(ntdll.ok() && lockers.size() > 1 && us, L"ntdll.dll is in use by this program and others",
           ntdll.message.empty() ? format(L"%zu processes", lockers.size()) : ntdll.message);
}

// ---------------------------------------------------------------- memory of the process: modules, environment
void testModules() {
    const TempFolder folder(L"modules");
    Helper helper(folder);
    std::vector<ModuleInfo> modules;
    const InspectResult r = enumModules(helper.process.ref(), modules);
    if (!expect(r.ok() && r.incomplete.empty(), L"the helper's modules can be listed", r.message + r.incomplete))
        return;
    const auto named = [&](const wchar_t* name) {
        return std::find_if(modules.begin(), modules.end(), [&](const ModuleInfo& m) { return equalsI(m.name, name); });
    };
    // Libraries of Windows lie at the same address in every process.
    for (const wchar_t* name : {L"ntdll.dll", L"kernel32.dll"}) {
        const auto m = named(name);
        MODULEINFO own{};
        K32GetModuleInformation(GetCurrentProcess(), GetModuleHandleW(name), &own, sizeof(own));
        expect(m != modules.end() && m->base == reinterpret_cast<u64>(own.lpBaseOfDll) && m->size == own.SizeOfImage &&
                   !m->wow64 && equalsI(m->path, windowsDir() + L"\\System32\\" + name),
               std::wstring(name) + L" is listed with its address, size and path",
               m == modules.end() ? L"not there" : m->path);
    }
    const auto program = named(baseName(exePath()).c_str());
    CHECK(program != modules.end() && equalsI(program->path, exePath()) && program->size > 0);
    CHECK(std::is_sorted(modules.begin(), modules.end(),
                         [](const ModuleInfo& a, const ModuleInfo& b) { return a.base < b.base; }));
}

void testEnvironment() {
    const TempFolder folder(L"environment");
    // What a program may have been given: an equals sign in a value, other alphabets, a very long one, an empty one.
    const std::pair<const wchar_t*, std::wstring> odd[] = {
        {L"TaskWardenTest_equals", L"h\u00E9llo=w\u00F6rld=42"},
        {L"TaskWardenTest_\u043F\u0443\u0442\u044C", L"\u4E2D\u6587"},
        {L"TaskWardenTest_long", std::wstring(20000, L'v')},
        {L"TaskWardenTest_blank", L" "}};
    for (const auto& [name, value] : odd)
        SetEnvironmentVariableW(name, value.c_str());
    const ScopeExit tidy{[&] {
        for (const auto& [name, value] : odd)
            SetEnvironmentVariableW(name, nullptr);
    }};
    Helper helper(folder);
    std::vector<EnvVar> vars;
    std::wstring current;
    const InspectResult r = readEnvironment(helper.process.ref(), vars, current);
    if (!expect(r.ok() && r.incomplete.empty(), L"the helper's environment can be read", r.message + r.incomplete))
        return;
    expect(equalsI(current, folder.path()), L"with its current folder", current);

    // It was given a copy of ours: the same names and values, all of them.
    std::map<std::wstring, std::wstring> given;
    wchar_t* const block = GetEnvironmentStringsW();
    for (const wchar_t* p = block; p && *p; p += wcslen(p) + 1) {
        const std::wstring_view entry(p);
        const size_t equals = entry.find(L'=', 1);
        if (entry[0] != L'=' && equals != std::wstring_view::npos)
            given.emplace(entry.substr(0, equals),
                          entry.substr(equals + 1));   // (names that begin with "=" are the shell's own)
    }
    if (block) FreeEnvironmentStringsW(block);
    size_t same = 0;
    for (const EnvVar& v : vars) {
        const auto it = given.find(v.name);
        same += it != given.end() && it->second == v.value;
    }
    expect(given.size() > std::size(odd) && same == given.size() && vars.size() == given.size(),
           L"every variable is there with its value, and no other",
           format(L"%zu given, %zu read, %zu the same", given.size(), vars.size(), same));
    CHECK(std::is_sorted(vars.begin(), vars.end(), [](const EnvVar& a, const EnvVar& b) {
        return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }));
}

// ---------------------------------------------------------------- a process that lies about itself
// All of this lies in the memory of the process that is looked at, which can write into it what it likes.
// (Where: the public symbols of ntdll, for a 64-bit process.)
constexpr size_t kPebLoader = 0x18, kPebParameters = 0x20;   // PEB
// the list of modules, and an entry of it
constexpr size_t kLoaderFirst = 0x10, kEntryNext = 0x00, kEntryPathLength = 0x48;
constexpr size_t kParamsEnvironment = 0x80, kParamsEnvironmentSize = 0x3F0;   // RTL_USER_PROCESS_PARAMETERS
template <class T>
T& field(u8* base, size_t offset) {
    return *reinterpret_cast<T*>(base + offset);
}

// damaged <what> <event>: spoils one of its own lists, says so, and waits to be ended. (From the first
// change on it calls nothing that would look at the lists.)
int damagedMain(const std::wstring& what, const std::wstring& readyName) {
    prepareProcess();
    const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
    u8* const peb = reinterpret_cast<u8*>(__readgsqword(0x60));
    // (the first module is the program itself)
    u8 *const parameters = field<u8*>(peb, kPebParameters), *const program =
                                                                field<u8*>(field<u8*>(peb, kPebLoader), kLoaderFirst);
    constexpr size_t kBlock = 0x10000;
    auto* const block = static_cast<wchar_t*>(VirtualAlloc(nullptr, kBlock, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!ready || !block) return 12;
    if (what == L"ring") {
        field<u8*>(program, kEntryNext) = program;
    } else if (what == L"long-path") {
        field<u16>(program, kEntryPathLength) = 0xFFFE;
    } else if (what == L"endless") {   // two variables, and then no end up to where the memory ends
        wmemset(block, L'x', kBlock / sizeof(wchar_t));
        memcpy(block, L"one=1\0two=2", 12 * sizeof(wchar_t));   // (with the zero at its end)
        field<wchar_t*>(parameters, kParamsEnvironment) = block;
        field<u64>(parameters, kParamsEnvironmentSize) = kBlock;
    } else if (what == L"huge") {
        field<u64>(parameters, kParamsEnvironmentSize) = 1ull << 30;
    } else {
        return 13;
    }
    SetEvent(ready);
    Sleep(120000);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

void startDamaged(Child& child, const wchar_t* what) {
    static std::atomic<int> serial{0};
    const std::wstring name = kPrefix + format(L"%lu_damaged_%d", GetCurrentProcessId(), ++serial);
    const Handle ready(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
    if (!ready) abandon(L"no event: " + errorMessage(GetLastError()));
    child.start(exePath(), std::wstring(L"damaged ") + what + L" " + name);
    const HANDLE either[] = {ready.get(), child.handle()};
    if (WaitForMultipleObjects(2, either, FALSE, 60000) != WAIT_OBJECT_0)
        abandon(format(L"the damaged process did not get ready (exit code %lu)", child.exitCode()));
}

void testDamagedLists() {
    const auto quickly = [](const wchar_t* what, const std::function<InspectResult()>& question) {
        const double t0 = monotonicSeconds();
        const InspectResult r = question();
        const double took = monotonicSeconds() - t0;
        expect(r.ok() && took < 10, std::wstring(what) + L": answered without delay",
               format(L"%.2f s, ", took) + r.message);
        return r;
    };
    {
        Child child;
        startDamaged(child, L"ring");
        std::vector<ModuleInfo> modules;
        const InspectResult r =
            quickly(L"a module list that leads back into itself", [&] { return enumModules(child.ref(), modules); });
        expect(!r.incomplete.empty() && modules.size() == 1 && equalsI(modules[0].path, exePath()),
               L"what came before is listed once, and the rest said to be missing",
               format(L"%zu modules; ", modules.size()) + r.incomplete);
    }
    {
        Child child;
        startDamaged(child, L"long-path");
        std::vector<ModuleInfo> modules;
        quickly(L"a path that claims 65534 bytes", [&] { return enumModules(child.ref(), modules); });
        const bool bounded = std::all_of(modules.begin(), modules.end(), [](const ModuleInfo& m) {
            return m.path.size() <= 32767 && m.path.find(L'\0') == std::wstring::npos;
        });
        CHECK(bounded && modules.size() > 2 && std::any_of(modules.begin(), modules.end(), [](const ModuleInfo& m) {
                  return startsWithI(m.path, exePath());
              }));
    }
    for (const wchar_t* what : {L"endless", L"huge"}) {
        Child child;
        startDamaged(child, what);
        const bool endless = !wcscmp(what, L"endless");
        std::vector<EnvVar> vars;
        std::wstring current;
        const InspectResult r = quickly(endless ? L"an environment without an end" : L"an environment of 1 GB",
                                        [&] { return readEnvironment(child.ref(), vars, current); });
        expect(!r.incomplete.empty() && !current.empty(), L"it is said that this cannot be all of it", r.incomplete);
        if (endless)
            CHECK(vars.size() == 2 && vars[0].name == L"one" && vars[0].value == L"1" && vars[1].name == L"two" &&
                  vars[1].value == L"2");
        else
            CHECK(
                std::any_of(vars.begin(), vars.end(), [](const EnvVar& v) { return equalsI(v.name, L"SystemRoot"); }));
        // To start it again it would need the whole of it: so it is left running. (Were it not, what is
        // started instead would end at once.)
        const ActionResult restarted = action::restart(child.ref(), exePath(), L"\"" + exePath() + L"\" exit 0");
        expect(!restarted.ok() && containsI(restarted.text, L"environment") && child.running(),
               L"a process whose environment cannot be read in full is not restarted, and not ended", restarted.text);
    }
}

// 259 is what Windows says of a process that has not ended (STILL_ACTIVE), and a program may end with it.
void testExitCode259() {
    Child child;
    child.start(exePath(), L"exit 259");
    if (!child.waitForEnd(60000) || child.exitCode() != 259) abandon(L"no process that ended with 259");
    std::vector<ModuleInfo> modules;
    std::vector<EnvVar> vars;
    std::wstring current;
    TokenInfo token;
    ProcessExtra extra;
    const InspectResult byModules = enumModules(child.ref(), modules),
                        byEnvironment = readEnvironment(child.ref(), vars, current),
                        byExtra = readProcessExtra(child.ref(), extra);
    expect(byModules.failure == InspectFailure::Exited, L"the modules of a process that ended with 259: it has exited",
           byModules.message);
    expect(byEnvironment.failure == InspectFailure::Exited, L"its environment: it has exited", byEnvironment.message);
    expect(byExtra.failure == InspectFailure::Exited, L"its protections and priorities: it has exited",
           byExtra.message);
}

// ---------------------------------------------------------------- priorities, protections, the job
void testExtra() {
    const TempFolder folder(L"extra");
    Helper helper(folder);
    const HANDLE process = helper.process.handle();
    ProcessExtra x;
    const InspectResult r = readProcessExtra(helper.process.ref(), x);
    if (!expect(r.ok(), L"the helper can be looked at", r.message)) return;

    CHECK(x.known.dep && x.dep && x.depPermanent);   // 64-bit programs cannot be without
    CHECK(x.known.aslr && x.aslr && x.highEntropyAslr);
    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg{};
    if (GetProcessMitigationPolicy(process, ProcessControlFlowGuardPolicy, &cfg, sizeof(cfg)))
        CHECK(x.known.cfg && x.cfg == (cfg.EnableControlFlowGuard != 0));
    else
        CHECK(!x.known.cfg);
    BOOL debugged = FALSE, inJob = FALSE;
    CheckRemoteDebuggerPresent(process, &debugged);
    IsProcessInJob(process, nullptr, &inJob);
    CHECK(x.known.debugged && x.beingDebugged == (debugged != FALSE) && x.known.job && x.isInJob == (inJob != FALSE));
    DWORD_PTR mask = 0, system = 0;
    GetProcessAffinityMask(process, &mask, &system);
    CHECK(x.known.affinity && x.affinityMask == mask && x.systemAffinityMask == system);
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    constexpr int kIoPriority = 33, kPagePriority = 39;
    ULONG io = 99, page = 99;   // (what they are depends on whoever started this program)
    if (query && query(process, kIoPriority, &io, sizeof(io), nullptr) >= 0 &&
        query(process, kPagePriority, &page, sizeof(page), nullptr) >= 0)
        expect(x.known.ioPriority && x.ioPriority == io && x.known.pagePriority && x.pagePriority == page,
               L"its I/O and page priority",
               format(L"%u and %u, wanted %lu and %lu", x.ioPriority, x.pagePriority, io, page));
    else
        skip(L"I/O and page priority", L"Windows does not say them");
    CHECK(x.dpiAwareness == dpiAwarenessName(x.dpi));

    // Put into a job with a name.
    const std::wstring jobName = kPrefix + format(L"%lu_job", GetCurrentProcessId());
    const Handle job(CreateJobObjectW(nullptr, jobName.c_str()));
    if (!job || !AssignProcessToJobObject(job.get(), process))
        return skip(L"the name of a job", errorMessage(GetLastError()));
    for (int i = 0; i < 2; ++i) {   // the second time it may be remembered
        const InspectResult again = readProcessExtra(helper.process.ref(), x);
        expect(again.ok() && x.known.job && x.isInJob && endsWithI(x.jobName, L"\\" + jobName),
               L"the job it is in is found by name", x.jobName + again.message);
    }
}

// ---------------------------------------------------------------- the token, read once more by hand
template <class T>
struct TokenData {   // one answer of GetTokenInformation, of whatever length
    std::vector<u64> bytes;
    const T* operator->() const { return reinterpret_cast<const T*>(bytes.data()); }
};
template <class T>
TokenData<T> tokenData(HANDLE token, TOKEN_INFORMATION_CLASS what) {
    DWORD size = 0;
    GetTokenInformation(token, what, nullptr, 0, &size);
    TokenData<T> d;
    d.bytes.resize((std::max<size_t>(size, sizeof(T)) + 7) / 8);
    if (!GetTokenInformation(token, what, d.bytes.data(), static_cast<DWORD>(d.bytes.size() * 8), &size))
        abandon(L"this program's token cannot be read: " + errorMessage(GetLastError()));
    return d;
}

void testToken() {
    TokenInfo t;
    const InspectResult r = readToken(self(), t);
    if (!expect(r.ok() && r.incomplete.empty(), L"this program's token can be read", r.message + r.incomplete)) return;
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()))
        abandon(L"no token: " + errorMessage(GetLastError()));

    const auto user = tokenData<TOKEN_USER>(token.get(), TokenUser);
    std::wstring name, domain;
    lookupSid(user->User.Sid, name, domain);
    expect(t.userSid == sidToString(user->User.Sid), L"the user's id", t.userSid);
    expect(endsWithI(t.user, name) && startsWithI(t.user, domain), L"the user's name", t.user);

    const auto groups = tokenData<TOKEN_GROUPS>(token.get(), TokenGroups);
    size_t matched = 0;
    std::wstring missing;
    for (DWORD i = 0; i < groups->GroupCount; ++i) {
        const std::wstring sid = sidToString(groups->Groups[i].Sid);
        const auto it = std::find_if(t.groups.begin(), t.groups.end(), [&](const TokenInfo::Group& g) {
            return g.sid == sid && g.attributes == groups->Groups[i].Attributes;
        });
        if (it != t.groups.end())
            ++matched;
        else
            missing = sid;
    }
    expect(t.known.groups && matched == groups->GroupCount && matched > 0, L"every group, with what it is there for",
           format(L"%zu of %lu; missing ", matched, groups->GroupCount) + missing);

    const auto privileges = tokenData<TOKEN_PRIVILEGES>(token.get(), TokenPrivileges);
    matched = 0;
    for (DWORD i = 0; i < privileges->PrivilegeCount; ++i) {
        LUID_AND_ATTRIBUTES p = privileges->Privileges[i];
        wchar_t text[256] = L"";
        DWORD length = _countof(text);
        if (!LookupPrivilegeNameW(nullptr, &p.Luid, text, &length)) continue;
        const auto it = std::find_if(t.privileges.begin(), t.privileges.end(),
                                     [&](const TokenInfo::Privilege& x) { return x.name == text; });
        matched += it != t.privileges.end() && it->enabled == ((p.Attributes & SE_PRIVILEGE_ENABLED) != 0) &&
                   it->enabledByDefault == ((p.Attributes & SE_PRIVILEGE_ENABLED_BY_DEFAULT) != 0) &&
                   !it->description.empty();
    }
    expect(t.known.privileges && matched == privileges->PrivilegeCount && t.privileges.size() == matched,
           L"every privilege, and whether it is switched on",
           format(L"%zu of %lu, %zu listed", matched, privileges->PrivilegeCount, t.privileges.size()));

    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    CHECK(t.known.sessionId && t.sessionId == session);
    CHECK(t.known.elevated && t.elevated == isElevated());
    const auto kind = tokenData<TOKEN_ELEVATION_TYPE>(token.get(), TokenElevationType);
    const TOKEN_ELEVATION_TYPE type = *kind.operator->();
    CHECK(t.elevation == (type == TokenElevationTypeFull      ? ElevationKind::Full
                          : type == TokenElevationTypeLimited ? ElevationKind::Limited
                                                              : ElevationKind::Default));
    CHECK(t.elevationType == elevationKindName(t.elevation) && t.level != Integrity::Unknown && !t.integrity.empty());
    CHECK(!t.known.appContainer || (!t.appContainer && t.appContainerSid.empty()));
}

// ---------------------------------------------------------------- what a thread waits for
class Waiter {   // a thread, and how to name it
public:
    template <class F>
    explicit Waiter(F work) : thread_(std::move(work)) {
        FILETIME created{}, exited{}, kernel{}, user{};
        GetThreadTimes(thread_.native_handle(), &created, &exited, &kernel, &user);
        ref.tid = GetThreadId(thread_.native_handle());
        ref.pid = GetCurrentProcessId();
        ref.created = fileTimeToU64(created);
    }
    ~Waiter() { thread_.join(); }
    ThreadRef ref;

private:
    std::thread thread_;
};
std::wstring textOf(const std::vector<WaitNode>& chain) {
    std::wstring s;
    for (const WaitNode& n : chain)
        s += (s.empty() ? L"" : L" > ") + n.objectType + L" " + n.status +
             (n.kind == WaitKind::Thread ? format(L" %u", n.tid) : std::wstring());
    return s;
}

void testWaitChain() {
    const Handle mutex(CreateMutexW(nullptr, FALSE, nullptr)), owned(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        release(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!mutex || !owned || !release) abandon(L"no objects to wait for");
    std::vector<WaitNode> chain;
    bool deadlock = true;
    {
        const Waiter owner([&] {
            WaitForSingleObject(mutex.get(), INFINITE);
            SetEvent(owned.get());
            WaitForSingleObject(release.get(), 60000);
            ReleaseMutex(mutex.get());
        });
        WaitForSingleObject(owned.get(), 60000);
        const Waiter waiter([&] {
            if (WaitForSingleObject(mutex.get(), 60000) == WAIT_OBJECT_0) ReleaseMutex(mutex.get());
        });
        const ScopeExit letGo{[&] {
            SetEvent(release.get());
        }};
        InspectResult r;
        const bool blocked = eventually([&] {
            r = analyzeWaitChain(waiter.ref, chain, deadlock);
            return r.ok() && chain.size() >= 3 && chain[0].state == WaitStatus::Blocked;
        });
        if (expect(blocked, L"a thread that waits for a mutex is seen to wait", textOf(chain) + r.message)) {
            CHECK(chain[0].kind == WaitKind::Thread && chain[0].tid == waiter.ref.tid &&
                  chain[0].pid == GetCurrentProcessId());
            CHECK(chain[1].kind == WaitKind::Mutex && chain[2].kind == WaitKind::Thread &&
                  chain[2].tid == owner.ref.tid);
            CHECK(!deadlock);
        }
        ThreadRef earlier = waiter.ref;
        earlier.created -= 1;
        const InspectResult gone = analyzeWaitChain(earlier, chain, deadlock);
        expect(gone.failure == InspectFailure::Exited && chain.empty(),
               L"nothing is said of a thread that had this number before", gone.message);
    }

    // Two threads that take two mutexes in opposite order. (They give up after a while, so that this ends.)
    const Handle a(CreateMutexW(nullptr, FALSE, nullptr)), b(CreateMutexW(nullptr, FALSE, nullptr)),
        hasA(CreateEventW(nullptr, TRUE, FALSE, nullptr)), hasB(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        enough(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const auto crossed = [&](HANDLE first, HANDLE second, HANDLE hasFirst, HANDLE hasSecond) {
        return [&enough, first, second, hasFirst, hasSecond] {
            WaitForSingleObject(first, INFINITE);
            SetEvent(hasFirst);
            WaitForSingleObject(hasSecond, 60000);
            while (WaitForSingleObject(enough.get(), 0) != WAIT_OBJECT_0)
                if (WaitForSingleObject(second, 2000) == WAIT_OBJECT_0) {
                    ReleaseMutex(second);
                    break;
                }
            ReleaseMutex(first);
        };
    };
    {
        const Waiter one(crossed(a.get(), b.get(), hasA.get(), hasB.get())),
            two(crossed(b.get(), a.get(), hasB.get(), hasA.get()));
        const ScopeExit letGo{[&] {
            SetEvent(enough.get());
        }};
        const bool seen = eventually([&] { return analyzeWaitChain(one.ref, chain, deadlock).ok() && deadlock; });
        expect(seen, L"two threads that wait for each other are a deadlock", textOf(chain));
    }
    ThreadRef nobody;
    nobody.tid = kNoSuchPid;
    const InspectResult r = analyzeWaitChain(nobody, chain, deadlock);
    expect(!r.ok() && !r.message.empty() && chain.empty() && !deadlock, L"a thread that does not exist", r.message);
}

// ---------------------------------------------------------------- windows
void testWindows() {
    // Never shown: nothing appears on anybody's screen.
    const std::wstring title = kPrefix + format(L"window %lu \u00E9", GetCurrentProcessId());
    const HWND top = CreateWindowExW(0, L"STATIC", title.c_str(), WS_OVERLAPPEDWINDOW, 10, 20, 300, 200, nullptr,
                                     nullptr, nullptr, nullptr);
    if (!top) return skip(L"the windows of a process", L"no window can be made here: " + errorMessage(GetLastError()));
    const ScopeExit destroy{[&] {
        DestroyWindow(top);
    }};
    const HWND child =
        CreateWindowExW(0, L"BUTTON", L"inside", WS_CHILD | WS_VISIBLE, 5, 5, 50, 20, top, nullptr, nullptr, nullptr);
    MSG msg;
    // a thread that never looks at its messages counts as hung
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
    std::vector<WindowInfo> windows;
    const auto find = [&](HWND h) {
        const auto it = std::find_if(windows.begin(), windows.end(), [&](const WindowInfo& w) { return w.hwnd == h; });
        return it == windows.end() ? nullptr : &*it;
    };
    CHECK(enumProcessWindows(self(), windows).ok());
    const WindowInfo* w = find(top);
    if (CHECK(w)) {
        CHECK(w->title == title && equalsI(w->className, L"Static") && w->topLevel && !w->visible && !w->hung &&
              w->tid == GetCurrentThreadId() && !w->parent);
        RECT r{};
        GetWindowRect(top, &r);
        CHECK(EqualRect(&w->rect, &r));
    }
    CHECK(!find(child));   // only when asked for
    CHECK(enumProcessWindows(self(), windows, true).ok());
    w = find(child);
    // (The button has the visible style, but sits in a window that is not shown: nobody can see it.)
    CHECK(child && w && !w->topLevel && !w->visible && w->parent == top && w->title == L"inside" &&
          equalsI(w->className, L"Button"));
    enumProcessWindows(ProcRef::byNumber(kNoSuchPid), windows, true);
    CHECK(windows.empty());
}

// ---------------------------------------------------------------- processes that cannot be looked at
// All questions about one process. Each is answered, or refused with a reason and nothing else.
struct Answers {
    std::vector<ModuleInfo> modules;
    std::vector<EnvVar> environment;
    std::vector<HandleInfo> handles;
    std::wstring folder;
    TokenInfo token;
    ProcessExtra extra;
    std::vector<WindowInfo> windows;
    InspectResult results[6];

    explicit Answers(const ProcRef& p) {
        results[0] = enumModules(p, modules);
        results[1] = readEnvironment(p, environment, folder);
        HandleQuery q;
        q.pid = p.pid;
        q.created = p.created;
        if (p.pid) {
            results[2] = enumHandles(q, handles);
        } else {   // (0 would mean the handles of all processes)
            results[2].failure = InspectFailure::NotAvailable;
            results[2].message = L"(not asked)";
        }
        results[3] = readToken(p, token);
        results[4] = readProcessExtra(p, extra);
        results[5] = enumProcessWindows(p, windows, true);
    }
    bool consistent() const {
        for (const InspectResult& r : results)
            if (r.ok() != r.message.empty()) return false;
        return (results[0].ok() || modules.empty()) && (results[1].ok() || (environment.empty() && folder.empty())) &&
               (results[2].ok() || handles.empty()) &&
               (results[3].ok() || (token.userSid.empty() && token.groups.empty() && token.privileges.empty())) &&
               (results[4].ok() ||
                (!extra.known.dep && !extra.known.job && !extra.known.ioPriority && extra.jobName.empty()));
    }
    bool nothing() const {
        return std::none_of(std::begin(results), std::begin(results) + 5,
                            [](const InspectResult& r) { return r.ok(); });
    }
    std::wstring text() const {
        std::wstring s;
        for (const InspectResult& r : results)
            s += (r.ok() ? L"answered" : L"\"" + r.message + L"\"") + std::wstring(L"; ");
        return s;
    }
};

u32 firstProcess(const wchar_t* image) {
    const Handle all(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W p{};
    p.dwSize = sizeof(p);
    for (BOOL more = all && Process32FirstW(all.get(), &p); more; more = Process32NextW(all.get(), &p))
        if (equalsI(p.szExeFile, image)) return p.th32ProcessID;
    return 0;
}

void testUnavailable() {
    // Reading only. The idle process, the kernel itself, one that Windows protects, and none at all.
    const struct {
        const wchar_t* what;
        u32 pid;
        bool closed;   // has no modules and no environment that anybody could read
    } targets[] = {{L"the idle process", kPidIdle, true},
                   {L"the system process", kPidSystem, true},
                   {L"csrss.exe", firstProcess(L"csrss.exe"), false},
                   {L"a process that does not exist", kNoSuchPid, true}};
    for (const auto& t : targets) {
        const Answers a(ProcRef::byNumber(t.pid));
        expect(a.consistent(), std::wstring(t.what) + L": every question is answered or refused with a reason",
               a.text());
        if (t.closed)
            expect(!a.results[0].ok() && !a.results[1].ok(),
                   std::wstring(t.what) + L": there are no modules and no environment to read", a.text());
    }

    // A process that has gone, by its own name and as the name of the one before it.
    const TempFolder folder(L"gone");
    Helper helper(folder);
    ProcRef earlier = helper.process.ref();
    earlier.created -= 1;
    const Answers before(earlier);
    expect(before.consistent() && before.nothing(), L"nothing is said of a process that had this number before",
           before.text());
    CHECK(helper.quit());
    const Answers after(helper.process.ref());   // (its number stays taken while the test holds a handle to it)
    expect(after.consistent() && !after.results[0].ok() && !after.results[1].ok(),
           L"of one that has ended there is nothing left to read", after.text());
}

// ---------------------------------------------------------------- several questions at once
void testThreads() {
    const TempFolder folder(L"threads");
    Helper helper(folder);
    std::atomic<bool> stop{false};
    std::atomic<int> asked{0}, failed{0};
    std::mutex mu;
    std::wstring first;
    const auto keepAsking = [&](const wchar_t* what, std::function<InspectResult()> question) {
        return [&, what, question = std::move(question)] {
            while (!stop) {
                const InspectResult r = question();
                ++asked;
                if (r.ok()) continue;
                ++failed;
                std::lock_guard lk(mu);
                if (first.empty()) first = std::wstring(what) + L": " + r.message;
            }
        };
    };
    const ProcRef other = helper.process.ref();
    const auto handles = [&](HandleQuery q) {
        return [q] {
            std::vector<HandleInfo> out;
            InspectResult r = enumHandles(q, out);
            // (A scan that says it could not read every name may have missed the one that was looked for:
            // another thread's question about the same handle was still out.)
            if (r.ok() && out.empty() && r.incomplete.empty()) {
                r.failure = InspectFailure::Other;
                r.message = L"an empty list";
            }
            return r;
        };
    };
    HandleQuery everywhere;
    everywhere.nameContains = baseName(helper.file);
    std::vector<std::thread> threads;
    threads.emplace_back(keepAsking(L"handles", handles(helper.query())));
    threads.emplace_back(keepAsking(L"handles, the same process", handles(helper.query(false))));
    threads.emplace_back(keepAsking(L"handles everywhere", handles(everywhere)));
    threads.emplace_back(keepAsking(L"modules", [&] {
        std::vector<ModuleInfo> m;
        return enumModules(other, m);
    }));
    threads.emplace_back(keepAsking(L"environment", [&] {
        std::vector<EnvVar> e;
        std::wstring f;
        return readEnvironment(other, e, f);
    }));
    threads.emplace_back(keepAsking(L"token", [&] {
        TokenInfo t;
        return readToken(other, t);
    }));
    threads.emplace_back(keepAsking(L"priorities", [&] {
        ProcessExtra x;
        return readProcessExtra(other, x);
    }));
    threads.emplace_back(keepAsking(L"locks", [&] {
        std::vector<LockingProcess> l;
        return findLockingProcesses(helper.file, l);
    }));
    Sleep(2000);
    stop = true;
    for (auto& t : threads)
        t.join();
    expect(asked > 8 && failed == 0, L"eight threads asking for two seconds are all answered",
           format(L"%d questions, %d failures; ", asked.load(), failed.load()) + first);
}

void testLeaks() {
    const TempFolder folder(L"leaks");
    Helper helper(folder);
    checkNoHandleLeft(L"asking everything about a process", 160, [&] { const Answers a(helper.process.ref()); });
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && !wcscmp(argv[1], L"helper")) return helperMain(argv[2], argv[3]);
    if (argc == 4 && !wcscmp(argv[1], L"damaged")) return damagedMain(argv[2], argv[3]);
    if (argc == 3 && !wcscmp(argv[1], L"exit")) return _wtoi(argv[2]);
    return runCases(argc, argv, L"procdetail_test",
                    {{L"process-list", L"the kernel's process list, whole and damaged", testProcessWalk},
                     // (These two before any case that scans other processes: see nothingHangsYet.)
                     {L"hung-question", L"a question that does not come back until it is told to", testHungQuestion},
                     {L"slow-question", L"an answer that is late, and too many that are missing", testSlowQuestion},
                     {L"handles", L"the handles of a process", testHandles},
                     {L"search", L"looking for a name in all processes", testSearch},
                     {L"hung", L"a handle whose name cannot be asked for", testHungHandle},
                     {L"close", L"closing a handle in the helper, and refusing to", testClose},
                     {L"close-busy", L"closing a handle that something waits in", testCloseBusy},
                     {L"close-refused", L"closing a handle where that is not allowed", testCloseRefused},
                     {L"locks", L"who has a file open", testLocks},
                     {L"modules", L"the modules of a process", testModules},
                     {L"environment", L"environment and current folder", testEnvironment},
                     {L"damaged-lists", L"a process that lies about its modules and its environment", testDamagedLists},
                     {L"exit-259", L"a process that ended with the number for \"still running\"", testExitCode259},
                     {L"extra", L"protections, priorities, the job", testExtra},
                     {L"token", L"user, groups, privileges", testToken},
                     {L"wait-chain", L"what a thread waits for; a deadlock", testWaitChain},
                     {L"windows", L"the windows of a process", testWindows},
                     {L"unavailable", L"processes that cannot be looked at", testUnavailable},
                     {L"threads", L"several questions at once", testThreads},
                     {L"leaks", L"asking many times", testLeaks, nullptr, 600}});
}
