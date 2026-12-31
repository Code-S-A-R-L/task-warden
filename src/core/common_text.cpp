#include "core/common_text.h"

#include "core/nt.h"

#include <climits>
#include <cwchar>
#include <cwctype>

namespace tw {

namespace {

std::wstring widenFrom(UINT codePage, std::string_view s) {
    if (s.empty() || s.size() > INT_MAX) return {};
    const int length = (int)s.size();
    const int n = MultiByteToWideChar(codePage, 0, s.data(), length, nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(codePage, 0, s.data(), length, out.data(), n);
    return out;
}

inline wchar_t lowerFast(wchar_t c) {
    if (c < 128) return (c >= L'A' && c <= L'Z') ? wchar_t(c + 32) : c;
    return nt::RtlDowncaseUnicodeChar(c);
}

}   // namespace

std::wstring widen(std::string_view s) {
    return widenFrom(CP_UTF8, s);
}
std::wstring widenAnsi(std::string_view s) {
    return widenFrom(CP_ACP, s);
}

std::string narrow(std::wstring_view s) {
    if (s.empty() || s.size() > INT_MAX) return {};
    const int length = (int)s.size();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), length, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), length, out.data(), n, nullptr, nullptr);
    return out;
}

// ================================================================ format
std::wstring vformat(_In_z_ _Printf_format_string_ const wchar_t* fmt, va_list args) {
    // Every pass over the arguments gets a copy of its own: a va_list can be read once.
    wchar_t stack[512];
    va_list pass;
    va_copy(pass, args);
    const int n = _vsnwprintf_s(stack, _countof(stack), _TRUNCATE, fmt, pass);
    va_end(pass);
    if (n >= 0) return std::wstring(stack, static_cast<size_t>(n));

    va_copy(pass, args);
    const int need = _vscwprintf(fmt, pass);
    va_end(pass);
    if (need <= 0) return {};
    std::wstring out((size_t)need + 1, L'\0');
    va_copy(pass, args);
    _vsnwprintf_s(out.data(), out.size(), _TRUNCATE, fmt, pass);
    va_end(pass);
    out.resize(static_cast<size_t>(need));
    return out;
}

std::wstring detail::formatUnchecked(_In_z_ _Printf_format_string_ const wchar_t* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::wstring s = vformat(fmt, args);
    va_end(args);
    return s;
}

// ================================================================ without regard to case
std::wstring toLower(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out)
        c = lowerFast(c);
    return out;
}

bool containsI(std::wstring_view hay, std::wstring_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    const wchar_t first = lowerFast(needle[0]);
    const size_t last = hay.size() - needle.size();
    for (size_t i = 0; i <= last; ++i) {
        if (lowerFast(hay[i]) != first) continue;
        size_t j = 1;
        for (; j < needle.size(); ++j)
            if (lowerFast(hay[i + j]) != lowerFast(needle[j])) break;
        if (j == needle.size()) return true;
    }
    return false;
}

bool equalsI(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerFast(a[i]) != lowerFast(b[i])) return false;
    return true;
}

bool startsWithI(std::wstring_view s, std::wstring_view p) {
    return s.size() >= p.size() && equalsI(s.substr(0, p.size()), p);
}

bool endsWithI(std::wstring_view s, std::wstring_view p) {
    return s.size() >= p.size() && equalsI(s.substr(s.size() - p.size()), p);
}

int compareI(std::wstring_view a, std::wstring_view b) {
    if (a.empty() || b.empty()) return (a.empty() ? 0 : 1) - (b.empty() ? 0 : 1);
    int r = 0;
    if (a.size() <= INT_MAX && b.size() <= INT_MAX)
        r = CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.data(),
                            (int)a.size(), b.data(), (int)b.size(), nullptr, nullptr, 0);
    if (r) return r - CSTR_EQUAL;   // CSTR_LESS_THAN = 1, CSTR_EQUAL = 2, CSTR_GREATER_THAN = 3
    // The comparison itself failed. "Equal" would tell a sort that everything is the same; the
    // characters' own order is still an order.
    const size_t common = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < common; ++i) {
        const wchar_t x = lowerFast(a[i]), y = lowerFast(b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

bool wildcardMatchI(std::wstring_view pat, std::wstring_view text) {
    size_t p = 0, t = 0, star = std::wstring_view::npos, mark = 0;
    while (t < text.size()) {
        if (p < pat.size() && (pat[p] == L'?' || lowerFast(pat[p]) == lowerFast(text[t]))) {
            ++p;
            ++t;
        } else if (p < pat.size() && pat[p] == L'*') {
            star = p++;
            mark = t;
        } else if (star != std::wstring_view::npos) {
            p = star + 1;
            t = ++mark;
        } else
            return false;
    }
    while (p < pat.size() && pat[p] == L'*')
        ++p;
    return p == pat.size();
}

// ================================================================ pieces
std::wstring trim(std::wstring_view s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a]))
        ++a;
    while (b > a && iswspace(s[b - 1]))
        --b;
    return std::wstring(s.substr(a, b - a));
}

std::vector<std::wstring> split(std::wstring_view s, wchar_t sep, bool skipEmpty) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == sep) {
            if (!skipEmpty || i > start) out.emplace_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

std::wstring baseName(std::wstring_view path) {
    const size_t p = path.find_last_of(L"\\/");
    return std::wstring(p == std::wstring_view::npos ? path : path.substr(p + 1));
}

std::wstring dirName(std::wstring_view path) {
    const size_t p = path.find_last_of(L"\\/");
    return p == std::wstring_view::npos ? std::wstring() : std::wstring(path.substr(0, p));
}

}   // namespace tw
