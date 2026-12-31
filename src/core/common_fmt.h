// Numbers and times as people read them. Decimal sign and digit grouping are those of the user's
// Windows settings, read once per run; what a program is meant to read back (a CSV or JSON file, a
// command line) goes through tw::format instead, which always writes '.' and never groups.
// A number that is none (NaN, infinity: a division by zero further up) is shown as "-".
#pragma once

#include <string>

#include "core/common_types.h"

namespace tw {

std::wstring fmtNumber(double v, int decimals);   // "12.5"
std::wstring fmtBytes(u64 bytes);                 // "1.23 GB"
std::wstring fmtRate(double bytesPerSec);         // "1.2 MB/s"
std::wstring fmtBitRate(double bitsPerSec);       // "12.3 Mbps"
std::wstring fmtPercent(double pct, int decimals = 1);
std::wstring fmtCount(u64 n);                    // "12,345"
std::wstring fmtCompact(double n);               // "12.9K", "4.2M"
std::wstring fmtDuration(u64 seconds);           // "3d 04:12:33" / "04:12:33"
std::wstring fmtDurationShort(double seconds);   // "2.4s", "3m 12s", "5h 02m", "3d 4h"
std::wstring fmtCpuTime(u64 t100ns);             // "1:02:03.45"
std::wstring fmtHex(u64 v, int minDigits = 0);   // "0x7FF..."
std::wstring fmtFrequency(double mhz);           // "3.42 GHz"
// Local time (as the clocks were set on that date), "2026-12-30 13:10:05.123". Unlike the numbers above, dates
// do not follow the user's settings, on purpose: one order that nobody can misread, the same in the window, on
// the clipboard and in what `tw` prints and exports. It sorts as text, too.
std::wstring fmtFileTime(u64 fileTime, bool withDate = true, bool withMs = false);

}   // namespace tw
