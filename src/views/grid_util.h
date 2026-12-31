// Small helpers for building the lists on the pages: columns, row keys, percentages, and the words of a
// filter box.
#pragma once

#include "ui/table.h"

namespace app {

std::wstring fmtPct(float v);   // "12.3%" / "0%" / "< 0.1%"; empty when v is no percentage

ui::TableColumn gridColumn(int id, const wchar_t* title, float width, ui::Align align = ui::Align::Left,
                           bool descFirst = false, bool visible = true);

// A row key made from text that names the row (a service, a file, a counter). Upper and lower case
// give the same key, by the same rule that containsI() and equalsI() compare with.
ui::u64 textKey(std::wstring_view text);

// The words typed into a filter box, on every page: separated by spaces, all of them must match.
// Quotes keep a phrase with spaces together, and '-' or '!' in front of a word means "without it".
// Inside quotes these are ordinary characters, and so are two dashes: that is how the switches on a
// command line begin (--type=renderer).
struct FilterWord {
    static constexpr size_t kNotQuoted = std::wstring::npos;
    std::wstring text;   // without the quotes and the sign in front
    bool exclude = false;
    // where in `text` the first piece from inside quotes begins. What a page's filter takes for an
    // instruction ("cpu>5", "is:new") has to come before that
    size_t firstQuoted = kNotQuoted;
};
std::vector<FilterWord> filterWords(std::wstring_view typed);
// A value in quotes, to be read back by filterWords() as one word. Quotes cannot be part of a word:
// of a text that has some, the longest piece between them is taken.
std::wstring quotedWord(std::wstring_view value);

}   // namespace app
