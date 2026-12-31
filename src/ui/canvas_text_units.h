// Text on its way to the screen. Much of it comes from other programs (names, titles, command
// lines) and may hold anything: characters that draw as boxes, characters nobody sees, characters
// that put the rest of the line in another order. Nothing here draws or measures.
#pragma once

#include <string>
#include <string_view>

namespace ui {

// No single line is drawn, or measured, beyond this many UTF-16 units; no wrapped text beyond that many.
constexpr size_t kMaxRun = 4096;
constexpr size_t kMaxWrapped = 8192;

// Is there a boundary between two characters, as a reader sees them, at place i of a text (before
// s[i])? There is none inside a surrogate pair, nor between a letter and the accents, vowel marks,
// joiners and variation selectors that belong to it. One rule for cutting a text off, for moving
// a caret and for deleting.
bool textBoundary(std::wstring_view s, size_t i);
// The last place at or before `at` where a text may be cut.
size_t textCut(std::wstring_view s, size_t at);

enum class LineBreaks : bool { AsSpaces, Kept };

// The text as it is shown. Control characters become spaces (they would be drawn as boxes);
// characters that change the reading order or cannot be seen become a visible mark, so that
// "invoice<right-to-left>fdp.exe" cannot pass for "invoiceexe.pdf". Returns `s` itself when there is
// nothing to replace, which is nearly always, else a copy kept in `scratch`.
std::wstring_view drawableText(std::wstring_view s, std::wstring& scratch,
                               LineBreaks lineBreaks = LineBreaks::AsSpaces);

}   // namespace ui
