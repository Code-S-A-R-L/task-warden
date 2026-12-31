// The words the toolkit itself puts on the screen, in one place. What its owner tells it to show
// (captions, units, names) comes from the owner.
#pragma once

namespace ui::words {

constexpr wchar_t kNow[] = L"now";
constexpr wchar_t kAgo[] = L"%s ago";   // %s: a duration, as tw::fmtDurationShort writes it
constexpr wchar_t kSeconds[] = L"%.0f seconds";
constexpr wchar_t kMinutes[] = L"%.0f minutes";
constexpr wchar_t kHours[] = L"%.0f hours";
constexpr wchar_t kOneHour[] = L"1 hour";

// ---- for those who cannot see it: heard, not seen
constexpr wchar_t kNoValue[] = L"no value";
constexpr wchar_t kGraphKeys[] = L". Left and right go through the values, up and down to the graphs beside it";

}   // namespace ui::words
