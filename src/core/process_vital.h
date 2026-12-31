// The rule that decides which processes Windows cannot do without. The names are in
// core/rescue_console_vital.h, with what speaks for a process besides its name. Like that file this one
// includes nothing, so that the rescue console can use it as well.
#pragma once

namespace tw {

// what Windows says when asked (ProcessBreakOnTermination)
enum class VitalMark : unsigned char { MayNotAsk, NotMarked, Marked };
enum class VitalFile : unsigned char {
    None,      // it runs the file of none of kVitalPrograms
    Marked,    // of one that Windows marks: when it says that a process is not marked, that is not the real one
    Unmarked   // of kVitalUnmarked
};
enum class RunsAs : unsigned char { NotKnown, System, SomebodyElse };   // what its token says, when that can be read

// For a process that has a program file. `inItsPlace`: it runs in session 0, for a program of
// kVitalInSession0; for the others: no older process in its session has the same name.
constexpr bool isVitalProcess(VitalMark mark, VitalFile file, RunsAs user, bool inItsPlace) {
    if (mark == VitalMark::Marked) return true;
    if (file == VitalFile::None || user == RunsAs::SomebodyElse || !inItsPlace) return false;
    return mark == VitalMark::MayNotAsk || file == VitalFile::Unmarked;   // (whenever Windows answers, it is believed)
}

// The cases the rule is there for, held to it at every build.
static_assert(isVitalProcess(VitalMark::Marked, VitalFile::None, RunsAs::SomebodyElse, false),
              "what Windows marks is vital, whatever it is");
static_assert(isVitalProcess(VitalMark::MayNotAsk, VitalFile::Marked, RunsAs::NotKnown, true),
              "lsass.exe, seen without administrator rights");
static_assert(!isVitalProcess(VitalMark::MayNotAsk, VitalFile::Marked, RunsAs::NotKnown, false),
              "a user's program in the shell of lsass.exe, closed to questions");
static_assert(!isVitalProcess(VitalMark::NotMarked, VitalFile::Marked, RunsAs::SomebodyElse, false),
              "the same, open to questions");
static_assert(!isVitalProcess(VitalMark::NotMarked, VitalFile::Marked, RunsAs::System, true),
              "Windows is believed when it answers");
static_assert(isVitalProcess(VitalMark::NotMarked, VitalFile::Unmarked, RunsAs::NotKnown, true),
              "winlogon.exe, which Windows does not mark");
static_assert(!isVitalProcess(VitalMark::NotMarked, VitalFile::Unmarked, RunsAs::SomebodyElse, true),
              "winlogon.exe started by a user");
static_assert(!isVitalProcess(VitalMark::MayNotAsk, VitalFile::Unmarked, RunsAs::NotKnown, false),
              "a second winlogon.exe in a session");

}   // namespace tw
