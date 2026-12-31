#include "core/common_fmt.h"

#include <algorithm>
#include <cmath>
#include <mutex>

#include "core/common_text.h"

namespace tw {

namespace {

constexpr wchar_t kNoNumber[] = L"-";

// ================================================================ the user's way of writing numbers
struct NumberStyle {
    std::wstring decimal = L".", group = L",";
    // digits in the group next to the decimal sign, and in those before it; 0: no groups
    size_t nearest = 3, further = 3;
};

std::wstring localeText(LCTYPE what, const wchar_t* otherwise) {
    wchar_t buf[16];
    const int n = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, what, buf, _countof(buf));   // counts the terminator
    std::wstring text = n > 1 ? std::wstring(buf, (size_t)n - 1) : std::wstring(otherwise);
    // Some languages group with a no-break space, wide or narrow. The narrow one is missing in many
    // fonts (the built-in one of the rescue screen ends at U+00FF); an ordinary space reads the same.
    for (wchar_t& c : text)
        if (c == 0x00A0 || c == 0x202F) c = L' ';
    return text;
}

NumberStyle readNumberStyle() {
    NumberStyle s;
    s.decimal = localeText(LOCALE_SDECIMAL, L".");
    s.group = localeText(LOCALE_STHOUSAND, L",");
    // "3;0": groups of three throughout. "3;2;0": three digits, then twos. "3": one group only.
    const std::vector<std::wstring> sizes = split(localeText(LOCALE_SGROUPING, L"3;0"), L';');
    const auto size = [&](size_t i) -> size_t {
        return i < sizes.size() && !sizes[i].empty() && sizes[i][0] >= L'0' && sizes[i][0] <= L'9'
                   ? (size_t)(sizes[i][0] - L'0')
                   : 0;
    };
    s.nearest = size(0);
    s.further = sizes.size() < 2 ? 0 : size(1) ? size(1) : s.nearest;
    return s;
}

const NumberStyle& numberStyle() {
    // never destroyed: threads may format to the very end
    static const NumberStyle& style = *new NumberStyle(readNumberStyle());
    return style;
}

// `v` must be finite.
std::wstring decimalText(double v, int decimals) {
    std::wstring s = format(L"%.*f", decimals, v);
    if (const size_t point = s.find(L'.'); point != std::wstring::npos) s.replace(point, 1, numberStyle().decimal);
    return s;
}

std::wstring threeDigits(double v, const wchar_t* unit) {
    return decimalText(v, v < 9.995 ? 2 : v < 99.95 ? 1 : 0) + L" " + unit;
}

// ================================================================ local time
// How far local time was from UTC at `utc`, in 100 ns units; false when `utc` is no date. Windows
// looks the rules of the year up on every call, and lists show one time per row, so the answers are
// kept for a while (not for good: the user may travel). One answer serves a quarter of an hour, the
// finest step at which any place on earth changes its clocks.
bool localOffset(u64 utc, i64& offset) {
    constexpr u64 kQuarter = 15ull * 60 * 10'000'000;
    constexpr u64 kKeepMs = 60'000;
    struct Slot {
        u64 quarter = ~0ull;
        u64 readAt = 0;
        i64 offset = 0;
    };
    static std::mutex mu;
    static Slot slots[64];

    const u64 quarter = utc / kQuarter, now = GetTickCount64();
    Slot& slot = slots[quarter % _countof(slots)];
    {
        std::lock_guard lk(mu);
        if (slot.quarter == quarter && now - slot.readAt < kKeepMs) {
            offset = slot.offset;
            return true;
        }
    }
    const u64 start = quarter * kQuarter;
    const FILETIME from{(DWORD)start, (DWORD)(start >> 32)};
    SYSTEMTIME there, here;
    FILETIME to;
    if (!FileTimeToSystemTime(&from, &there) || !SystemTimeToTzSpecificLocalTimeEx(nullptr, &there, &here) ||
        !SystemTimeToFileTime(&here, &to))
        return false;
    offset = (i64)((u64)to.dwHighDateTime << 32 | to.dwLowDateTime) - (i64)start;
    std::lock_guard lk(mu);
    slot = {quarter, now, offset};
    return true;
}

}   // namespace

// ================================================================ numbers
std::wstring fmtNumber(double v, int decimals) {
    return std::isfinite(v) ? decimalText(v, decimals) : std::wstring(kNoNumber);
}

std::wstring fmtBytes(u64 bytes) {
    static const wchar_t* const units[] = {L"B", L"KB", L"MB", L"GB", L"TB", L"PB"};
    if (bytes < 1024) return format(L"%llu B", bytes);
    double v = (double)bytes;
    size_t u = 0;
    while (v >= 1023.5 && u + 1 < _countof(units)) {
        v /= 1024.0;
        ++u;
    }
    return threeDigits(v, units[u]);
}

std::wstring fmtRate(double bps) {
    static const wchar_t* const units[] = {L"B/s", L"KB/s", L"MB/s", L"GB/s", L"TB/s"};
    if (!std::isfinite(bps)) return kNoNumber;
    bps = std::max(bps, 0.0);
    if (bps < 1024) return format(L"%.0f B/s", bps);
    size_t u = 0;
    while (bps >= 1023.5 && u + 1 < _countof(units)) {
        bps /= 1024.0;
        ++u;
    }
    return threeDigits(bps, units[u]);
}

std::wstring fmtBitRate(double bits) {
    static const wchar_t* const units[] = {L"bps", L"Kbps", L"Mbps", L"Gbps", L"Tbps"};
    if (!std::isfinite(bits)) return kNoNumber;
    bits = std::max(bits, 0.0);
    if (bits < 1000) return format(L"%.0f bps", bits);
    size_t u = 0;
    while (bits >= 999.5 && u + 1 < _countof(units)) {
        bits /= 1000.0;
        ++u;
    }
    return threeDigits(bits, units[u]);
}

std::wstring fmtPercent(double pct, int decimals) {
    return std::isfinite(pct) ? decimalText(pct, decimals) + L"%" : std::wstring(kNoNumber);
}

std::wstring fmtCount(u64 n) {
    const NumberStyle& style = numberStyle();
    std::wstring out = format(L"%llu", n);
    size_t at = out.size(), step = style.nearest;
    while (step && at > step) {
        at -= step;
        out.insert(at, style.group);
        step = style.further;
    }
    return out;
}

std::wstring fmtCompact(double n) {
    if (!std::isfinite(n)) return kNoNumber;
    if (std::fabs(n) < 1000) return decimalText(n, n == std::floor(n) ? 0 : 1);
    static const wchar_t* const units[] = {L"K", L"M", L"B", L"T"};
    size_t u = 0;
    n /= 1000.0;
    while (std::fabs(n) >= 999.95 && u + 1 < _countof(units)) {
        n /= 1000.0;
        ++u;
    }
    return decimalText(n, std::fabs(n) < 99.95 ? 1 : 0) + units[u];
}

std::wstring fmtHex(u64 v, int minDigits) {
    return format(L"0x%0*llX", minDigits, v);
}

std::wstring fmtFrequency(double mhz) {
    if (!std::isfinite(mhz)) return kNoNumber;
    return mhz >= 1000 ? decimalText(mhz / 1000.0, 2) + L" GHz" : format(L"%.0f MHz", mhz);
}

// ================================================================ times
std::wstring fmtDuration(u64 s) {
    const u64 d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60, sec = s % 60;
    if (d) return format(L"%llud %02llu:%02llu:%02llu", d, h, m, sec);
    return format(L"%02llu:%02llu:%02llu", h, m, sec);
}

std::wstring fmtDurationShort(double s) {
    constexpr double kLongest = 1e12;   // some 30,000 years: keeps the conversion below defined
    if (!std::isfinite(s)) return kNoNumber;
    s = std::clamp(s, 0.0, kLongest);
    if (s < 60) return decimalText(s, 1) + L"s";
    const u64 t = (u64)s;
    if (t < 3600) return format(L"%llum %02llus", t / 60, t % 60);
    if (t < 86400) return format(L"%lluh %02llum", t / 3600, (t % 3600) / 60);
    return format(L"%llud %lluh", t / 86400, (t % 86400) / 3600);
}

std::wstring fmtCpuTime(u64 t) {
    const u64 cs = t / 100000;   // hundredths of a second
    const u64 h = cs / 360000, m = (cs / 6000) % 60, s = (cs / 100) % 60, c = cs % 100;
    return format(L"%llu:%02llu:%02llu", h, m, s) + numberStyle().decimal + format(L"%02llu", c);
}

std::wstring fmtFileTime(u64 ft, bool withDate, bool withMs) {
    i64 offset = 0;
    if (!ft || !localOffset(ft, offset)) return {};
    const u64 local = ft + (u64)offset;
    const FILETIME f{(DWORD)local, (DWORD)(local >> 32)};
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&f, &st)) return {};
    std::wstring out;
    if (withDate) out = format(L"%04d-%02d-%02d ", st.wYear, st.wMonth, st.wDay);
    out += format(L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    if (withMs) out += format(L".%03d", st.wMilliseconds);
    return out;
}

}   // namespace tw
