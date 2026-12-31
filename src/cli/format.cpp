// How tw writes things: columns of the right width, JSON.
#include "cli/cli.h"

#include <cmath>

namespace tw::cli {
namespace {

struct Range {
    u32 first, last;
};
// Characters that take two columns on a console: East Asian ones and emoji. Where the exact width
// depends on the font or the version of Windows, the wider answer is given: a line that is cut a
// little early does no harm, one that wraps breaks a view that redraws in place.
constexpr Range kWide[] = {
    {0x1100, 0x115F},   {0x231A, 0x231B},   {0x2329, 0x232A},   {0x23E9, 0x23EC},   {0x23F0, 0x23F3},
    {0x25FD, 0x25FE},   {0x2614, 0x2615},   {0x2648, 0x2653},   {0x267F, 0x267F},   {0x2693, 0x2693},
    {0x26A1, 0x26A1},   {0x26AA, 0x26AB},   {0x26BD, 0x26BE},   {0x26C4, 0x26C5},   {0x26CE, 0x26CE},
    {0x26D4, 0x26D4},   {0x26EA, 0x26EA},   {0x26F2, 0x26F5},   {0x26FA, 0x26FA},   {0x26FD, 0x26FD},
    {0x2705, 0x2705},   {0x270A, 0x270B},   {0x2728, 0x2728},   {0x274C, 0x274C},   {0x274E, 0x274E},
    {0x2753, 0x2757},   {0x2795, 0x2797},   {0x27B0, 0x27B0},   {0x27BF, 0x27BF},   {0x2B1B, 0x2B1C},
    {0x2B50, 0x2B50},   {0x2B55, 0x2B55},   {0x2E80, 0x303E},   {0x3041, 0x4DBF},   {0x4E00, 0xA4CF},
    {0xA960, 0xA97F},   {0xAC00, 0xD7A3},   {0xF900, 0xFAFF},   {0xFE10, 0xFE19},   {0xFE30, 0xFE6F},
    {0xFF00, 0xFF60},   {0xFFE0, 0xFFE6},   {0x16FE0, 0x18CFF}, {0x1AFF0, 0x1B2FF}, {0x1F004, 0x1F004},
    {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F200, 0x1F64F}, {0x1F680, 0x1F6FF},
    {0x1F7E0, 0x1F7FF}, {0x1F900, 0x1F9FF}, {0x1FA70, 0x1FAFF}, {0x20000, 0x3FFFD}};
// Characters that take none: they change or join the one before them.
constexpr Range kNoWidth[] = {
    {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD},   {0x05BF, 0x05BF},  {0x05C1, 0x05C2}, {0x05C4, 0x05C5},
    {0x0610, 0x061A}, {0x064B, 0x065F}, {0x0670, 0x0670},   {0x06D6, 0x06DC},  {0x06DF, 0x06E4}, {0x06E7, 0x06E8},
    {0x06EA, 0x06ED}, {0x0E31, 0x0E31}, {0x0E34, 0x0E3A},   {0x0E47, 0x0E4E},  {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF},
    {0x200B, 0x200F}, {0x2060, 0x2064}, {0x20D0, 0x20F0},   {0x302A, 0x302D},  {0x3099, 0x309A}, {0xFE00, 0xFE0F},
    {0xFE20, 0xFE2F}, {0xFEFF, 0xFEFF}, {0x1F3FB, 0x1F3FF}, {0xE0100, 0xE01EF}};

template <size_t N>
bool among(const Range (&ranges)[N], u32 c) {   // (they are in order)
    const Range* end = ranges + N;
    const Range* r = std::lower_bound(ranges, end, c, [](const Range& x, u32 v) { return x.last < v; });
    return r != end && c >= r->first;
}

// The character at `i`, and how many units of the string it takes.
u32 characterAt(std::wstring_view s, size_t i, size_t& units) {
    units = 1;
    if (!IS_HIGH_SURROGATE(s[i]) || i + 1 >= s.size() || !IS_LOW_SURROGATE(s[i + 1])) return s[i];
    units = 2;
    return 0x10000 + (((u32)s[i] - 0xD800) << 10) + ((u32)s[i + 1] - 0xDC00);
}

int cellsOf(u32 c) {
    if (c < kNoWidth[0].first) return 1;
    return among(kNoWidth, c) ? 0 : among(kWide, c) ? 2 : 1;
}

}   // namespace

int cells(std::wstring_view text) {
    int n = 0;
    for (size_t i = 0, units = 0; i < text.size(); i += units)
        n += cellsOf(characterAt(text, i, units));
    return n;
}

std::wstring prefix(std::wstring_view text, int width) {
    size_t i = 0;
    for (size_t units = 0; i < text.size(); i += units) {
        width -= cellsOf(characterAt(text, i, units));
        if (width < 0) break;
    }
    return std::wstring(text.substr(0, i));
}

std::wstring cut(std::wstring_view text, int width) {
    if (width <= 0) return {};
    return cells(text) <= width ? std::wstring(text) : prefix(text, width - 1) + L"\u2026";
}

std::wstring fit(std::wstring_view text, int width, bool right) {
    if (width <= 0) return {};
    const std::wstring s = cut(safe(text), width);
    const std::wstring pad((size_t)std::max(0, width - cells(s)), L' ');
    return right ? pad + s : s + pad;
}

std::wstring clipped(std::wstring_view text, int width) {
    constexpr int kEnoughToRead = 20;
    return consoleWidth() && width >= kEnoughToRead ? cut(safe(text), width) : safe(text);
}

Table::Table(std::vector<Column> columns) : columns_(std::move(columns)) {
    for (const Column& c : columns_)
        fixedWidth_ += c.gap + c.width;
}

std::wstring Table::header(int limit) const {
    std::vector<std::wstring> titles;
    for (const Column& c : columns_)
        titles.push_back(c.title);
    return row(titles, limit);
}

std::wstring Table::row(const std::vector<std::wstring>& values, int limit) const {
    std::wstring line;
    for (size_t i = 0; i < columns_.size() && i < values.size(); ++i) {
        const Column& c = columns_[i];
        line.append((size_t)c.gap, L' ');
        if (c.width)
            line += fit(values[i], c.width, c.right);
        else
            line += limit ? cut(safe(values[i]), limit - fixedWidth_) : safe(values[i]);
    }
    return limit ? prefix(line, limit) : line;
}

JsonObject& JsonObject::json(const wchar_t* key, std::wstring_view written) {
    if (!members_.empty()) members_ += L",";
    members_ += jsonString(key) + L":";
    members_ += written;
    return *this;
}

JsonObject& JsonObject::text(const wchar_t* key, std::wstring_view value) {
    return json(key, jsonString(value));
}
JsonObject& JsonObject::flag(const wchar_t* key, bool value) {
    return json(key, value ? L"true" : L"false");
}

JsonObject& JsonObject::number(const wchar_t* key, double value) {
    if (!std::isfinite(value)) return json(key, L"null");
    const bool whole = value == std::floor(value) && std::abs(value) < 9e15;   // (a double is exact up to there)
    return json(key, whole ? format(L"%.0f", value) : format(L"%.3f", value));
}

std::wstring jsonList(const std::vector<std::wstring>& items) {
    std::wstring o = L"[";
    for (size_t i = 0; i < items.size(); ++i)
        o += (i ? L"," : L"") + items[i];
    return o + L"]";
}

std::wstring jsonLines(const std::vector<std::wstring>& items) {
    std::wstring o = L"[\n";
    for (size_t i = 0; i < items.size(); ++i)
        o += L"  " + items[i] + (i + 1 < items.size() ? L",\n" : L"\n");
    return o + L"]\n";
}

}   // namespace tw::cli
