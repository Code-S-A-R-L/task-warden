#include "ui/canvas_text_units.h"

#include <windows.h>

namespace ui {

namespace {

constexpr wchar_t kZeroWidthNonJoiner = 0x200C, kZeroWidthJoiner = 0x200D;
constexpr wchar_t kMark = 0xFFFD;   // the "replacement character": what an unseen character is shown as
// one letter with everything that belongs to it; anything longer is not text
constexpr size_t kLongestCluster = 32;

bool isVariationSelector(wchar_t ch) {
    return ch >= 0xFE00 && ch <= 0xFE0F;
}

// Joiners and variation selectors mean something between emoji and in some scripts. After a plain
// Latin letter they only make two names look the same that are not.
bool attachesToLetter(std::wstring_view s, size_t i) {
    const wchar_t before = i ? s[i - 1] : L'\0';
    if (before >= 0x0300 || before == 0xA9 || before == 0xAE) return true;   // (c) and (R) have emoji forms
    // as in a keycap: digit, selector, enclosing key
    return isVariationSelector(s[i]) && i + 1 < s.size() && s[i + 1] == 0x20E3;
}

// What to show for s[i].
wchar_t shownAs(std::wstring_view s, size_t i, LineBreaks lineBreaks) {
    const wchar_t ch = s[i];
    const bool lines = lineBreaks == LineBreaks::Kept;
    if (ch < 0x20) {
        if (lines && ch == L'\n') return ch;
        if (lines && ch == L'\r') return i + 1 < s.size() && s[i + 1] == L'\n' ? ch : L'\n';
        return L' ';
    }
    if (ch < 0x7F) return ch;
    if (ch < 0xA0) return L' ';   // DEL and the second set of control characters
    if (ch < 0x034F) return ch;
    if (ch == 0x2028 || ch == 0x2029) return lines ? L'\n' : L' ';   // line and paragraph separator
    if (ch == kZeroWidthNonJoiner || ch == kZeroWidthJoiner || isVariationSelector(ch))
        return attachesToLetter(s, i) ? ch : kMark;
    // grapheme joiner, Arabic letter mark, Mongolian vowel separator
    const bool unseen = ch == 0x034F || ch == 0x061C || ch == 0x180E ||
                        // zero-width space, left-to-right and right-to-left mark
                        ch == 0x200B || ch == 0x200E || ch == 0x200F ||
                        // embeddings and overrides of the reading direction
                        (ch >= 0x202A && ch <= 0x202E) ||
                        // word joiner, invisible operators, direction isolates
                        (ch >= 0x2060 && ch <= 0x206F) || ch == 0x3164 || ch == 0xFFA0 ||
                        ch == 0xFEFF;   // Hangul fillers, byte order mark
    return unseen ? kMark : ch;
}

}   // namespace

bool textBoundary(std::wstring_view s, size_t i) {
    if (i == 0 || i >= s.size()) return true;
    const wchar_t before = s[i - 1], after = s[i];
    if (after < 0x0300) return true;   // everything that attaches itself to the character before it comes later
    if (IS_LOW_SURROGATE(after) && IS_HIGH_SURROGATE(before)) return false;
    if (after == kZeroWidthJoiner || before == kZeroWidthJoiner || isVariationSelector(after)) return false;
    // skin tone of the emoji before it
    if (after == 0xD83C && i + 1 < s.size() && s[i + 1] >= 0xDFFB && s[i + 1] <= 0xDFFF) return false;
    if (IS_HIGH_SURROGATE(after) || IS_LOW_SURROGATE(after)) return true;
    WORD type = 0;
    return !(GetStringTypeW(CT_CTYPE3, &after, 1, &type) && (type & (C3_NONSPACING | C3_VOWELMARK)));
}

size_t textCut(std::wstring_view s, size_t at) {
    if (at >= s.size()) return s.size();
    const size_t stop = at > kLongestCluster ? at - kLongestCluster : 0;
    for (size_t i = at; i > stop; --i)
        if (textBoundary(s, i)) return i;
    if (stop == 0) return 0;
    return IS_LOW_SURROGATE(s[at]) && IS_HIGH_SURROGATE(s[at - 1]) ? at - 1 : at;
}

std::wstring_view drawableText(std::wstring_view s, std::wstring& scratch, LineBreaks lineBreaks) {
    size_t i = 0;
    // One comparison settles printable ASCII, which is nearly everything.
    while (i < s.size() && ((unsigned)(s[i] - 0x20) < 0x5F || shownAs(s, i, lineBreaks) == s[i]))
        ++i;
    if (i == s.size()) return s;
    scratch.assign(s);
    for (; i < s.size(); ++i)
        scratch[i] = shownAs(s, i, lineBreaks);
    return scratch;
}

}   // namespace ui
