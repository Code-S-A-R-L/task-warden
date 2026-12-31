// The words typed into a filter box: the same rules on every page of the window and for `tw trace --filter`.
#pragma once

#include "core/common.h"

namespace tw {

// Separated by spaces; all of them must match. Quotes keep a phrase with spaces together, and '-' or '!' in
// front of a word means "without it". Inside quotes these are ordinary characters, and so are two dashes:
// that is how the switches on a command line begin (--type=renderer).
struct FilterWord {
    static constexpr size_t kNotQuoted = std::wstring::npos;
    std::wstring text;   // without the quotes and the sign in front
    bool exclude = false;
    // where in `text` the first piece from inside quotes begins. What a filter takes for an
    // instruction ("cpu>5", "is:new") has to come before that
    size_t firstQuoted = kNotQuoted;
};
std::vector<FilterWord> filterWords(std::wstring_view typed);
// A value in quotes, to be read back by filterWords() as one word. Quotes cannot be part of a word:
// of a text that has some, the longest piece between them is taken.
std::wstring quotedWord(std::wstring_view value);

}   // namespace tw
