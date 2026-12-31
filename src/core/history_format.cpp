#include "core/history_format.h"

#include <charconv>

#include "core/etw.h"
#include "core/fileinfo.h"
#include "core/process.h"

namespace tw::hist {

namespace {

// The words for each choice, in the order of its enumerators. A word stays what it is for good:
// files with it exist.
constexpr std::string_view kOriginWords[] = {"unknown", "program", "shell", "startup",   "service", "task",
                                             "wmi",     "com",     "app",   "elevation", "signin"};
static_assert(std::size(kOriginWords) == (size_t)OriginKind::Count);
constexpr std::string_view kEntryWords[] = {"none", "service", "task", "startup"};
static_assert(std::size(kEntryWords) == (size_t)OriginEntry::Kind::Count);
constexpr std::string_view kEndWords[] = {"running", "exact", "about", "unseen"};
static_assert(std::size(kEndWords) == (size_t)EndKind::Count);
constexpr std::string_view kIntegrityWords[] = {"unknown",    "untrusted", "low",    "medium",
                                                "mediumplus", "high",      "system", "protected"};
static_assert(std::size(kIntegrityWords) == (size_t)Integrity::Protected + 1);
constexpr std::string_view kSignWords[] = {"unknown", "valid", "unsigned", "invalid", "error"};
static_assert(std::size(kSignWords) == (size_t)SignState::Error + 1);

std::string escaped(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        switch (ch) {
            case L'\\': out += L"\\\\"; break;
            case L'\t': out += L"\\t"; break;
            case L'\n': out += L"\\n"; break;
            case L'\r': out += L"\\r"; break;
            default: out += ch;
        }
    }
    return narrow(out);
}

// False when it is not something `escaped` makes: not UTF-8, a NUL in it, an unknown escape.
bool unescaped(std::string_view text, std::wstring& out) {
    out.clear();
    if (text.empty()) return true;
    const int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0);
    if (need <= 0) return false;
    std::wstring wide((size_t)need, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), wide.data(), need);
    out.reserve(wide.size());
    for (size_t i = 0; i < wide.size(); ++i) {
        if (wide[i] == L'\0') return false;
        if (wide[i] != L'\\') {
            out += wide[i];
            continue;
        }
        switch (++i < wide.size() ? wide[i] : L'\0') {
            case L'\\': out += L'\\'; break;
            case L't': out += L'\t'; break;
            case L'n': out += L'\n'; break;
            case L'r': out += L'\r'; break;
            default: return false;
        }
    }
    return true;
}

// Writes the fields of a line, one after the other.
class LineWriter {
public:
    explicit LineWriter(char kind) : line_(1, kind) {}
    void id(u64 v) { digits(v, 16); }
    void number(u64 v) { digits(v, 10); }
    void numberIf(bool known, u32 v) {
        if (known)
            digits(v, 10);
        else
            line_ += '\t';
    }
    void text(const std::wstring& s, size_t longest) {
        line_ += '\t';
        line_ += escaped(cutText(s, longest));
    }
    template <class Choice, size_t N>
    void word(Choice value, const std::string_view (&words)[N]) {
        line_ += '\t';
        line_ += words[(size_t)value < N ? (size_t)value : 0];
    }
    template <class... Flags>
    void flags(Flags... set) {
        u32 bits = 0, bit = 1;
        ((bits |= set ? bit : 0u, bit <<= 1), ...);
        digits(bits, 10);
    }
    std::string finish() {
        line_ += '\n';
        return std::move(line_);
    }

private:
    void digits(u64 v, int base) {
        char buf[24];
        const std::to_chars_result r = std::to_chars(buf, buf + sizeof(buf), v, base);
        line_ += '\t';
        line_.append(buf, r.ptr);
    }
    std::string line_;
};

// Reads them back, in the same order. Everything has to be exactly as LineWriter makes it: done()
// says whether it was, and whether that was the whole line.
class LineReader {
public:
    explicit LineReader(const std::vector<std::string_view>& fields) : fields_(fields) {}
    void id(u64& v) { digits(next(), v, 16, ~0ull); }
    void number(u64& v) { digits(next(), v, 10, ~0ull); }
    void number(u32& v) {
        u64 wide = 0;
        digits(next(), wide, 10, 0xFFFFFFFFull);
        v = (u32)wide;
    }
    void numberIf(bool& known, u32& v) {
        const std::string_view field = next();
        known = !field.empty();
        u64 wide = 0;
        if (known) digits(field, wide, 10, 0xFFFFFFFFull);
        v = (u32)wide;
    }
    void text(std::wstring& s, size_t longest) { ok_ = unescaped(next(), s) && s.size() <= longest && ok_; }
    template <class Choice, size_t N>
    void word(Choice& value, const std::string_view (&words)[N]) {
        const std::string_view* found = std::find(std::begin(words), std::end(words), next());
        ok_ = ok_ && found != std::end(words);
        value = found != std::end(words) ? (Choice)(found - words) : Choice{};
    }
    template <class... Flags>
    void flags(Flags&... set) {
        u64 bits = 0, bit = 1;
        digits(next(), bits, 10, (1ull << sizeof...(Flags)) - 1);
        ((set = (bits & bit) != 0, bit <<= 1), ...);
    }
    bool done() const { return ok_ && at_ == fields_.size(); }

private:
    std::string_view next() {
        if (at_ < fields_.size()) return fields_[at_++];
        ok_ = false;
        return {};
    }
    void digits(std::string_view s, u64& v, int base, u64 most) {
        v = 0;
        const std::from_chars_result r = std::from_chars(s.data(), s.data() + s.size(), v, base);
        if (s.empty() || r.ec != std::errc() || r.ptr != s.data() + s.size() || v > most) {
            ok_ = false;
            v = 0;
        }
    }
    const std::vector<std::string_view>& fields_;
    size_t at_ = 1;   // (the first field is the kind of the line)
    bool ok_ = true;
};

// The fields of each kind of line, in order: once, for the writer (a const record) and the reader.
template <class Line, class Record>
void startFields(Line& l, Record& r) {
    l.id(r.id);
    l.number(r.pid);
    l.number(r.ppid);
    l.number(r.start);
    l.number(r.parentStart);
    l.number(r.creatorPid);
    l.number(r.session);
    l.flags(r.exact, r.fromBoot, r.pathGuessed, r.startFromEvent);
    l.word(r.integrity, kIntegrityWords);
    l.text(r.name, kNameChars);
    l.text(r.path, kPathChars);
    l.text(r.commandLine, kCommandLineChars);
    l.text(r.user, kNameChars);
    l.text(r.creatorName, kNameChars);
}
template <class Line, class Record>
void laterFields(Line& l, Record& r) {
    l.id(r.id);
    l.number(r.ppid);
    l.number(r.parentStart);
    l.number(r.creatorPid);
    l.flags(r.exact, r.fromBoot, r.pathGuessed);
    l.word(r.integrity, kIntegrityWords);
    l.text(r.name, kNameChars);
    l.text(r.path, kPathChars);
    l.text(r.commandLine, kCommandLineChars);
    l.text(r.user, kNameChars);
    l.text(r.creatorName, kNameChars);
}
template <class Line, class Record>
void originFields(Line& l, Record& r) {
    l.id(r.id);
    l.word(r.origin.kind, kOriginWords);
    l.number(r.origin.others);
    l.word(r.origin.target.kind, kEntryWords);
    l.text(r.origin.target.where, kPathChars);
    l.text(r.origin.target.name, kNameChars);
    l.text(r.origin.name, kNameChars);
    l.text(r.origin.parentName, kNameChars);
    l.text(r.origin.parentCommand, kExcerptChars);
}
template <class Line, class Record>
void endFields(Line& l, Record& r) {
    l.id(r.id);
    l.number(r.end);
    l.word(r.endKind, kEndWords);
    l.numberIf(r.hasExitCode, r.exitCode);
}
template <class Line, class Record>
void fileFields(Line& l, Record& r) {
    l.id(r.id);
    l.word(r.sign, kSignWords);
    l.text(r.signer, kNameChars);
    l.text(r.sha256, kNameChars);
    l.flags(r.fileChanged);
}

template <class Fields>
std::string lineOf(char kind, Fields fields, const ProcRecord& r) {
    LineWriter l(kind);
    fields(l, r);
    return l.finish();
}

bool isSha256(const std::wstring& s) {
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](wchar_t ch) {
               return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f');
           });
}

// Does what one line said make sense, as far as that line alone can tell?
bool plausible(char kind, const ProcRecord& r) {
    switch (kind) {
        // (so no line can pass for another process's)
        case 'S': return r.pid && r.start && r.id == recordId(r.start, r.pid);
        case 'O': return wellFormed(r.origin.target);
        case 'E': return (r.end != 0) == (r.endKind == EndKind::Exact || r.endKind == EndKind::Approximate);
        case 'F': return r.sha256.empty() || isSha256(r.sha256);
        default: return true;
    }
}

std::vector<std::string_view> splitFields(std::string_view line) {
    constexpr size_t kMostFields = 32;   // (the longest line has 15)
    std::vector<std::string_view> out;
    out.reserve(16);
    for (size_t at = 0; out.size() < kMostFields;) {
        const size_t tab = line.find('\t', at);
        out.push_back(line.substr(at, tab == std::string_view::npos ? std::string_view::npos : tab - at));
        if (tab == std::string_view::npos) break;
        at = tab + 1;
    }
    return out;
}

// What a later line says about the end, the origin or the program file is taken, unless it knows
// less than what is there: lines of two copies of the program, or of two runs, can lie in any order.
void takeEnd(ProcRecord& into, const ProcRecord& said) {
    if (into.endKind == EndKind::Exact && said.endKind != EndKind::Exact) return;
    into.endKind = said.endKind;
    into.end = said.end;
    into.hasExitCode = said.hasExitCode;
    into.exitCode = said.exitCode;
}
void takeOrigin(ProcRecord& into, ProcOrigin&& said) {
    const ProcOrigin& had = into.origin;
    const bool knowsLess = said.kind == OriginKind::Unknown && had.kind != OriginKind::Unknown;
    const bool namesLess = said.kind == had.kind && said.target.empty() && !had.target.empty();
    if (!had.described || (!knowsLess && !namesLess)) into.origin = std::move(said);
}
void takeFile(ProcRecord& into, ProcRecord&& said) {
    if (said.sign == SignState::Unknown) return;
    into.sign = said.sign;
    into.signer = std::move(said.signer);
    into.sha256 = std::move(said.sha256);
    into.fileChanged = said.fileChanged;
}

// A parent cannot have started after its child: whoever had that id then was somebody else.
void dropImpossibleParent(ProcRecord& r) {
    if (r.parentStart <= r.start || sameStart(r.parentStart, r.start)) return;
    r.parentStart = 0;
    r.parentId = 0;
}

// What was said about a process before its start was read is kept until that comes. It may never come
// (the file it was in has been deleted), so there is a limit to how many of these are remembered.
constexpr size_t kMostEarly = 10'000;

}   // namespace

std::string startLine(const ProcRecord& r) {
    return lineOf('S', [](auto& l, auto& rec) { startFields(l, rec); }, r);
}
std::string laterLine(const ProcRecord& news) {
    return lineOf('A', [](auto& l, auto& rec) { laterFields(l, rec); }, news);
}
std::string originLine(const ProcRecord& r) {
    return lineOf('O', [](auto& l, auto& rec) { originFields(l, rec); }, r);
}
std::string endLine(const ProcRecord& r) {
    return lineOf('E', [](auto& l, auto& rec) { endFields(l, rec); }, r);
}
std::string fileLine(const ProcRecord& r) {
    return lineOf('F', [](auto& l, auto& rec) { fileFields(l, rec); }, r);
}

std::string allLines(const ProcRecord& r) {
    std::string lines = startLine(r);
    if (r.origin.described) lines += originLine(r);
    if (r.sign != SignState::Unknown) lines += fileLine(r);
    if (r.isEnded()) lines += endLine(r);
    return lines;
}

void mergeFacts(ProcRecord& into, const ProcRecord& more) {
    into.exact = into.exact || more.exact;
    into.fromBoot = into.fromBoot || more.fromBoot;
    if (!into.ppid) into.ppid = more.ppid;
    if (!into.parentStart && more.parentStart && into.ppid && (!more.ppid || more.ppid == into.ppid)) {
        into.parentStart = more.parentStart;
        into.parentId = recordId(more.parentStart, into.ppid);
    }
    if (!into.creatorPid) into.creatorPid = more.creatorPid;
    if (into.creatorName.empty() && into.creatorPid == more.creatorPid) into.creatorName = more.creatorName;
    if (into.integrity == Integrity::Unknown) into.integrity = more.integrity;
    if (into.commandLine.empty()) into.commandLine = more.commandLine;
    if (into.user.empty()) into.user = more.user;
    if (!more.path.empty() && (into.path.empty() || (into.pathGuessed && !more.pathGuessed))) {
        into.path = more.path;
        into.pathGuessed = more.pathGuessed;
        into.name = more.name.empty() ? cutText(baseName(more.path), kNameChars) : more.name;
    }
    if (into.name.empty()) into.name = more.name;
}

bool newFacts(const ProcRecord& before, const ProcRecord& after, ProcRecord& news) {
    bool any = false;
    auto note = [&](const auto& was, const auto& is, auto& to) {
        if (was == is) return;
        to = is;
        any = true;
    };
    news = {};
    news.id = after.id;
    note(before.exact, after.exact, news.exact);
    note(before.fromBoot, after.fromBoot, news.fromBoot);
    note(before.ppid, after.ppid, news.ppid);
    note(before.parentStart, after.parentStart, news.parentStart);
    note(before.creatorPid, after.creatorPid, news.creatorPid);
    if (before.creatorName != after.creatorName) {
        note(before.creatorName, after.creatorName, news.creatorName);
        news.creatorPid = after.creatorPid;   // (the name belongs to this id)
    }
    note(before.integrity, after.integrity, news.integrity);
    note(before.commandLine, after.commandLine, news.commandLine);
    note(before.user, after.user, news.user);
    note(before.name, after.name, news.name);
    if (before.path != after.path || before.pathGuessed != after.pathGuessed) {
        any = true;
        news.path = after.path;
        news.pathGuessed = after.pathGuessed;
        news.name = after.name;
    }
    return any;
}

// ---------------------------------------------------------------- reading
void Reader::beginFile(u64 piece) {
    piece_ = piece;
    first_ = true;
    refused_ = true;   // until its first line has been seen
}

void Reader::line(std::string_view text) {
    if (first_) {
        first_ = false;
        refused_ = text != kVersionLine;
        return;
    }
    if (!refused_ && !take(text)) ++rejected_;
}

bool Reader::take(std::string_view text) {
    const std::vector<std::string_view> fields = splitFields(text);
    if (fields[0].size() != 1) return false;
    const char kind = fields[0][0];
    if (kind == 'S') return takeStart(fields);
    ProcRecord said;
    LineReader l(fields);
    switch (kind) {
        case 'A': laterFields(l, said); break;
        case 'O': originFields(l, said); break;
        case 'E': endFields(l, said); break;
        case 'F': fileFields(l, said); break;
        default: return false;
    }
    if (!l.done() || !plausible(kind, said)) return false;
    ProcRecord* r = recordFor(said.id);
    if (!r) return true;   // about a record that was let go
    switch (kind) {
        case 'A': mergeFacts(*r, said); break;
        case 'O':
            said.origin.described = true;
            takeOrigin(*r, std::move(said.origin));
            break;
        case 'E': takeEnd(*r, said); break;
        default: takeFile(*r, std::move(said)); break;
    }
    return true;
}

bool Reader::takeStart(const std::vector<std::string_view>& fields) {
    Entry e;
    LineReader l(fields);
    startFields(l, e.rec);
    if (!l.done() || !plausible('S', e.rec)) return false;
    e.piece = piece_;
    const u64 id = e.rec.id;
    if (dropped_.count(id)) return true;
    if (e.rec.parentStart && e.rec.ppid) e.rec.parentId = recordId(e.rec.parentStart, e.rec.ppid);
    dropImpossibleParent(e.rec);
    // written again, by another copy or when an old file was about to go
    if (auto it = index_.find(id); it != index_.end()) {
        Entry& had = entries_[it->second];
        mergeFacts(had.rec, e.rec);
        had.piece = std::max(had.piece, e.piece);
        return true;
    }
    if (auto it = early_.find(id); it != early_.end()) {
        ProcRecord& said = it->second;
        mergeFacts(e.rec, said);
        if (said.isEnded()) takeEnd(e.rec, said);
        if (said.origin.described) e.rec.origin = std::move(said.origin);
        takeFile(e.rec, std::move(said));
        early_.erase(it);
    }
    index_[id] = entries_.size();
    entries_.push_back(std::move(e));
    // The files are read oldest first; whenever twice as many as wanted have piled up the older half
    // is let go, so that weeks of history never sit in memory all at once.
    if (most_ && entries_.size() >= most_ * 2 + 1024) keepNewest();
    return true;
}

ProcRecord* Reader::recordFor(u64 id) {
    if (auto it = index_.find(id); it != index_.end()) return &entries_[it->second].rec;
    if (dropped_.count(id)) return nullptr;
    if (auto it = early_.find(id); it != early_.end()) return &it->second;
    return early_.size() < kMostEarly ? &early_[id] : nullptr;
}

// Of several processes with one id that nobody saw end, all but the latest have certainly ended:
// their id was given to another.
void Reader::closeEarlierHolders() {
    std::unordered_map<u32, ProcRecord*> latest;
    for (Entry& e : entries_) {
        if (e.rec.isEnded()) continue;
        ProcRecord*& holder = latest[e.rec.pid];
        ProcRecord* earlier = !holder ? nullptr : holder->start < e.rec.start ? holder : &e.rec;
        if (!holder || holder->start < e.rec.start) holder = &e.rec;
        if (earlier) earlier->endKind = EndKind::NotSeen;
    }
}

// Sorts the records by age. If there is a limit, only that many of those that have ended stay (the
// newest), and all that have not: the processes that have been running longest are the oldest.
void Reader::keepNewest() {
    closeEarlierHolders();
    std::stable_sort(entries_.begin(), entries_.end(),
                     [](const Entry& a, const Entry& b) { return a.rec.start < b.rec.start; });
    if (most_) {
        const size_t ended =
            (size_t)std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.rec.isEnded(); });
        const size_t running = entries_.size() - ended;
        // (No machine runs that many processes: only a file that somebody made up says so.)
        size_t dropEnded = ended > most_ ? ended - most_ : 0, dropRunning = running > most_ ? running - most_ : 0;
        std::vector<Entry> kept;
        kept.reserve(entries_.size() - dropEnded - dropRunning);
        for (Entry& e : entries_) {
            size_t& drop = e.rec.isEnded() ? dropEnded : dropRunning;
            if (drop) {
                --drop;
                dropped_.insert(e.rec.id);
            } else {
                kept.push_back(std::move(e));
            }
        }
        entries_.swap(kept);
    }
    index_.clear();
    for (size_t i = 0; i < entries_.size(); ++i)
        index_[entries_[i].rec.id] = i;
}

void Reader::finish(std::vector<ProcRecord>& out, std::vector<u64>* pieces) {
    keepNewest();
    out.clear();
    out.reserve(entries_.size());
    if (pieces) pieces->clear();
    for (Entry& e : entries_) {
        ProcRecord& r = e.rec;
        dropImpossibleParent(r);   // (a later line may have named one)
        if (r.end && r.end < r.start) r.end = r.start;
        r.origin.detail = originSentence(r);
        if (pieces) pieces->push_back(e.piece);
        out.push_back(std::move(r));
    }
    entries_.clear();
    index_.clear();
}

}   // namespace tw::hist
