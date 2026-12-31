#include "views/history_list.h"

#include "core/fileinfo.h"
#include "core/process.h"
#include "views/grid_util.h"

namespace app {

using namespace tw;

// ================================================================ how a record reads
std::wstring exitText(const ProcRecord& r) {
    if (!r.hasExitCode) return {};
    return r.exitCode > 0xFFFF ? format(L"0x%08X", r.exitCode) : std::to_wstring(r.exitCode);
}

std::wstring livedText(const ProcRecord& r, u64 now) {
    const std::optional<double> seconds = r.lifetime(now);
    if (!seconds) return L"ended, not seen when";
    return (r.isEndApprox() ? L"~" : L"") + historyDuration(*seconds);
}

std::wstring signText(const ProcRecord& r) {
    switch (r.sign) {
        case SignState::Valid: return r.signer;
        case SignState::Unsigned: return L"Not signed";
        case SignState::Invalid: return L"Invalid signature";
        case SignState::Error: return L"File gone";
        default: return {};
    }
}

std::wstring commandText(const ProcRecord& r) {
    return r.commandLine.empty() ? r.path : r.commandLine;
}

std::wstring creatorText(const ProcRecord& r) {
    return format(L"%s (%u)", r.creatorName.empty() ? L"process" : r.creatorName.c_str(), r.creatorPid);
}

namespace {

std::wstring startedInFull(const ProcRecord& r) {
    std::wstring s = historyTime(r.start, true);
    s += r.exact ? L"  (reported by the kernel)" : L"  (found at a sample)";
    if (r.fromBoot) s += L"  (from the boot-time trace)";
    return s;
}

std::wstring endedInFull(const ProcRecord& r) {
    if (!r.isEnded()) return L"still running";
    if (r.endNotSeen()) return L"yes, time unknown";
    return historyTime(r.end, true) + (r.isEndApprox() ? L"  (about)" : L"");
}

std::wstring parentInFull(const ProcRecord& r) {
    std::wstring s = format(L"process %u", r.ppid);
    if (r.parentStart) s += L", started " + historyTime(r.parentStart, true);
    return s;
}

}   // namespace

std::wstring describeRecord(const ProcRecord& r, u64 now) {
    std::wstring s = format(L"%s  (process %u)\n", r.name.c_str(), r.pid);
    auto line = [&](const wchar_t* label, const std::wstring& value, const wchar_t* note = L"") {
        if (!value.empty()) s += format(L"%-14s%s%s\n", label, value.c_str(), note);
    };
    line(L"Started:", startedInFull(r));
    line(L"Ended:", endedInFull(r));
    line(L"Lived:", livedText(r, now));
    line(L"Exit code:", exitText(r));
    line(L"Program:", r.path, r.pathGuessed ? L"  (from its command line, not confirmed)" : L"");
    line(L"Command line:", r.commandLine);
    line(L"User:", r.user);
    line(L"Session:", std::to_wstring(r.session));
    if (r.integrity != Integrity::Unknown) line(L"Integrity:", integrityName(r.integrity));
    line(L"Parent:", parentInFull(r));
    if (r.creatorPid) line(L"Created by:", creatorText(r) + L", not by the recorded parent");
    line(L"Started by:", originLabel(r.origin));
    line(L"", r.origin.detail);
    // (Both are of the file that was there when it was looked at, which was after the process had started.)
    const wchar_t* changed = r.fileChanged ? L"  (the file changed after the process started)" : L"";
    line(L"Signature:", signText(r), changed);
    line(L"SHA-256:", r.sha256, changed);
    return s;
}

LocalDay localDayOf(u64 time) {
    constexpr u64 kDay = 24 * 3600 * kFileTimeSecond;
    // Midnight, local time, of the day a local time falls on - as UTC.
    auto midnight = [](SYSTEMTIME local, u64& utc) {
        local.wHour = local.wMinute = local.wSecond = local.wMilliseconds = 0;
        SYSTEMTIME st{};
        FILETIME ft{};
        if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &st) || !SystemTimeToFileTime(&st, &ft)) return false;
        utc = fileTimeToU64(ft);
        return true;
    };
    auto toFileTime = [](u64 t) {
        return FILETIME{(DWORD)t, (DWORD)(t >> 32)};
    };
    const FILETIME ft = toFileTime(time);
    SYSTEMTIME utc{}, local{}, next{};
    FILETIME localFt{};
    LocalDay day;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    local.wHour = 12;   // 24 hours after noon it is the next day, however long the night
    if (!SystemTimeToFileTime(&local, &localFt)) return {};
    const FILETIME nextFt = toFileTime(fileTimeToU64(localFt) + kDay);
    if (!FileTimeToSystemTime(&nextFt, &next) || !midnight(local, day.begin) || !midnight(next, day.end)) return {};
    return day;
}

std::wstring timeText(u64 time, const LocalDay& today) {
    return historyTime(time, !today.holds(time));
}

// ================================================================ the filter
TimelineFilter::TimelineFilter(std::wstring_view typed) : words_(takeColumns(typed)) {}

std::wstring TimelineFilter::takeColumns(std::wstring_view typed) {
    std::wstring others;   // exactly as they were typed
    size_t at = 0;
    while (at < typed.size()) {
        if (typed[at] == L' ') {
            ++at;
            continue;
        }
        size_t end = at;
        for (bool quoted = false; end < typed.size() && (quoted || typed[end] != L' '); ++end)
            if (typed[end] == L'"') quoted = !quoted;
        const std::wstring_view word = typed.substr(at, end - at);
        at = end;

        const size_t colon = word.find(L':');
        const std::wstring_view column = colon == std::wstring_view::npos ? std::wstring_view() : word.substr(0, colon);
        std::wstring value;
        if (!column.empty())
            for (wchar_t ch : word.substr(colon + 1))
                if (ch != L'"') value += ch;
        if (!value.empty() && equalsI(column, L"name")) {
            name_ = value;
        } else if (!value.empty() && equalsI(column, L"path")) {
            path_ = value;
        } else if (!value.empty() && equalsI(column, L"parent") && value.size() <= 16 &&
                   value.find_first_not_of(L"0123456789abcdefABCDEF") == std::wstring::npos) {
            parent_ = _wcstoui64(value.c_str(), nullptr, 16);
        } else {
            if (!others.empty()) others += L' ';
            others += word;
        }
    }
    return others;
}

bool TimelineFilter::matches(const ProcRecord& r) const {
    return (!parent_ || r.parentId == parent_) && (name_.empty() || equalsI(r.name, name_)) &&
           (path_.empty() || equalsI(r.path, path_)) && words_.matches(r);
}

std::wstring TimelineFilter::forProgram(const std::wstring& name, const std::wstring& path) {
    return path.empty() ? L"name:" + quotedWord(name) : L"path:" + quotedWord(path);
}

std::wstring TimelineFilter::forChildrenOf(u64 record) {
    return format(L"parent:%016llx", record);
}

// ================================================================ the list
const ProcRecord* HistoryList::find(u64 id) const {
    auto it = byId.find(id);
    return it == byId.end() ? nullptr : all[it->second].get();
}

std::wstring HistoryList::parentText(const ProcRecord& r) const {
    if (const ProcRecord* parent = r.parentId ? find(r.parentId) : nullptr)
        return format(L"%s (%u)", parent->name.c_str(), r.ppid);
    return r.ppid ? format(L"(%u) not recorded", r.ppid) : std::wstring();
}

namespace {

// What a row is sorted by: what the column shows of it. A row for which the column has nothing to
// show comes before every row for which it has.
struct SortKey {
    double number = 0;
    std::wstring text;
};
constexpr double kNothingToShow = -1;   // (every number shown is 0 or more)

SortKey sortKey(const HistoryList& list, const ProcRecord& r, HistCol column, u64 now) {
    switch (column) {
        case HistCol::Process: return {0, r.name};
        case HistCol::Pid: return {(double)r.pid, {}};
        case HistCol::Lived: return {r.lifetime(now).value_or(kNothingToShow), {}};
        case HistCol::Exit: return {r.hasExitCode ? (double)r.exitCode : kNothingToShow, {}};
        case HistCol::Origin: return {0, originLabel(r.origin)};
        case HistCol::Parent: return {0, list.parentText(r)};
        case HistCol::User: return {0, r.user};
        case HistCol::Integrity: return {(double)r.integrity, {}};
        case HistCol::Signer: return {0, signText(r)};
        case HistCol::Command: return {0, commandText(r)};
        case HistCol::Started: break;   // (the order every list begins with)
    }
    return {};
}

bool wasShortLived(const ProcRecord& r, u64 now) {
    const std::optional<double> seconds = r.lifetime(now);
    return r.isEnded() && seconds && *seconds < kShortLivedSeconds;
}

}   // namespace

HistoryList listHistory(std::vector<SharedRecord> all, const TimelineFilter& filter, bool shortLivedOnly,
                        const HistoryOrder& order, u64 now) {
    HistoryList list;
    list.all = std::move(all);
    list.byId.reserve(list.all.size());
    list.view.reserve(list.all.size());
    for (u32 i = 0; i < (u32)list.all.size(); ++i) {
        const ProcRecord& r = *list.all[i];
        list.byId[r.id] = i;
        if ((!shortLivedOnly || wasShortLived(r, now)) && filter.matches(r)) list.view.push_back(i);
    }
    // Rows that are equal in the column sorted by stay in the order they started in.
    std::stable_sort(list.view.begin(), list.view.end(),
                     [&](u32 x, u32 y) { return list.all[x]->start < list.all[y]->start; });
    if (order.column != HistCol::Started) {
        std::vector<std::pair<SortKey, u32>> keyed;
        keyed.reserve(list.view.size());
        for (u32 i : list.view)
            keyed.emplace_back(sortKey(list, *list.all[i], order.column, now), i);
        std::stable_sort(keyed.begin(), keyed.end(), [](const auto& x, const auto& y) {
            return x.first.number != y.first.number ? x.first.number < y.first.number
                                                    : compareI(x.first.text, y.first.text) < 0;
        });
        for (size_t k = 0; k < keyed.size(); ++k)
            list.view[k] = keyed[k].second;
    }
    if (order.descending) std::reverse(list.view.begin(), list.view.end());
    list.rowOfId.reserve(list.view.size());
    for (int row = 0; row < (int)list.view.size(); ++row)
        list.rowOfId[list.row(row).id] = row;
    return list;
}

}   // namespace app
