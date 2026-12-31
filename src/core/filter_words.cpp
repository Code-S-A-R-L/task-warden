#include "core/filter_words.h"

namespace tw {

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

}   // namespace tw
