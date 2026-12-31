#include "views/grid_util.h"

#include <cmath>

namespace app {

using namespace tw;
using namespace ui;

std::wstring fmtPct(float v) {
    if (!std::isfinite(v) || v < -0.0005f) return {};   // no percentage at all: an empty cell rather than a made-up one
    if (v <= 0.0005f) return L"0%";
    if (v < 0.05f) return L"< " + fmtPercent(0.1, 1);
    return fmtPercent(v, 1);
}

TableColumn gridColumn(int id, const wchar_t* title, float width, Align align, bool descFirst, bool visible) {
    TableColumn c;
    c.id = id;
    c.title = title;
    c.width = width;
    c.align = align;
    c.defaultDescending = descFirst;
    c.visible = visible;
    return c;
}

u64 textKey(std::wstring_view text) {
    // FNV-1a, one UTF-16 unit at a time instead of one byte.
    u64 h = 14695981039346656037ull;
    for (wchar_t ch : toLower(text)) {
        h ^= (u64)ch;
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<FilterWord> filterWords(std::wstring_view typed) {
    std::vector<FilterWord> words;
    FilterWord word;
    bool quoted = false;   // inside quotes
    // the '-' or '!' the current word began with, as long as nothing has followed it
    wchar_t sign = 0;
    auto finish = [&] {
        // A lone '-' is somebody about to type the word it excludes: it does not filter yet.
        if (!word.text.empty()) words.push_back(std::move(word));
        word = FilterWord{};
        sign = 0;
    };
    for (wchar_t ch : typed) {
        if (ch == L'"') {
            quoted = !quoted;
            word.firstQuoted = std::min(word.firstQuoted, word.text.size());
            sign = 0;
        } else if (ch == L' ' && !quoted) {
            finish();
        } else if (sign == L'-' && ch == L'-') {
            word.exclude = false;   // two dashes: no sign, but the beginning of the text
            word.text = L"--";
            sign = 0;
        } else if (word.text.empty() && !word.exclude && word.firstQuoted == FilterWord::kNotQuoted &&
                   (ch == L'-' || ch == L'!')) {
            word.exclude = true;
            sign = ch;
        } else {
            word.text.push_back(ch);
            sign = 0;
        }
    }
    finish();
    return words;
}

std::wstring quotedWord(std::wstring_view value) {
    std::wstring_view longest;
    while (true) {
        const size_t quote = value.find(L'"');
        const std::wstring_view piece = value.substr(0, quote);
        if (piece.size() > longest.size()) longest = piece;
        if (quote == std::wstring_view::npos) break;
        value.remove_prefix(quote + 1);
    }
    return L"\"" + std::wstring(longest) + L"\"";
}

}   // namespace app
