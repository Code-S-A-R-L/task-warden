#include "core/tracefile_events.h"

#include "core/etw_parse.h"

#include <tdh.h>

namespace tw::tracefile {

namespace {

constexpr size_t kFields = static_cast<size_t>(Field::Count);
constexpr u8 kLookUpsTried = 8;

// The bytes a value takes, when that follows from its type alone; 0 when it does not.
u32 fixedSizeOf(u16 inType, u32 pointerBytes) {
    switch (inType) {
        case TDH_INTYPE_INT8:
        case TDH_INTYPE_UINT8: return 1;
        case TDH_INTYPE_INT16:
        case TDH_INTYPE_UINT16: return 2;
        case TDH_INTYPE_INT32:
        case TDH_INTYPE_UINT32:
        case TDH_INTYPE_HEXINT32:
        case TDH_INTYPE_BOOLEAN:
        case TDH_INTYPE_FLOAT: return 4;
        case TDH_INTYPE_INT64:
        case TDH_INTYPE_UINT64:
        case TDH_INTYPE_HEXINT64:
        case TDH_INTYPE_FILETIME:
        case TDH_INTYPE_DOUBLE: return 8;
        case TDH_INTYPE_POINTER:
        case TDH_INTYPE_SIZET: return pointerBytes;
        case TDH_INTYPE_GUID:
        case TDH_INTYPE_SYSTEMTIME: return 16;
        default: return 0;
    }
}

// The process whose thread logged the event: for a start, the one that made the call. 0: not recorded.
u32 creatorOf(const EVENT_HEADER& h) {
    return h.ProcessId == 0xFFFFFFFFu ? 0 : h.ProcessId;
}

}   // namespace

Field fieldNamed(std::wstring_view name) {
    static constexpr struct {
        std::wstring_view name;
        Field field;
    } known[] = {{L"ProcessID", Field::ProcessId},   {L"ParentProcessID", Field::ParentId},
                 {L"SessionID", Field::SessionId},   {L"ExitCode", Field::ExitCode},
                 {L"CreateTime", Field::CreateTime}, {L"ExitTime", Field::ExitTime},
                 {L"ImageName", Field::ImageName}};
    static_assert(_countof(known) == kFields);
    for (const auto& k : known)
        if (name == k.name) return k.field;
    return Field::Other;
}

bool layoutFromManifest(EVENT_RECORD& event, std::vector<LayoutItem>& items) {
    constexpr ULONG kLargest = 1u << 20;
    ULONG size = 0;
    if (TdhGetEventInformation(&event, 0, nullptr, nullptr, &size) != ERROR_INSUFFICIENT_BUFFER ||
        size < sizeof(TRACE_EVENT_INFO) || size > kLargest)
        return false;
    std::vector<u8> buf(size);
    auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(buf.data());
    if (TdhGetEventInformation(&event, 0, nullptr, info, &size) != ERROR_SUCCESS) return false;
    const size_t arrayEnd = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray) +
                            static_cast<size_t>(info->TopLevelPropertyCount) * sizeof(EVENT_PROPERTY_INFO);
    if (arrayEnd > buf.size()) return false;
    items.clear();
    for (ULONG i = 0; i < info->TopLevelPropertyCount; ++i) {
        const EVENT_PROPERTY_INFO& p = info->EventPropertyInfoArray[i];
        // Only plain values whose size follows from their type; anything else ends the layout.
        constexpr int kNotPlain = PropertyStruct | PropertyParamLength | PropertyParamCount | PropertyParamFixedLength |
                                  PropertyParamFixedCount;
        if ((p.Flags & kNotPlain) || p.count != 1 || p.NameOffset >= buf.size()) break;
        items.push_back({p.nonStructType.InType,
                         fieldNamed(etwparse::readWide(buf.data(), static_cast<u32>(buf.size()), p.NameOffset))});
    }
    return true;
}

// ================================================================ the values of an event
struct LifeReader::Values {
    u64 number[kFields] = {};
    bool present[kFields] = {};
    std::wstring imageName;
    u64 operator[](Field f) const { return number[static_cast<size_t>(f)]; }
    bool has(Field f) const { return present[static_cast<size_t>(f)]; }
};

// Null when the layout cannot be told (now).
const LifeReader::Kind* LifeReader::layoutOf(EVENT_RECORD& event) {
    const EVENT_HEADER& h = event.EventHeader;
    Kind* kind = nullptr;
    for (Kind& k : kinds_)
        if (k.id == h.EventDescriptor.Id && k.version == h.EventDescriptor.Version &&
            IsEqualGUID(k.provider, h.ProviderId))
            kind = &k;
    if (!kind) {
        kind = &kinds_.emplace_back();
        kind->provider = h.ProviderId;
        kind->id = h.EventDescriptor.Id;
        kind->version = h.EventDescriptor.Version;
    }
    if (!kind->known && kind->failures < kLookUpsTried) {
        kind->known = lookUp_(event, kind->items);
        if (!kind->known) ++kind->failures;
    }
    return kind->known ? kind : nullptr;
}

// Reads the values of an event of the provider, as far as the event goes. False: its layout is not known.
bool LifeReader::valuesOf(EVENT_RECORD& event, Values& values) {
    const Kind* kind = layoutOf(event);
    if (!kind) return false;
    const u8* const data = static_cast<const u8*>(event.UserData);
    const u32 length = data ? static_cast<u32>(event.UserDataLength) : 0u;
    const u32 pointerBytes = (event.EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) ? 4u : 8u;
    u32 at = 0;
    for (const LayoutItem& item : kind->items) {
        if (at > length) return true;
        if (item.inType == TDH_INTYPE_UNICODESTRING) {
            std::wstring text = etwparse::readWide(data, length, at);
            // (no longer than the event, which has 64 KB at most)
            at += static_cast<u32>((text.size() + 1) * sizeof(wchar_t));
            if (item.field == Field::ImageName) values.imageName = std::move(text);
            continue;
        }
        if (item.inType == TDH_INTYPE_ANSISTRING) {
            const u32 begin = at;
            while (at < length && data[at])
                ++at;
            if (item.field == Field::ImageName && begin < at)
                values.imageName = widenAnsi(std::string_view(reinterpret_cast<const char*>(data + begin), at - begin));
            ++at;
            continue;
        }
        u32 size = fixedSizeOf(item.inType, pointerBytes);
        if (item.inType == TDH_INTYPE_SID) {
            if (at + 8 > length) return true;
            size = 8u + 4u * data[at + 1];
        }
        // a type whose size is not known here, or the end: what follows cannot be located
        if (!size || at + size > length) return true;
        if (item.field != Field::Other && size <= sizeof(u64)) {
            memcpy(&values.number[static_cast<size_t>(item.field)], data + at, size);
            values.present[static_cast<size_t>(item.field)] = true;
        }
        at += size;
    }
    return true;
}

// ================================================================ from two kinds of event to one record
bool LifeReader::endedSince(u32 pid, size_t start) const {
    const auto e = lastEnd_.find(pid);
    return e != lastEnd_.end() && e->second.at > start;
}

// The start already noted for this process id, if `life` is the other report of the same one.
// Being close in time is not enough: an id can go to a new process within that time, and the
// end of the old one be missing from the trace.
LifeReader::Noted* LifeReader::sameStartAs(const ProcLife& life, ReportedBy by) {
    const auto it = lastStart_.find(life.pid);
    if (it == lastStart_.end() || endedSince(life.pid, it->second.at)) return nullptr;
    const ProcLife& known = lives_[it->second.at];
    if (!sameStart(known.time, life.time)) return nullptr;
    // One kind of event reports a start once. (It can list the process as running as well, when
    // it started while the session was beginning.)
    if ((it->second.by & by) && known.what == life.what) return nullptr;
    // The kernel's own events have the short name, the provider's the full one.
    const std::wstring& shortName = by == ByKernel ? life.imageName : known.imageName;
    const std::wstring& fullName = by == ByKernel ? known.imageName : life.imageName;
    if (!shortName.empty() && !fullName.empty() && !etwparse::sameProgram(fullName, shortName)) return nullptr;
    return &it->second;
}

void LifeReader::start(ProcLife&& life, ReportedBy by, bool exactTime) {
    if (life.pid == 0) return;
    if (Noted* noted = sameStartAs(life, by)) {
        // The other kind of event for the same start: each adds what only it carries.
        ProcLife& known = lives_[noted->at];
        noted->by |= by;
        if (exactTime) known.time = life.time;
        if (known.what == ProcLife::What::Running && life.what == ProcLife::What::Start)
            known.what = ProcLife::What::Start;
        if (known.commandLine.empty()) known.commandLine = std::move(life.commandLine);
        if (known.imagePath.empty()) known.imagePath = std::move(life.imagePath);
        const bool fuller =
            known.imageName.size() < life.imageName.size() && startsWithI(life.imageName, known.imageName);
        if (known.imageName.empty() || fuller) known.imageName = std::move(life.imageName);
        if (known.userSid.empty()) known.userSid = std::move(life.userSid);
        if (!known.creatorPid) known.creatorPid = life.creatorPid;
        if (!known.ppid) known.ppid = life.ppid;
        return;
    }
    const u32 pid = life.pid;
    lives_.push_back(std::move(life));
    lastStart_[pid] = Noted{lives_.size() - 1, by};
}

void LifeReader::end(ProcLife&& life, ReportedBy by) {
    if (life.pid == 0) return;
    if (const auto it = lastEnd_.find(life.pid); it != lastEnd_.end()) {
        const auto s = lastStart_.find(life.pid);
        const bool startedSince = s != lastStart_.end() && s->second.at > it->second.at;
        // The same end, reported by the other kind of event.
        if (!startedSince && !(it->second.by & by) && sameStart(lives_[it->second.at].time, life.time)) {
            it->second.by |= by;
            return;
        }
    }
    const u32 pid = life.pid;
    lives_.push_back(std::move(life));
    lastEnd_[pid] = Noted{lives_.size() - 1, by};
}

// ================================================================ the events
void LifeReader::onEvent(EVENT_RECORD& event) {
    const EVENT_HEADER& h = event.EventHeader;
    if (etwparse::kernelSource(h.ProviderId) == etwparse::KernelSource::Process)
        onKernelEvent(event);
    else if (IsEqualGUID(h.ProviderId, kKernelProcessProvider))
        onProviderEvent(event);
}

void LifeReader::onKernelEvent(const EVENT_RECORD& event) {
    using etwparse::LifeOp;
    const EVENT_HEADER& h = event.EventHeader;
    const etwparse::Payload payload{static_cast<const u8*>(event.UserData), event.UserDataLength,
                                    h.EventDescriptor.Opcode, h.EventDescriptor.Version};
    // (the listing at the end says nothing new)
    if (payload.opcode < static_cast<u8>(LifeOp::Start) || payload.opcode >= static_cast<u8>(LifeOp::RunningAtEnd))
        return;
    etwparse::ProcessEvent p;
    if ((h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) || !etwparse::decodeProcess(payload, p)) {
        ++notDecoded_;
        return;
    }
    ProcLife life;
    life.what = p.op == LifeOp::Start ? ProcLife::What::Start
                : p.op == LifeOp::End ? ProcLife::What::End
                                      : ProcLife::What::Running;
    life.time = static_cast<u64>(h.TimeStamp.QuadPart);
    life.pid = p.pid;
    life.ppid = p.ppid;
    life.creatorPid = p.op == LifeOp::Start ? creatorOf(h) : 0;
    life.session = p.session;
    life.exitCode = p.exitStatus;
    life.imageName = std::move(p.imageName);
    life.commandLine = std::move(p.commandLine);
    life.userSid = std::move(p.sid);
    if (p.op == LifeOp::End)
        end(std::move(life), ByKernel);
    else
        start(std::move(life), ByKernel, false);
}

void LifeReader::onProviderEvent(EVENT_RECORD& event) {
    enum : u16 { ProcessStart = 1, ProcessStop = 2, ProcessRundown = 15 };   // the last: it was running already
    const EVENT_HEADER& h = event.EventHeader;
    const u64 stamp = static_cast<u64>(h.TimeStamp.QuadPart);
    const u16 id = h.EventDescriptor.Id;
    if (id != ProcessStart && id != ProcessStop && id != ProcessRundown) return;
    Values values;
    if (!valuesOf(event, values) || !values.has(Field::ProcessId)) {
        ++notDecoded_;
        return;
    }
    ProcLife life;
    life.pid = static_cast<u32>(values[Field::ProcessId]);
    if (id == ProcessStop) {
        life.what = ProcLife::What::End;
        life.time = values[Field::ExitTime] ? values[Field::ExitTime] : stamp;
        life.exitCode = static_cast<u32>(values[Field::ExitCode]);
        end(std::move(life), ByProvider);
        return;
    }
    life.what = id == ProcessStart ? ProcLife::What::Start : ProcLife::What::Running;
    const u64 created = values[Field::CreateTime];
    life.time = created ? created : stamp;
    life.ppid = static_cast<u32>(values[Field::ParentId]);
    life.session = static_cast<u32>(values[Field::SessionId]);
    life.creatorPid = id == ProcessStart ? creatorOf(h) : 0;
    if (!values.imageName.empty()) {
        life.imagePath = ntPathToDos(values.imageName);
        life.imageName = baseName(life.imagePath);
    }
    start(std::move(life), ByProvider, created != 0);
}

TraceReading LifeReader::finish(u32 code, std::wstring incomplete, std::vector<ProcLife>& out) {
    out.clear();
    TraceReading result;
    result.incomplete = std::move(incomplete);
    const auto missing = [&](const std::wstring& what) {
        result.incomplete += (result.incomplete.empty() ? L"" : L" ") + what;
    };
    if (code != ERROR_SUCCESS) {
        if (lives_.empty()) {
            result.error = L"Could not read the trace: " + errorMessage(code);
            return result;
        }
        missing(L"The trace could only be read in part: " + errorMessage(code));
    }
    if (notDecoded_) missing(format(L"%llu process events could not be understood.", notDecoded_));
    // Folding two events into one can move a start by a few milliseconds: put them back in order.
    std::stable_sort(lives_.begin(), lives_.end(),
                     [](const ProcLife& a, const ProcLife& b) { return a.time < b.time; });
    out = std::move(lives_);
    lives_.clear();
    lastStart_.clear();
    lastEnd_.clear();
    return result;
}

}   // namespace tw::tracefile
