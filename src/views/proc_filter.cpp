#include "views/proc_filter.h"

#include <cmath>
#include <limits>

#include "views/grid_util.h"
#include "views/proc_info.h"
#include "views/program_files.h"

namespace app {

using namespace tw;

// ================================================================ the words the filter knows
namespace {

enum class Place : u8 {
    Name,
    User,
    Pid,
    Parent,
    Path,
    CommandLine,
    Title,
    Service,
    Description,
    Company,
    Session,
    Package
};
struct PlaceWord {
    const wchar_t* word;
    Place place;
};
constexpr PlaceWord kPlaces[] = {
    {L"name", Place::Name},       {L"user", Place::User},           {L"pid", Place::Pid},
    {L"ppid", Place::Parent},     {L"parent", Place::Parent},       {L"path", Place::Path},
    {L"cmd", Place::CommandLine}, {L"cmdline", Place::CommandLine}, {L"title", Place::Title},
    {L"svc", Place::Service},     {L"service", Place::Service},     {L"desc", Place::Description},
    {L"company", Place::Company}, {L"session", Place::Session},     {L"pkg", Place::Package},
    {L"package", Place::Package},
};
constexpr bool isNumberPlace(Place p) {
    return p == Place::Pid || p == Place::Parent || p == Place::Session;
}

// What a figure is measured in: which units may follow the number, which one is meant when none
// does, and how finely the list shows it.
enum class Measure : u8 { Percent, Memory, Rate, Count, Time };
struct FigureWord {
    const wchar_t* word;
    Measure measure;
    double (*value)(const ProcRow& p, u64 now);
};
constexpr FigureWord kFigures[] = {
    {L"cpu", Measure::Percent,
     [](const ProcRow& p, u64) -> double {
         return p.cpu;
     }},
    {L"gpu", Measure::Percent,
     [](const ProcRow& p, u64) -> double {
         return p.gpu;
     }},
    {L"mem", Measure::Memory,
     [](const ProcRow& p, u64) -> double {
         return (double)p.privateWs;
     }},
    {L"memory", Measure::Memory,
     [](const ProcRow& p, u64) -> double {
         return (double)p.privateWs;
     }},
    {L"ws", Measure::Memory,
     [](const ProcRow& p, u64) -> double {
         return (double)p.workingSet;
     }},
    {L"commit", Measure::Memory,
     [](const ProcRow& p, u64) -> double {
         return (double)p.commit;
     }},
    {L"io", Measure::Rate,
     [](const ProcRow& p, u64) -> double {
         return p.ioRate();
     }},
    {L"net", Measure::Rate,
     [](const ProcRow& p, u64) -> double {
         return p.netSendRate + p.netRecvRate;
     }},
    {L"disk", Measure::Rate,
     [](const ProcRow& p, u64) -> double {
         return p.diskReadRate + p.diskWriteRate;
     }},
    {L"threads", Measure::Count,
     [](const ProcRow& p, u64) -> double {
         return p.threads;
     }},
    {L"handles", Measure::Count,
     [](const ProcRow& p, u64) -> double {
         return p.handles;
     }},
    {L"pid", Measure::Count,
     [](const ProcRow& p, u64) -> double {
         return p.pid();
     }},
    {L"session", Measure::Count,
     [](const ProcRow& p, u64) -> double {
         return p.id->session;
     }},
    {L"age", Measure::Time,
     [](const ProcRow& p, u64 now) -> double {
         return ageSeconds(*p.id, now);
     }},
};

struct StateWord {
    const wchar_t* word;
    bool (*holds)(const ListedProcess& p);
};
template <u32 Flag>
bool flagged(const ListedProcess& p) {
    return (p.row->flags & Flag) != 0;
}
template <ProcKind Kind>
bool ofKind(const ListedProcess& p) {
    return p.row->kind == Kind;
}
constexpr StateWord kStates[] = {
    {L"elevated", flagged<PF_Elevated>},
    {L"admin", flagged<PF_Elevated>},
    {L"suspended", flagged<PF_Suspended>},
    {L"hung", flagged<PF_NotResponding>},
    {L"notresponding", flagged<PF_NotResponding>},
    {L"app", ofKind<ProcKind::App>},
    {L"background", ofKind<ProcKind::Background>},
    {L"windows", ofKind<ProcKind::Windows>},
    {L"service", flagged<PF_ServiceHost>},
    {L"packaged", flagged<PF_Packaged>},
    {L"uwp", flagged<PF_Packaged>},
    {L"store", flagged<PF_Packaged>},
    {L"32bit", flagged<PF_Wow64>},
    {L"wow64", flagged<PF_Wow64>},
    {L"x86", flagged<PF_Wow64>},
    {L"system", flagged<PF_SystemUser>},
    {L"user", flagged<PF_SameUser>},
    {L"mine", flagged<PF_SameUser>},
    {L"critical", flagged<PF_Critical>},
    {L"protected", flagged<PF_Protected>},
    {L"efficiency", flagged<PF_Efficiency>},
    {L"eco", flagged<PF_Efficiency>},
    {L"window", flagged<PF_HasWindow>},
    {L"new",
     [](const ListedProcess& p) {
         return p.state == ItemState::New;
     }},   // the same as in the Status column
    {L"gpu",
     [](const ListedProcess& p) {
         return p.row->gpu > kNoticeablePct || p.row->gpuDedicated > 0;
     }},
};

template <class Table>
size_t entryOf(const Table& table, std::wstring_view word) {
    size_t i = 0;
    while (i < std::size(table) && !equalsI(table[i].word, word))
        ++i;
    return i;   // std::size(table): not in it
}

// ---------------------------------------------------------------- numbers with units
constexpr double kKilo = 1024.0, kMega = kKilo * 1024.0, kGiga = kMega * 1024.0, kTera = kGiga * 1024.0;
constexpr double kMinute = 60.0, kHour = 3600.0, kDay = 86400.0;

struct Unit {
    const wchar_t* suffix;
    double factor;
};
constexpr Unit kByteUnits[] = {{L"b", 1.0},   {L"k", kKilo},  {L"kb", kKilo}, {L"m", kMega}, {L"mb", kMega},
                               {L"g", kGiga}, {L"gb", kGiga}, {L"t", kTera},  {L"tb", kTera}};
constexpr Unit kTimeUnits[] = {{L"s", 1.0}, {L"m", kMinute}, {L"min", kMinute}, {L"h", kHour}, {L"d", kDay}};

template <size_t N>
bool scale(const Unit (&units)[N], std::wstring_view suffix, double& v) {
    for (const Unit& u : units)
        if (equalsI(u.suffix, suffix)) {
            v *= u.factor;
            return true;
        }
    return false;
}

// "5", "1.5g", "10m": all of `text` must be a number and a unit that suits the measure.
bool readAmount(std::wstring_view text, Measure measure, double& value) {
    constexpr size_t kLongest = 24;
    if (text.empty() || text.size() > kLongest) return false;
    size_t i = 0;
    int digits = 0;
    double v = 0, place = 1;
    for (; i < text.size() && text[i] >= L'0' && text[i] <= L'9'; ++i, ++digits)
        v = v * 10 + (text[i] - L'0');
    if (i < text.size() && text[i] == L'.')
        for (++i; i < text.size() && text[i] >= L'0' && text[i] <= L'9'; ++i, ++digits)
            v += (text[i] - L'0') * (place /= 10);
    if (!digits) return false;
    std::wstring_view suffix = text.substr(i);
    bool known = suffix.empty();
    switch (measure) {
        case Measure::Percent: known = known || suffix == L"%"; break;
        case Measure::Count: break;
        case Measure::Time: known = known || scale(kTimeUnits, suffix, v); break;
        case Measure::Memory:
            if (known)
                v *= kMega;
            else
                known = scale(kByteUnits, suffix, v);
            break;
        case Measure::Rate:
            if (endsWithI(suffix, L"/s")) suffix.remove_suffix(2);
            if (known)
                v *= kKilo;
            else
                known = scale(kByteUnits, suffix, v);
            break;
    }
    value = v;
    return known;
}

// How far apart two figures must be for the list to show them differently, near `v`: three digits
// for an amount (fmtBytes, fmtRate), a tenth of a percent, and so on.
double shownStep(Measure measure, double v) {
    switch (measure) {
        case Measure::Percent: return 0.1;
        case Measure::Count: return 1.0;
        case Measure::Time: return v < kMinute ? 0.1 : v < kHour ? 1.0 : v < kDay ? kMinute : kHour;
        default: break;
    }
    double unit = 1.0;
    while (v / unit >= 1023.5 && unit < kTera)
        unit *= 1024.0;
    if (unit == 1.0) return 1.0;
    const double n = v / unit;
    return unit * (n < 9.995 ? 0.01 : n < 99.95 ? 0.1 : 1.0);
}

bool readWholeNumber(std::wstring_view text, u32& number) {
    if (text.empty() || text.size() > 10 || (text.size() > 1 && text[0] == L'0')) return false;
    u64 v = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        v = v * 10 + (u64)(ch - L'0');
    }
    if (v > std::numeric_limits<u32>::max()) return false;
    number = (u32)v;
    return true;
}

// Does "DOMAIN\user" contain the text? Without putting the name together for every process. A user
// that is only assumed from the program file is shown as assumed and takes no part in looking for
// things: anybody can make a process from a file of Windows.
bool userContains(const ProcIdentity& id, std::wstring_view text) {
    if (id.user.empty() || id.userInferred) return false;
    const size_t slash = text.find(L'\\');
    if (slash == std::wstring_view::npos || id.domain.empty())
        return containsI(id.user, text) || containsI(id.domain, text);
    return endsWithI(id.domain, text.substr(0, slash)) && startsWithI(id.user, text.substr(slash + 1));
}

template <class Table>
std::wstring wordsOf(const Table& table, const wchar_t* prefix, const wchar_t* suffix) {
    std::wstring out;
    for (const auto& entry : table)
        out += (out.empty() ? L"" : L"  ") + std::wstring(prefix) + entry.word + suffix;
    return out;
}

std::wstring figuresIn(Measure measure) {
    std::wstring out;
    for (const FigureWord& f : kFigures)
        if (f.measure == measure) out += (out.empty() ? L"" : L"  ") + std::wstring(f.word);
    return out;
}

}   // namespace

std::wstring ProcFilter::help() {
    return L"Type words with spaces between them; all of them must hold. -word leaves out what it matches. Words in "
           L"\"quotes\" are looked for exactly as they are, "
           L"also when they begin with - or contain spaces.\n\n"
           L"A word is looked for in the name, command line, user, window title, services, description and company, "
           L"and as a process id. To look in one place only:\n" +
           wordsOf(kPlaces, L"", L":") +
           L"\n\nFigures are compared with <  <=  =  >=  >, for example cpu>5 or mem>=1.5g. \"=\" means: shown as the "
           L"same figure.\n"
           L"in percent:  " +
           figuresIn(Measure::Percent) + L"\nin MB, or with b k m g t:  " + figuresIn(Measure::Memory) +
           L"\nin KB per second, or with b k m g t:  " + figuresIn(Measure::Rate) +
           L"\nin seconds, or with s m h d:  " + figuresIn(Measure::Time) + L"\nplain numbers:  " +
           figuresIn(Measure::Count) + L"\n\nStates:\n" + wordsOf(kStates, L"is:", L"") +
           L"\nA user that is only assumed from the program file (dimmed in the list: Windows would not say) is not "
           L"found by user: or is:system.";
}

// ================================================================ reading what was typed
ProcFilter::ProcFilter(std::wstring_view typed) {
    for (const FilterWord& word : filterWords(typed))
        if (!read(word)) return;
}

// One word. False: it cannot be understood, and problem_ says why.
bool ProcFilter::read(const FilterWord& typed) {
    Term term;
    term.exclude = typed.exclude;
    const std::wstring_view word = typed.text;
    // only what is not quoted can be an instruction
    const std::wstring_view plain = word.substr(0, typed.firstQuoted);
    const std::wstring shown = shortened(typed.text, 40);

    const size_t op = plain.find_first_of(L"<>=");
    if (op != std::wstring_view::npos && op > 0) {
        const size_t entry = entryOf(kFigures, plain.substr(0, op));
        if (entry < std::size(kFigures)) {
            term.kind = Term::Kind::Figure;
            term.entry = entry;
            if (!readFigure(term, word, op)) {
                const Measure m = kFigures[entry].measure;
                problem_ = L"\u201C" + shown + L"\u201D is not complete: " + kFigures[entry].word +
                           L" is compared with " +
                           (m == Measure::Percent  ? L"a percentage, for example 5"
                            : m == Measure::Memory ? L"an amount, for example 200m or 1.5g"
                            : m == Measure::Rate   ? L"an amount per second, for example 500k or 2m"
                            : m == Measure::Time   ? L"a time, for example 90s, 5m, 2h or 1d"
                                                   : L"a number");
                return false;
            }
            terms_.push_back(std::move(term));
            return true;
        }
    }
    const size_t colon = plain.find(L':');
    if (colon != std::wstring_view::npos && colon > 0) {
        const std::wstring_view field = plain.substr(0, colon), what = word.substr(colon + 1);
        if (equalsI(field, L"is")) {
            term.kind = Term::Kind::State;
            term.entry = entryOf(kStates, what);
            if (term.entry == std::size(kStates)) {
                problem_ = L"\u201C" + shown +
                           L"\u201D is not a state the filter knows (is:elevated, is:suspended, is:service \u2026)";
                return false;
            }
            terms_.push_back(std::move(term));
            return true;
        }
        term.entry = entryOf(kPlaces, field);
        if (term.entry < std::size(kPlaces)) {
            term.kind = Term::Kind::Place;
            term.text = what;
            term.isNumber = readWholeNumber(what, term.number);
            const bool wantsNumber = isNumberPlace(kPlaces[term.entry].place);
            if (what.empty() || (wantsNumber && !term.isNumber)) {
                problem_ = L"\u201C" + shown + L"\u201D is not complete: " + kPlaces[term.entry].word +
                           (wantsNumber ? L": takes a number" : L": takes the text to look for");
                return false;
            }
            terms_.push_back(std::move(term));
            return true;
        }
    }
    term.kind = Term::Kind::Anywhere;
    term.entry = 0;
    term.text = word;
    term.isNumber = readWholeNumber(word, term.number);
    terms_.push_back(std::move(term));
    return true;
}

// `word` is a figure's name, a comparison at `op`, and what it is compared with.
bool ProcFilter::readFigure(Term& term, std::wstring_view word, size_t op) {
    const Measure measure = kFigures[term.entry].measure;
    const bool orEqual = op + 1 < word.size() && word[op + 1] == L'=';
    double v = 0;
    if (!readAmount(word.substr(op + (orEqual ? 2 : 1)), measure, v)) return false;
    constexpr double kNoLimit = std::numeric_limits<double>::infinity();
    term.low = -kNoLimit;
    term.high = kNoLimit;
    switch (word[op]) {
        case L'>':
            term.low = v;
            term.withLow = orEqual;
            break;
        case L'<':
            term.high = v;
            term.withHigh = orEqual;
            break;
        default: {
            // Equal means that the list shows the same: nobody sees that a process has 104,857,601 bytes.
            const double step = shownStep(measure, v);
            const bool roundsDown = measure == Measure::Time && v >= kMinute;   // (fmtDurationShort)
            term.low = roundsDown ? v : v - step / 2;
            term.high = term.low + step;
            term.withLow = true;
            break;
        }
    }
    return true;
}

// ================================================================ asking a process
bool ProcFilter::matches(const ListedProcess& p, u64 now, FileFactsSource& files) const {
    if (!problem_.empty()) return false;
    const FileFacts* facts = nullptr;   // looked up at most once, and only if a term needs it
    for (const Term& t : terms_)
        if (holds(t, p, now, files, facts) == t.exclude) return false;
    return true;
}

bool ProcFilter::holds(const Term& t, const ListedProcess& p, u64 now, FileFactsSource& files,
                       const FileFacts*& facts) const {
    const ProcRow& row = *p.row;
    const ProcIdentity& id = *row.id;
    const std::wstring& text = t.text;
    auto file = [&]() -> const FileFacts& {
        if (!facts) facts = &files.facts(id);
        return *facts;
    };
    auto inTitle = [&] {
        return row.windowTitle && containsI(*row.windowTitle, text);
    };
    auto inServices = [&] {
        return row.services && std::any_of(row.services->begin(), row.services->end(),
                                           [&](const std::wstring& s) { return containsI(s, text); });
    };
    switch (t.kind) {
        case Term::Kind::Anywhere:
            return containsI(id.name, text) || containsI(id.commandLine, text) ||
                   (!id.userInferred && containsI(id.user, text)) || inTitle() || (t.isNumber && id.pid == t.number) ||
                   inServices() ||
                   (!id.path.empty() && (containsI(file().description, text) || containsI(file().company, text)));
        case Term::Kind::Figure: {
            const double v = kFigures[t.entry].value(row, now);
            return (t.withLow ? v >= t.low : v > t.low) && (t.withHigh ? v <= t.high : v < t.high);
        }
        case Term::Kind::State: return kStates[t.entry].holds(p);
        case Term::Kind::Place: break;
    }
    switch (kPlaces[t.entry].place) {
        case Place::Name: return containsI(id.name, text);
        case Place::User: return userContains(id, text);
        case Place::Pid: return id.pid == t.number;
        case Place::Parent: return id.ppid == t.number;
        case Place::Session: return id.session == t.number;
        case Place::Path: return containsI(id.path, text);
        case Place::CommandLine: return containsI(id.commandLine, text);
        case Place::Title: return inTitle();
        case Place::Service: return inServices();
        case Place::Package: return containsI(id.packageFullName, text);
        case Place::Description: return containsI(file().description, text);
        case Place::Company: return containsI(file().company, text);
    }
    return false;
}

}   // namespace app
