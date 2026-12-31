// Code points of the symbols the program draws. They are those of the icon fonts that come with
// Windows, Segoe Fluent Icons and Segoe MDL2 Assets. Where neither can be used the same symbols
// are drawn by hand: a symbol added here needs its shape in canvas_fallback_icons.cpp as well.
#pragma once

namespace ui::icon {

constexpr wchar_t Search = 0xE721;
constexpr wchar_t ChevronRight = 0xE76C;
constexpr wchar_t ChevronDown = 0xE70D;
constexpr wchar_t ChevronUp = 0xE70E;
constexpr wchar_t Settings = 0xE713;
constexpr wchar_t Refresh = 0xE72C;
constexpr wchar_t Play = 0xE768;
constexpr wchar_t Pause = 0xE769;
constexpr wchar_t Stop = 0xE71A;
constexpr wchar_t Delete = 0xE74D;
constexpr wchar_t Cancel = 0xE711;
constexpr wchar_t Accept = 0xE73E;   // check mark
constexpr wchar_t Add = 0xE710;
constexpr wchar_t More = 0xE712;
constexpr wchar_t Save = 0xE74E;
constexpr wchar_t Folder = 0xE8B7;
constexpr wchar_t OpenExternal = 0xE8A7;
constexpr wchar_t Info = 0xE946;
constexpr wchar_t Warning = 0xE7BA;
constexpr wchar_t WarningFilled = 0xE814;
constexpr wchar_t Error = 0xEA39;
constexpr wchar_t ErrorBadge = 0xE783;
constexpr wchar_t Shield = 0xEA18;
constexpr wchar_t Pin = 0xE718;
constexpr wchar_t Pinned = 0xE840;
constexpr wchar_t Processes = 0xE9F9;     // report
constexpr wchar_t Performance = 0xE9D2;   // area chart
constexpr wchar_t Network = 0xE968;
constexpr wchar_t Services = 0xE9F5;   // gears
constexpr wchar_t Startup = 0xE7E8;    // power
constexpr wchar_t Events = 0xE81C;     // history
constexpr wchar_t Counters = 0xE9D9;   // diagnostic pulse
constexpr wchar_t Users = 0xE716;
constexpr wchar_t Handles = 0xE71B;   // link
constexpr wchar_t Disk = 0xEDA2;
constexpr wchar_t Tree = 0xE8A4;
constexpr wchar_t List = 0xE8FD;
constexpr wchar_t Leaf = 0xEC0A;   // efficiency mode
constexpr wchar_t Lock = 0xE72E;
constexpr wchar_t Target = 0xE81D;   // window finder
constexpr wchar_t Dot = 0xE91F;      // filled circle
constexpr wchar_t Cpu = 0xE950;
constexpr wchar_t Memory = 0xE964;
constexpr wchar_t Gpu = 0xE7F4;
constexpr wchar_t Ethernet = 0xE839;
constexpr wchar_t Wifi = 0xE701;
constexpr wchar_t Battery = 0xE850;
constexpr wchar_t Transfer = 0xE8CB;   // up/down arrows
constexpr wchar_t Module = 0xEA86;     // puzzle piece
constexpr wchar_t Key = 0xE8D7;
constexpr wchar_t Document = 0xE8A5;
constexpr wchar_t Clock = 0xE823;
constexpr wchar_t Stopwatch = 0xE916;
constexpr wchar_t Apps = 0xE74C;

}   // namespace ui::icon
