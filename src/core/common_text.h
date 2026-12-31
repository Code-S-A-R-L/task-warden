// Text: conversion between encodings, comparing without regard to case, and format().
#pragma once

#include <cstdarg>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/common_types.h"

namespace tw {

// Empty for text of 2 GB and more: Windows' conversion functions count in int.
std::wstring widen(std::string_view utf8);
std::wstring widenAnsi(std::string_view ansi);
std::string narrow(std::wstring_view utf16);

// ---------------------------------------------------------------- format
namespace detail {

// What a conversion in a format string wants, and what an argument is.
enum class FormatArg : u8 { Int32, Int64, Real, WideText, NarrowText, Pointer, Unusable };

template <class T>
consteval FormatArg formatArg() {
    using D = std::decay_t<T>;
    if constexpr (std::is_pointer_v<D>) {
        using Target = std::remove_cv_t<std::remove_pointer_t<D>>;
        if constexpr (std::is_same_v<Target, wchar_t>)
            return FormatArg::WideText;
        else if constexpr (std::is_same_v<Target, char>)
            return FormatArg::NarrowText;
        else
            return FormatArg::Pointer;
    } else if constexpr (std::is_floating_point_v<D>) {
        return FormatArg::Real;
    } else if constexpr (std::is_integral_v<D> || std::is_enum_v<D>) {
        return sizeof(D) == 8 ? FormatArg::Int64 : FormatArg::Int32;
    } else {
        return FormatArg::Unusable;   // a class, for one: std::wstring needs .c_str()
    }
}

// Declared so that the compiler's message says what is wrong; there is nothing to call.
void theFormatStringDoesNotMatchTheArguments();

// Walks a printf-style format string and holds every conversion against its argument.
template <class... A>
consteval void checkFormat(const wchar_t* s) {
    constexpr size_t kCount = sizeof...(A);
    const FormatArg given[] = {formatArg<A>()..., FormatArg::Unusable};
    size_t used = 0;
    const auto take = [&](FormatArg wanted) {
        if (used >= kCount || given[used] != wanted) theFormatStringDoesNotMatchTheArguments();
        ++used;
    };
    const auto widthOrDigits = [&] {
        if (*s == L'*') {
            take(FormatArg::Int32);
            ++s;
        } else {
            while (*s >= L'0' && *s <= L'9')
                ++s;
        }
    };
    for (; *s; ++s) {
        if (*s != L'%') continue;
        ++s;
        if (*s == L'%') continue;
        while (*s == L'-' || *s == L'+' || *s == L' ' || *s == L'#' || *s == L'0')
            ++s;
        widthOrDigits();
        if (*s == L'.') {
            ++s;
            widthOrDigits();
        }
        bool is64 = false, isNarrow = false;
        if (s[0] == L'l' && s[1] == L'l') {
            is64 = true;
            s += 2;
        } else if (s[0] == L'I' && s[1] == L'6' && s[2] == L'4') {
            is64 = true;
            s += 3;
        } else if (*s == L'z' || *s == L't' || *s == L'j') {
            is64 = true;
            ++s;
        } else if (*s == L'l') {
            ++s;   // a Windows long: 32 bits; %ls is wide text, as %s is
        } else if (*s == L'h') {
            isNarrow = true;
            while (*s == L'h')
                ++s;
        }
        switch (*s) {
            case L'd':
            case L'i':
            case L'u':
            case L'x':
            case L'X':
            case L'o': take(is64 ? FormatArg::Int64 : FormatArg::Int32); break;
            case L'c': take(FormatArg::Int32); break;
            case L's': take(isNarrow ? FormatArg::NarrowText : FormatArg::WideText); break;
            case L'S': take(FormatArg::NarrowText); break;
            case L'f':
            case L'F':
            case L'e':
            case L'E':
            case L'g':
            case L'G': take(FormatArg::Real); break;
            case L'p': take(FormatArg::Pointer); break;
            default: theFormatStringDoesNotMatchTheArguments();   // (also a '%' with nothing after it)
        }
    }
    if (used != kCount) theFormatStringDoesNotMatchTheArguments();
}

// The format string of a call whose arguments have the types A: checked while compiling.
template <class... A>
struct FormatString {
    const wchar_t* text;
    consteval FormatString(const wchar_t* s) : text(s) { checkFormat<A...>(s); }
};

std::wstring formatUnchecked(_In_z_ _Printf_format_string_ const wchar_t* fmt, ...);

}   // namespace detail

// printf for std::wstring:  format(L"%s: %u", name.c_str(), count). The format string must be a
// literal, and the compiler checks that every conversion matches its argument: a std::wstring
// without .c_str(), a 64-bit number under %u or a missing argument does not compile. The decimal
// sign is always '.' (numbers for people go through core/common_fmt.h).
template <class... A>
std::wstring format(detail::FormatString<std::type_identity_t<A>...> fmt, A... args) {
    return detail::formatUnchecked(fmt.text, args...);
}
std::wstring vformat(_In_z_ _Printf_format_string_ const wchar_t* fmt, va_list args);

// ---------------------------------------------------------------- without regard to case
std::wstring toLower(std::wstring_view s);
bool containsI(std::wstring_view haystack, std::wstring_view needle);
bool equalsI(std::wstring_view a, std::wstring_view b);
bool startsWithI(std::wstring_view s, std::wstring_view prefix);
bool endsWithI(std::wstring_view s, std::wstring_view suffix);
// For sorting: in the user's language, digits by their value ("file2" before "file10").
int compareI(std::wstring_view a, std::wstring_view b);
bool wildcardMatchI(std::wstring_view pattern, std::wstring_view text);   // * and ?

// ---------------------------------------------------------------- pieces
std::wstring trim(std::wstring_view s);
std::vector<std::wstring> split(std::wstring_view s, wchar_t sep, bool skipEmpty = true);
std::wstring baseName(std::wstring_view path);   // file name part of a path
std::wstring dirName(std::wstring_view path);

}   // namespace tw
