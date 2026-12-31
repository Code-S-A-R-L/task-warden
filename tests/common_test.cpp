// Tests for core/common: text, number formatting, paths, registry reads. The other test programs
// lean on these functions, so they are checked here against answers written out by hand. The only
// thing touched is a registry sandbox of the program's own.
#include "harness.h"

#include "core/machine_elevation.h"
#include "core/set_once.h"

#include <cmath>
#include <limits>

using namespace tests;

namespace {

void checkText(const std::wstring& got, const wchar_t* wanted, const wchar_t* what,
               const std::source_location& at = std::source_location::current()) {
    expect(got == wanted, what, L"\"" + got + L"\", wanted \"" + wanted + L"\"", at);
}

// ---------------------------------------------------------------- text
void testConversion() {
    CHECK(widen("").empty() && narrow(L"").empty() && widenAnsi("").empty());
    CHECK(widen("plain") == L"plain" && narrow(L"plain") == "plain" && widenAnsi("plain") == L"plain");
    CHECK(widen("h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80") == L"h\u00E9llo \u20AC \xD83D\xDE00");
    CHECK(narrow(L"h\u00E9llo \u20AC \xD83D\xDE00") == "h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80");
    // Bytes that are not UTF-8 become replacement characters; what is around them stays.
    for (const char* bad : {"a\xFF"
                            "b",
                            "a\xC3", "\xED\xA0\x80", "\xF8\x88\x80\x80\x80", "\x80\x80"}) {
        const std::wstring wide = widen(bad);
        expect(!wide.empty() && wide.find(L'\xFFFD') != std::wstring::npos, L"bytes that are not UTF-8 are replaced",
               wide);
    }
    CHECK(widen("a\xFF"
                "b")
                  .front() == L'a' &&
          widen("a\xFF"
                "b")
                  .back() == L'b');
    const std::wstring embedded(L"a\0b", 3);
    CHECK(widen(narrow(embedded)) == embedded);

    checkText(format(L"%s=%d", L"x", 5), L"x=5", L"format");
    const std::wstring longText(3000, L'y');
    CHECK(format(L"<%s>", longText.c_str()) == L"<" + longText + L">");   // longer than the buffer on the stack
    CHECK(format(L"%s", longText.substr(0, 511).c_str()).size() == 511 &&
          format(L"%s", longText.substr(0, 512).c_str()).size() == 512);
}

void testComparison() {
    CHECK(toLower(L"ABC\u00C9xyz1") == L"abc\u00E9xyz1");
    CHECK(containsI(L"Hello World", L"LO WO") && containsI(L"x", L"") && !containsI(L"", L"x") &&
          !containsI(L"abc", L"abcd"));
    CHECK(containsI(L"aaab", L"AAB"));   // the match begins inside a failed one
    CHECK(equalsI(L"Svchost.EXE", L"svchost.exe") && !equalsI(L"a", L"ab") && equalsI(L"", L""));
    CHECK(startsWithI(L"C:\\Windows\\x", L"c:\\WINDOWS") && !startsWithI(L"C:", L"C:\\") && startsWithI(L"x", L""));
    CHECK(endsWithI(L"notes.TXT", L".txt") && !endsWithI(L"txt", L".txt"));

    CHECK(compareI(L"file2", L"file10") < 0 && compareI(L"file10", L"file2") > 0);   // digits count as numbers
    CHECK(compareI(L"ABC", L"abc") == 0 && compareI(L"", L"") == 0 && compareI(L"", L"a") < 0);
    // An order that a sort can rely on: the other way round gives the opposite answer.
    const wchar_t* words[] = {L"", L"a", L"B", L"b2", L"b10", L"_Total", L"0,0", L"0,_Total", L"%", L"\u00E9", L"Z"};
    int broken = 0;
    for (const wchar_t* a : words)
        for (const wchar_t* b : words) {
            const int ab = compareI(a, b), ba = compareI(b, a);
            broken += (ab < 0) != (ba > 0) || (ab == 0) != (ba == 0);
        }
    CHECK(broken == 0);
}

void testPieces() {
    CHECK(trim(L"  a b\t\r\n") == L"a b" && trim(L" \t ").empty() && trim(L"").empty() && trim(L"x") == L"x");
    using List = std::vector<std::wstring>;
    CHECK(split(L"a,b,,c", L',') == List{L"a", L"b", L"c"});
    CHECK(split(L"a,b,,c,", L',', false) == List{L"a", L"b", L"", L"c", L""});
    CHECK(split(L"", L',').empty() && split(L",,,", L',').empty() && split(L"", L',', false) == List{L""});
    CHECK(baseName(L"C:\\a\\b.exe") == L"b.exe" && baseName(L"b.exe") == L"b.exe" && baseName(L"C:\\a\\").empty() &&
          baseName(L"C:/a/b") == L"b" && baseName(L"").empty());
    CHECK(dirName(L"C:\\a\\b.exe") == L"C:\\a" && dirName(L"b.exe").empty() && dirName(L"").empty());
}

void testWildcards() {
    struct {
        const wchar_t *pattern, *text;
        bool match;
    } cases[] = {
        {L"", L"", true},
        {L"", L"a", false},
        {L"*", L"", true},
        {L"*", L"anything", true},
        {L"?", L"", false},
        {L"?", L"a", true},
        {L"a?c", L"ABC", true},
        {L"a?c", L"ac", false},
        {L"*.EXE", L"x.exe", true},
        {L"*.exe", L"x.exe2", false},
        {L"a*b*c", L"aXbYc", true},
        {L"a*b*c", L"acb", false},
        {L"**x**", L"x", true},
        {L"ab*", L"a", false},
        {L"*ab", L"aab", true},
        {L"a*", L"a", true},
        {L"svc?ost", L"svchost", true},
    };
    for (const auto& c : cases)
        expect(wildcardMatchI(c.pattern, c.text) == c.match,
               format(L"\"%s\" %s \"%s\"", c.pattern, c.match ? L"matches" : L"does not match", c.text));
    // A pattern typed by somebody must not take for ever: this one would, if every way to match were tried.
    std::wstring pattern;
    for (int i = 0; i < 40; ++i)
        pattern += L"*a";
    const std::wstring text(5000, L'a');
    CHECK(wildcardMatchI(pattern, text) && !wildcardMatchI(pattern + L"b", text));
}

// ---------------------------------------------------------------- numbers and times
// Numbers are written the way this user's Windows writes them. Windows itself says how: it is asked
// for the decimal sign, and to group the digits of a whole number.
std::wstring decimalSign() {
    wchar_t sign[16] = L".";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, sign, _countof(sign));
    return sign;
}
std::wstring grouped(u64 n) {
    wchar_t text[128] = L"";
    if (!GetNumberFormatEx(LOCALE_NAME_USER_DEFAULT, 0, std::to_wstring(n).c_str(), nullptr, text, _countof(text)))
        abandon(L"Windows does not format numbers");
    std::wstring s = text;
    // (it adds ".00")
    if (const size_t decimals = s.rfind(decimalSign()); decimals != std::wstring::npos && s.size() - decimals < 12)
        s.resize(decimals);
    for (wchar_t& c : s)
        if (c == 0x00A0 || c == 0x202F) c = L' ';   // the blanks some languages group with
    return s;
}
// `wanted` is written with a point.
void checkNumber(const std::wstring& got, std::wstring wanted, const wchar_t* what,
                 const std::source_location& at = std::source_location::current()) {
    if (const size_t point = wanted.find(L'.'); point != std::wstring::npos) wanted.replace(point, 1, decimalSign());
    checkText(got, wanted.c_str(), what, at);
}

void testFormats() {
    checkNumber(fmtBytes(0), L"0 B", L"bytes: none");
    checkNumber(fmtBytes(1023), L"1023 B", L"bytes: below a KB");
    checkNumber(fmtBytes(1024), L"1.00 KB", L"bytes: one KB");
    checkNumber(fmtBytes(10240), L"10.0 KB", L"bytes: three digits");
    checkNumber(fmtBytes(1048064), L"1.00 MB", L"bytes: rounds up into the next unit");
    checkNumber(fmtBytes(5368709120ull), L"5.00 GB", L"bytes: GB");
    checkNumber(fmtBytes(~0ull), L"16384 PB", L"bytes: the largest number there is");
    checkNumber(fmtRate(0), L"0 B/s", L"rate: none");
    checkNumber(fmtRate(-5), L"0 B/s", L"rate: a negative one");
    checkNumber(fmtRate(1536), L"1.50 KB/s", L"rate: KB");
    checkNumber(fmtBitRate(999), L"999 bps", L"bit rate: below a thousand");
    checkNumber(fmtBitRate(12345678), L"12.3 Mbps", L"bit rate: Mbps");
    checkNumber(fmtPercent(12.345), L"12.3%", L"percent");
    checkNumber(fmtPercent(100, 0), L"100%", L"percent without decimals");
    checkText(fmtCount(0), L"0", L"count: none");
    checkText(fmtCount(999), L"999", L"count: three digits");
    for (const u64 n : {u64(1000), u64(12345), u64(123456), u64(12345678), ~u64(0)})
        checkText(fmtCount(n), grouped(n).c_str(), L"count: grouped as the user has it");
    checkNumber(fmtCompact(999), L"999", L"compact: below a thousand");
    checkNumber(fmtCompact(12.5), L"12.5", L"compact: a fraction");
    checkNumber(fmtCompact(12900), L"12.9K", L"compact: thousands");
    checkNumber(fmtCompact(4200000), L"4.2M", L"compact: millions");
    checkNumber(fmtCompact(-12900), L"-12.9K", L"compact: negative");
    checkNumber(fmtDuration(0), L"00:00:00", L"duration: none");
    checkNumber(fmtDuration(90061), L"1d 01:01:01", L"duration: a day");
    checkNumber(fmtDurationShort(2.4), L"2.4s", L"short duration: seconds");
    checkNumber(fmtDurationShort(192), L"3m 12s", L"short duration: minutes");
    checkNumber(fmtDurationShort(18120), L"5h 02m", L"short duration: hours");
    checkNumber(fmtDurationShort(273600), L"3d 4h", L"short duration: days");
    checkNumber(fmtCpuTime(37234500000ull), L"1:02:03.45", L"processor time");
    checkText(fmtHex(255), L"0xFF", L"hexadecimal");
    checkText(fmtHex(255, 4), L"0x00FF", L"hexadecimal with leading zeros");
    checkNumber(fmtFrequency(3420), L"3.42 GHz", L"frequency: GHz");
    checkNumber(fmtFrequency(800), L"800 MHz", L"frequency: MHz");

    // Figures that are not numbers come out of divisions by zero. They are shown as "-"; they must not
    // index a table of units or be turned into an integer. Nor may numbers beyond all reason.
    for (const double v : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity()})
        for (const std::wstring& text : {fmtCompact(v), fmtRate(v), fmtBitRate(v), fmtPercent(v), fmtDurationShort(v),
                                         fmtFrequency(v), fmtNumber(v, 1)})
            checkText(text, L"-", L"a figure that is no number");
    for (const double v : {1e300, -1e300})
        for (const std::wstring& text :
             {fmtCompact(v), fmtRate(v), fmtBitRate(v), fmtPercent(v), fmtDurationShort(v), fmtFrequency(v)})
            expect(!text.empty() && text.size() < 340, L"a number beyond all reason still gives text of sane length",
                   format(L"%g -> %zu characters", v, text.size()));
}

void testTimes() {
    CHECK(fmtFileTime(0).empty());
    CHECK(fmtFileTime(~0ull, true, true).size() < 64);   // (a year no calendar has: nothing, or something short)
    // Winter and summer of the same year: local time by the rules that were in force on that day.
    for (const int month : {1, 7}) {
        SYSTEMTIME utc{};
        utc.wYear = 2026;
        utc.wMonth = static_cast<WORD>(month);
        utc.wDay = 15;
        utc.wHour = 12;
        utc.wMinute = 34;
        utc.wSecond = 56;
        utc.wMilliseconds = 789;
        SYSTEMTIME local{};
        FILETIME ft{};
        if (!SystemTimeToFileTime(&utc, &ft) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
            abandon(L"Windows does not convert times");
        const u64 t = fileTimeToU64(ft);
        const std::wstring clock = format(L"%02d:%02d:%02d", local.wHour, local.wMinute, local.wSecond),
                           date = format(L"%04d-%02d-%02d ", local.wYear, local.wMonth, local.wDay);
        checkText(fmtFileTime(t), (date + clock).c_str(), month == 1 ? L"a time in January" : L"a time in July");
        checkText(fmtFileTime(t, false), clock.c_str(), L"... without the date");
        checkText(fmtFileTime(t, false, true), (clock + L".789").c_str(), L"... with milliseconds");
    }
    const u64 a = nowFileTime(), b = nowFileTime();
    const double x = monotonicSeconds(), y = monotonicSeconds();
    CHECK(a != 0 && b >= a && y >= x);
    CHECK(msSinceProcessStart() > 0);
}

// ---------------------------------------------------------------- paths and the system
void testPaths() {
    const std::wstring windows = windowsDir();
    CHECK(windows.size() > 3 && windows[1] == L':' && fileExists(windows + L"\\System32\\ntdll.dll"));
    CHECK(fileExists(exePath()) && endsWithI(exePath(), L".exe"));

    CHECK(ntPathToDos(L"").empty());
    CHECK(ntPathToDos(L"\\??\\C:\\x\\y.exe") == L"C:\\x\\y.exe");
    CHECK(equalsI(ntPathToDos(L"\\SystemRoot\\System32\\x.sys"), windows + L"\\System32\\x.sys"));
    CHECK(ntPathToDos(L"\\Device\\Mup\\server\\share\\x") == L"\\\\server\\share\\x");
    CHECK(ntPathToDos(L"\\??\\UNC\\server\\share\\x") == L"\\\\server\\share\\x" &&
          ntPathToDos(L"\\\\?\\UNC\\server\\share\\x") == L"\\\\server\\share\\x");
    // a mapped drive
    CHECK(ntPathToDos(L"\\Device\\Mup\\;Z:0000000000012345\\server\\share\\x") == L"\\\\server\\share\\x");
    // there is no shorter way to say this one
    CHECK(ntPathToDos(L"\\??\\Volume{1234}\\x") == L"\\\\?\\Volume{1234}\\x");
    CHECK(ntPathToDos(L"\\SystemRootFoo\\x") == L"\\SystemRootFoo\\x");
    CHECK(ntPathToDos(L"C:\\already\\there") == L"C:\\already\\there");
    CHECK(ntPathToDos(L"\\Device\\NoSuchDevice\\x") == L"\\Device\\NoSuchDevice\\x");   // unknown: as it is
    // The volume Windows is on, by its device name.
    wchar_t device[512] = L"";
    const std::wstring drive = windows.substr(0, 2);
    if (QueryDosDeviceW(drive.c_str(), device, _countof(device)) && startsWithI(device, L"\\Device\\")) {
        CHECK(equalsI(ntPathToDos(std::wstring(device) + L"\\a\\b"), drive + L"\\a\\b"));
        // a longer number is another volume
        CHECK(ntPathToDos(std::wstring(device) + L"9999\\a") != drive + L"9999\\a");
    } else {
        skip(L"a path on the Windows volume", L"the drive has no device name of its own");
    }

    CHECK(equalsI(expandEnv(L"%SystemRoot%\\x"), windows + L"\\x"));
    CHECK(expandEnv(L"plain") == L"plain" && expandEnv(L"%TW_NO_SUCH_VARIABLE%") == L"%TW_NO_SUCH_VARIABLE%");

    // From the root on: what somebody typed, or gave on a command line.
    CHECK(fullPath(L"").empty() && fullPath(L"C:\\a\\b") == L"C:\\a\\b" && fullPath(L"C:/a/b") == L"C:\\a\\b");
    CHECK(fullPath(L"C:\\a\\.\\b\\..\\\\x") == L"C:\\a\\x" && fullPath(L"C:\\a\\..\\..\\..\\x") == L"C:\\x");
    CHECK(fullPath(L"\\\\server\\share\\a\\..\\x") == L"\\\\server\\share\\x" &&
          fullPath(L"//server/share/x") == L"\\\\server\\share\\x");
    const std::wstring longOne = L"C:\\" + std::wstring(20000, L'x');
    CHECK(fullPath(longOne) == longOne);
    std::wstring here(32768, L'\0');
    here.resize(GetCurrentDirectoryW(static_cast<DWORD>(here.size()), here.data()));
    if (here.size() >= 3 && here[1] == L':') {
        if (here.back() == L'\\') here.pop_back();
        const std::wstring above = here.size() > 2 ? here.substr(0, here.find_last_of(L'\\')) : here;
        CHECK(fullPath(L"x.txt") == here + L"\\x.txt" && fullPath(L".\\x") == here + L"\\x" &&
              fullPath(L"..\\x") == above + L"\\x");
        CHECK(fullPath(here.substr(0, 2) + L"x") == here + L"\\x" && fullPath(L"\\x") == here.substr(0, 2) + L"\\x" &&
              fullPath(L"/") == here.substr(0, 2) + L"\\");
    } else {
        skip(L"paths that count from the current folder", L"the current folder is not on a drive");
    }

    CHECK(!errorMessage(ERROR_ACCESS_DENIED).empty() &&
          errorMessage(ERROR_ACCESS_DENIED) != errorMessage(ERROR_FILE_NOT_FOUND));
    CHECK(!errorMessage(0xDEADBEEF).empty());
    CHECK(errorMessage(ERROR_ACCESS_DENIED).find_first_of(L"\r\n") == std::wstring::npos);
}

// What the program knows about Windows by heart, or remembers.
void testSystem() {
    int wrong = 0;
    for (const auto& [name, number] : knownPrivileges()) {
        LUID luid{};
        const bool same = LookupPrivilegeValueW(nullptr, name, &luid) && luid.HighPart == 0 && luid.LowPart == number;
        if (!same) note(L"%s: the program says %lu, Windows says %lu", name, number, luid.LowPart);
        wrong += !same;
    }
    expect(!knownPrivileges().empty() && wrong == 0, L"the numbers of the privileges are those of this Windows");
    // A DLL that is not there is not there the second time either; one that is, is.
    for (int i = 0; i < 2; ++i)
        CHECK(!haveDll(L"TaskWardenTest_no_such.dll") && haveDll(L"advapi32.dll") && haveDll(L"ADVAPI32.DLL"));
}

// Accounts by their id, and the ones nobody knows.
void testAccounts() {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(sid);
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &size))
        abandon(L"Windows makes no id for its own account");
    std::wstring name, domain;
    CHECK(sidToString(sid) == L"S-1-5-18" && lookupSid(sid, name, domain) && !name.empty() && name != L"S-1-5-18");
    // An account of a computer that does not exist.
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID stranger = nullptr;
    if (!AllocateAndInitializeSid(&nt, 5, SECURITY_NT_NON_UNIQUE, 1, 2, 3, 4, 0, 0, 0, &stranger))
        abandon(L"no account id");
    const ScopeExit release{[&] {
        FreeSid(stranger);
    }};
    // (the second time from memory)
    for (int i = 0; i < 2; ++i)
        CHECK(!lookupSid(stranger, name, domain) && name == L"S-1-5-21-1-2-3-4" && domain.empty());
    CHECK(sidToString(nullptr).empty());
}

// Values that other programs wrote into the registry, whole and damaged.
void testRegistry() {
    Sandbox::get();
    const RegPath key = reg::userKey(L"common_test");
    HKEY h = nullptr;
    if (RegCreateKeyExW(key.root, key.path.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &h,
                        nullptr) != ERROR_SUCCESS)
        abandon(L"cannot make the sandbox key");
    const ScopeExit close{[&] {
        RegCloseKey(h);
    }};
    const auto put = [&](const wchar_t* name, DWORD type, const void* data, size_t bytes) {
        if (RegSetValueExW(h, name, 0, type, static_cast<const BYTE*>(data), static_cast<DWORD>(bytes)) !=
            ERROR_SUCCESS)
            abandon(L"cannot write the value " + std::wstring(name));
    };
    const std::wstring large(100000, L'z');
    put(L"plain", REG_SZ, L"text", 10);
    put(L"expand", REG_EXPAND_SZ, L"%SystemRoot%", 26);
    put(L"unterminated", REG_SZ, L"text!", 8);   // four characters and no end
    put(L"odd", REG_SZ, "a\0b\0c", 5);           // half a character at the end
    put(L"nothing", REG_SZ, L"", 0);
    put(L"tail", REG_SZ, L"a\0secret", 18);   // text after the end
    put(L"large", REG_SZ, large.c_str(), (large.size() + 1) * 2);
    put(L"binary", REG_BINARY, L"text", 10);
    const DWORD seven = 7;
    put(L"number", REG_DWORD, &seven, 4);
    put(L"short number", REG_DWORD, &seven, 2);
    put(L"long number", REG_DWORD, L"1234", 8);

    const auto text = [&](const wchar_t* name) {
        std::wstring out = L"(untouched)";
        return regReadString(key.root, key.path.c_str(), name, out) ? out : L"(refused) " + out;
    };
    checkText(text(L"plain"), L"text", L"text is read");
    CHECK(equalsI(text(L"expand"), windowsDir()));
    checkText(text(L"unterminated"), L"text", L"text without an end is read up to its length");
    CHECK(text(L"odd").starts_with(L"ab"));
    checkText(text(L"nothing"), L"", L"an empty value is empty");
    checkText(text(L"tail"), L"a", L"text ends at its end mark");
    CHECK(text(L"large") == large);
    checkText(text(L"binary"), L"(refused) (untouched)", L"a value that is not text is refused");
    put(L"list", REG_MULTI_SZ, L"one\0two\0", 18);
    checkText(text(L"list"), L"(refused) (untouched)", L"a list of texts is not one text");
    std::wstring raw;
    // left for the caller to fill in
    CHECK(regReadStringRaw(key.root, key.path.c_str(), L"expand", raw) && raw == L"%SystemRoot%");
    checkText(text(L"missing"), L"(refused) (untouched)", L"a value that is not there is refused");

    const auto number = [&](const wchar_t* name) {
        DWORD out = 99;
        return regReadDword(key.root, key.path.c_str(), name, out) ? static_cast<i64>(out) : -static_cast<i64>(out);
    };
    CHECK(number(L"number") == 7);
    CHECK(number(L"plain") == -99 && number(L"long number") == -99 && number(L"missing") == -99);
    CHECK(number(L"short number") == 7 || number(L"short number") == -99);
}

// ---------------------------------------------------------------- values that are set once
void testSetOnce() {
    // (Each a variable of its own: what is tested is a state that cannot be undone.)
    static constinit SetOnce<std::wstring> value;
    static constinit SetOnce<std::wstring> readFirst;
    static constinit SetOnce<std::wstring> never;
    static constinit SetOnce<std::wstring> raced;
    CHECK(value.set(L"one") && value.get() == L"one");
    CHECK(!value.set(L"two") && value.get() == L"one");
    // whoever read "nothing" is not contradicted
    CHECK(readFirst.get().empty() && !readFirst.set(L"late") && readFirst.get().empty());
    CHECK(never.get().empty() && &never.get() == &never.get());
    // Several at once: one of them has its way, and everybody sees the same.
    std::atomic<int> accepted{0}, different{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            while (!go.load())
                std::this_thread::yield();
            if (t % 2) accepted += raced.set(L"set by " + std::to_wstring(t));
            const std::wstring first = raced.get();
            for (int i = 0; i < 1000; ++i)
                different += raced.get() != first;
        });
    go = true;
    for (std::thread& t : threads)
        t.join();
    CHECK(different == 0 && accepted <= 1 && (accepted == 1) == !raced.get().empty());
}

// What the setters that go by it do about a mistake of the program: they end it. The mistake is made by
// a copy of this test program, in a folder of the test's.
int makeMistake(const std::wstring& which, const std::wstring& folder) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const std::wstring pipe = L"TaskWarden-report-0123456789abcdef0123456789abcdef";   // (one that nobody listens at)
    if (which == L"data-folder-twice") {
        hooks::setAppDataRoot(folder);
        hooks::setAppDataRoot(folder);
    } else if (which == L"sandbox-twice") {
        hooks::enterSandbox(folder);
        hooks::enterSandbox(folder);
    } else if (which == L"sandbox-late") {
        if (reg::userKey(L"x").path != L"x") return kExitFailed;   // (only its name: nothing is opened)
        hooks::enterSandbox(folder);
    } else if (which == L"report-twice") {
        setElevatedReportPipe(pipe);
        setElevatedReportPipe(pipe);
    } else if (which == L"none") {
        hooks::enterSandbox(folder);
        hooks::setAppDataRoot(folder);
        setElevatedReportPipe(pipe);
        if (hooks::sandboxFolder() != folder || appDataDir() != folder + L"\\" + product::kName) return kExitFailed;
    }
    return kExitPassed;
}
void testMistakes() {
    constexpr DWORD kFastFail = 0xC0000409;   // STATUS_STACK_BUFFER_OVERRUN: what __fastfail ends a process with
    const TempFolder folder(L"mistakes");
    for (const wchar_t* which : {L"none", L"data-folder-twice", L"sandbox-twice", L"sandbox-late", L"report-twice"}) {
        Child copy;
        copy.start(exePath(), std::wstring(L"mistake ") + which + L" \"" + folder.path() + L"\"");
        const DWORD wanted = which == std::wstring_view(L"none") ? DWORD(kExitPassed) : kFastFail;
        const bool ended = copy.waitForEnd(60000);
        expect(ended && copy.exitCode() == wanted, std::wstring(L"ends as it should: ") + which,
               format(L"exit code 0x%08lX", copy.exitCode()));
    }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && !wcscmp(argv[1], L"mistake")) return makeMistake(argv[2], argv[3]);
    return runCases(argc, argv, L"common_test",
                    {{L"conversion", L"UTF-8, UTF-16 and format()", testConversion},
                     {L"comparison", L"comparing without regard to case", testComparison},
                     {L"pieces", L"trimming, splitting, names of files and folders", testPieces},
                     {L"wildcards", L"patterns with * and ?", testWildcards},
                     {L"formats", L"numbers as people read them", testFormats},
                     {L"times", L"dates and clocks", testTimes},
                     {L"paths", L"paths, the environment, error messages", testPaths},
                     {L"system", L"what the program knows about Windows by heart", testSystem},
                     {L"accounts", L"names of accounts", testAccounts},
                     {L"registry", L"values in the registry, whole and damaged", testRegistry},
                     {L"set-once", L"values that are decided once for the whole process", testSetOnce},
                     {L"mistakes", L"a program that decides one of them twice, or too late, ends", testMistakes}});
}
