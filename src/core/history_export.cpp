#include "core/history_export.h"

#include "core/fileinfo_files.h"
#include "core/hardening.h"
#include "core/process.h"

namespace tw {

HistoryFilter::HistoryFilter(std::wstring_view text) {
    for (std::wstring& word : split(text, L' ')) {
        Word w;
        w.text = std::move(word);
        u64 value = 0;
        const bool digits = w.text.size() <= 10 && std::all_of(w.text.begin(), w.text.end(),
                                                               [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; });
        for (const wchar_t ch : w.text)
            value = digits ? value * 10 + (u64)(ch - L'0') : 0;
        if (digits && value <= 0xFFFFFFFFull) w.number = (u32)value;
        words_.push_back(std::move(w));
    }
}

bool HistoryFilter::matches(const ProcRecord& r) const {
    return std::all_of(words_.begin(), words_.end(), [&](const Word& w) {
        if (w.number && (*w.number == r.pid || *w.number == r.ppid)) return true;
        for (const std::wstring* text :
             {&r.name, &r.path, &r.commandLine, &r.user, &r.origin.name, &r.origin.detail, &r.signer, &r.sha256})
            if (containsI(*text, w.text)) return true;
        return containsI(originKindName(r.origin.kind), w.text);
    });
}

namespace {
bool utcTime(u64 fileTime, SYSTEMTIME& out) {
    const FILETIME ft{(DWORD)fileTime, (DWORD)(fileTime >> 32)};
    return fileTime && FileTimeToSystemTime(&ft, &out);
}
}   // namespace

std::wstring historyTime(u64 fileTime, bool withDate) {
    SYSTEMTIME utc{}, st{};
    // (With the rules that applied at that date: the history can reach back over a change of the clocks.)
    if (!utcTime(fileTime, utc) || !SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &st)) return {};
    return withDate ? format(L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                             st.wSecond)
                    : format(L"%02u:%02u:%02u.%03u", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

std::wstring historyIsoTime(u64 fileTime) {
    SYSTEMTIME st{};
    if (!utcTime(fileTime, st)) return {};
    return format(L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                  st.wSecond, st.wMilliseconds);
}

std::wstring historyDuration(double seconds) {
    if (!(seconds > 0)) seconds = 0;   // (also when it is not a number)
    if (seconds < 1) return format(L"%.0f ms", seconds * 1000);
    if (seconds < 60) return format(L"%.1f s", seconds);
    const u64 s = (u64)std::min(seconds, 1e12);
    if (s < 3600) return format(L"%llu min %02llu s", s / 60, s % 60);
    if (s < 86400) return format(L"%llu h %02llu min", s / 3600, s % 3600 / 60);
    return format(L"%llu d %llu h", s / 86400, s % 86400 / 3600);
}

// ================================================================ text from elsewhere
bool loneSurrogate(std::wstring_view s, size_t i) {
    if (IS_HIGH_SURROGATE(s[i])) return i + 1 >= s.size() || !IS_LOW_SURROGATE(s[i + 1]);
    return IS_LOW_SURROGATE(s[i]) && (i == 0 || !IS_HIGH_SURROGATE(s[i - 1]));
}

std::wstring safeText(std::wstring_view text) {
    std::wstring out(text);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\t' || text[i] == L'\r' || text[i] == L'\n')
            out[i] = L' ';
        else if (isOrder(text[i]) || loneSurrogate(text, i))
            out[i] = L'\uFFFD';
    }
    return out;
}

std::wstring csvField(std::wstring_view text, CsvQuotes quotes) {
    std::wstring s = safeText(text);
    // A command line that begins with "=" must not become a formula, nor one with blanks before it.
    if (const std::wstring bare = trim(s); spreadsheetSafe(bare) != bare) s.insert(0, L"'");
    if (quotes == CsvQuotes::WhereNeeded && s.find_first_of(L",\"") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    out.reserve(s.size() + 8);
    for (const wchar_t ch : s) {
        if (ch == L'"') out += L'"';
        out += ch;
    }
    return out + L"\"";
}

std::wstring jsonString(std::wstring_view text) {
    std::wstring out = L"\"";
    out.reserve(text.size() + 8);
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        switch (ch) {
            case L'"': out += L"\\\""; break;
            case L'\\': out += L"\\\\"; break;
            case L'\n': out += L"\\n"; break;
            case L'\r': out += L"\\r"; break;
            case L'\t': out += L"\\t"; break;
            default:
                if (isOrder(ch) || loneSurrogate(text, i))
                    out += format(L"\\u%04x", (unsigned)ch);
                else
                    out += ch;
        }
    }
    return out + L"\"";
}

// ================================================================ files
namespace {
constexpr size_t kWriteAtOnce = 1u << 20;   // bytes collected before they are handed to Windows
// of the final name, in the one used until then: a name may have 255 characters
constexpr size_t kNameCharsKept = 200;
}   // namespace

ExportFile::~ExportFile() {
    file_.reset();
    if (!partial_.empty()) DeleteFileW(longPath(partial_).c_str());   // not finished: nothing of it stays
}

bool ExportFile::fail(DWORD code) {
    if (!error_.empty()) return false;
    error_ = L"Could not write " + path_ + L": " + errorMessage(code);
    if (code == ERROR_ACCESS_DENIED && isElevated())
        error_ += L" (A copy with administrator rights writes only to a folder that is where its path says, not "
                  L"through a link or a mapped drive.)";
    return false;
}

bool ExportFile::create(const std::wstring& path) {
    path_ = fullPath(path);
    const size_t nameAt = path_.find_last_of(L'\\') + 1;   // (0 when there is no path at all)
    if (!nameAt || nameAt == path_.size()) {
        path_ = path;
        return fail(ERROR_INVALID_NAME);
    }
    std::wstring unique = randomName().substr(0, 8);
    if (unique.empty()) unique = format(L"%u-%llu", GetCurrentProcessId(), GetTickCount64());
    // with its backslash: "D:" alone would be wherever that drive was left
    const std::wstring folder = path_.substr(0, nameAt);
    const std::wstring name = path_.substr(nameAt, kNameCharsKept) + L"." + unique + L".part";
    std::wstring partial = folder + name;
    const Handle in(openOwnFolder(folder));
    if (!in) return fail(GetLastError());
    file_.reset(openOwnFileIn(in.get(), name.c_str(), GENERIC_WRITE, 0, CREATE_NEW));
    if (!file_) return fail(GetLastError());
    partial_ = std::move(partial);
    buffer_ = "\xEF\xBB\xBF";
    return true;
}

bool ExportFile::add(std::wstring_view text) {
    if (!file_ || !error_.empty()) return false;
    buffer_ += narrow(text);
    return buffer_.size() < kWriteAtOnce || write();
}

bool ExportFile::write() {
    DWORD written = 0;
    const DWORD size = (DWORD)buffer_.size();   // (at most kWriteAtOnce and one piece of text)
    if (!WriteFile(file_.get(), buffer_.data(), size, &written, nullptr)) return fail(GetLastError());
    if (written != size) return fail(ERROR_DISK_FULL);   // (Windows calls a short write a success)
    buffer_.clear();
    return true;
}

bool ExportFile::finish() {
    if (!file_ || !error_.empty() || !write()) return false;
    // What Windows still holds back may only now turn out not to fit, or not to reach the server.
    if (!FlushFileBuffers(file_.get())) return fail(GetLastError());
    if (!CloseHandle(file_.release())) return fail(GetLastError());
    if (!MoveFileExW(longPath(partial_).c_str(), longPath(path_).c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail(GetLastError());
    partial_.clear();
    return true;
}

// ================================================================ records
namespace {

// One value of a record on its way out.
struct Cell {
    enum class Type { None, Text, Number, Flag } type = Type::None;
    std::wstring text;
    u64 number = 0;
};
Cell cell(std::wstring text) {
    return Cell{Cell::Type::Text, std::move(text), 0};
}
Cell cell(const wchar_t* text) {
    return cell(std::wstring(text));
}
Cell number(u64 value) {
    return Cell{Cell::Type::Number, {}, value};
}
Cell numberIf(bool known, u64 value) {
    return known ? number(value) : Cell{};
}
Cell flag(bool value) {
    return Cell{Cell::Type::Flag, {}, value ? 1ull : 0ull};
}
Cell idIf(u64 id) {
    return id ? cell(format(L"%llx", (unsigned long long)id)) : Cell{};
}
Cell timeIf(u64 fileTime) {
    return fileTime ? cell(historyIsoTime(fileTime)) : Cell{};
}

const wchar_t* endKindName(EndKind k) {
    switch (k) {
        case EndKind::Running: return L"running";
        case EndKind::Exact: return L"exact";
        case EndKind::Approximate: return L"approximate";
        default: return L"not seen";
    }
}

// What an export holds, for both formats. Where nothing is known a CSV field is empty and a JSON
// value is null.
struct Column {
    const wchar_t* csv;
    const wchar_t* json;
    Cell (*of)(const ProcRecord& r);
};
const Column kColumns[] = {
    {L"start", L"start",
     [](const ProcRecord& r) {
         return timeIf(r.start);
     }},
    {L"end", L"end",
     [](const ProcRecord& r) {
         return timeIf(r.end);
     }},
    {L"end_state", L"endState",
     [](const ProcRecord& r) {
         return cell(endKindName(r.endKind));
     }},
    {L"pid", L"pid",
     [](const ProcRecord& r) {
         return number(r.pid);
     }},
    {L"parent_pid", L"parentPid",
     [](const ProcRecord& r) {
         return number(r.ppid);
     }},
    {L"parent_start", L"parentStart",
     [](const ProcRecord& r) {
         return timeIf(r.parentStart);
     }},
    {L"creator_pid", L"creatorPid",
     [](const ProcRecord& r) {
         return numberIf(r.creatorPid != 0, r.creatorPid);
     }},
    {L"creator_name", L"creatorName",
     [](const ProcRecord& r) {
         return cell(r.creatorName);
     }},
    {L"name", L"name",
     [](const ProcRecord& r) {
         return cell(r.name);
     }},
    {L"path", L"path",
     [](const ProcRecord& r) {
         return cell(r.path);
     }},
    {L"path_is_guess", L"pathIsGuess",
     [](const ProcRecord& r) {
         return flag(r.pathGuessed);
     }},
    {L"command_line", L"commandLine",
     [](const ProcRecord& r) {
         return cell(r.commandLine);
     }},
    {L"user", L"user",
     [](const ProcRecord& r) {
         return cell(r.user);
     }},
    {L"session", L"session",
     [](const ProcRecord& r) {
         return number(r.session);
     }},
    {L"integrity", L"integrity",
     [](const ProcRecord& r) {
         return cell(integrityName(r.integrity));
     }},
    {L"exit_code", L"exitCode",
     [](const ProcRecord& r) {
         return numberIf(r.hasExitCode, r.exitCode);
     }},
    {L"seen_at_creation", L"seenAtCreation",
     [](const ProcRecord& r) {
         return flag(r.exact);
     }},
    {L"from_boot_trace", L"fromBootTrace",
     [](const ProcRecord& r) {
         return flag(r.fromBoot);
     }},
    {L"origin", L"origin",
     [](const ProcRecord& r) {
         return cell(originKindName(r.origin.kind));
     }},
    {L"origin_name", L"originName",
     [](const ProcRecord& r) {
         return cell(r.origin.name);
     }},
    {L"origin_detail", L"originDetail",
     [](const ProcRecord& r) {
         return cell(r.origin.detail);
     }},
    {L"origin_entry", L"originEntry",
     [](const ProcRecord& r) {
         return cell(r.origin.entryText());
     }},
    {L"signature", L"signature",
     [](const ProcRecord& r) {
         return cell(signStateName(r.sign));
     }},
    {L"signer", L"signer",
     [](const ProcRecord& r) {
         return cell(r.signer);
     }},
    {L"sha256", L"sha256",
     [](const ProcRecord& r) {
         return cell(r.sha256);
     }},
    {L"file_changed_since", L"fileChangedSince",
     [](const ProcRecord& r) {
         return flag(r.fileChanged);
     }},
    {L"id", L"id",
     [](const ProcRecord& r) {
         return idIf(r.id);
     }},
    {L"parent_id", L"parentId",
     [](const ProcRecord& r) {
         return idIf(r.parentId);
     }},
};

template <class RecordAt>
std::wstring exportRecords(const std::wstring& path, bool json, size_t count, RecordAt recordAt) {
    ExportFile file;
    if (!file.create(path) || !file.add(json ? std::wstring(L"[\r\n") : historyCsvHeader())) return file.error();
    for (size_t i = 0; i < count; ++i) {
        const std::wstring text = json ? L"  " + historyJson(recordAt(i)) + (i + 1 < count ? L",\r\n" : L"\r\n")
                                       : historyCsvLine(recordAt(i));
        if (!file.add(text)) return file.error();
    }
    if (json) file.add(L"]\r\n");
    file.finish();
    return file.error();
}

}   // namespace

std::wstring historyCsvHeader() {
    std::wstring line;
    for (const Column& c : kColumns)
        line += (line.empty() ? L"" : L",") + std::wstring(c.csv);
    return line + L"\r\n";
}

std::wstring historyCsvLine(const ProcRecord& r) {
    std::wstring line;
    for (const Column& c : kColumns) {
        const Cell value = c.of(r);
        if (&c != kColumns) line += L',';
        switch (value.type) {
            case Cell::Type::Text: line += csvField(value.text, CsvQuotes::Always); break;
            case Cell::Type::Number: line += std::to_wstring(value.number); break;
            case Cell::Type::Flag: line += value.number ? L"yes" : L"no"; break;
            default: break;
        }
    }
    return line + L"\r\n";
}

std::wstring historyJson(const ProcRecord& r) {
    std::wstring line = L"{";
    for (const Column& c : kColumns) {
        const Cell value = c.of(r);
        if (&c != kColumns) line += L',';
        line += L"\"" + std::wstring(c.json) + L"\":";
        switch (value.type) {
            case Cell::Type::Text: line += jsonString(value.text); break;
            case Cell::Type::Number: line += std::to_wstring(value.number); break;
            case Cell::Type::Flag: line += value.number ? L"true" : L"false"; break;
            default: line += L"null"; break;
        }
    }
    return line + L"}";
}

std::wstring historyExport(const std::wstring& path, bool json, const std::vector<ProcRecord>& records) {
    return exportRecords(path, json, records.size(), [&](size_t i) -> const ProcRecord& { return records[i]; });
}

std::wstring historyExport(const std::wstring& path, bool json,
                           const std::vector<std::shared_ptr<const ProcRecord>>& records) {
    return exportRecords(path, json, records.size(), [&](size_t i) -> const ProcRecord& { return *records[i]; });
}

}   // namespace tw
