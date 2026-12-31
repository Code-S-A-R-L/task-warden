#include "core/event_filter.h"

#include "core/filter_words.h"

namespace tw {

namespace {

// A whole decimal number that fits a process id, and nothing else.
bool parsePid(std::wstring_view text, u32& pid) {
    if (text.empty() || text.size() > 10) return false;
    u64 value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        value = value * 10 + (u64)(ch - L'0');
    }
    pid = (u32)value;
    return value <= 0xFFFFFFFFull;
}

}   // namespace

EventFilter::EventFilter(std::wstring_view typed) {
    using In = Term::In;
    static constexpr std::pair<const wchar_t*, In> kColumns[] = {
        {L"pid", In::Pid},      {L"proc", In::Process},        {L"process", In::Process},
        {L"op", In::Operation}, {L"operation", In::Operation}, {L"path", In::Path},
        {L"result", In::Result}};
    for (FilterWord& word : filterWords(typed)) {
        Term t;
        t.exclude = word.exclude;
        t.text = std::move(word.text);
        const size_t colon = t.text.find(L':');
        if (colon != std::wstring::npos && colon + 1 < t.text.size()) {
            const std::wstring_view column = std::wstring_view(t.text).substr(0, colon);
            for (auto& [name, in] : kColumns) {
                if (!equalsI(column, name)) continue;
                t.in = in;
                t.text.erase(0, colon + 1);
                break;
            }
        }
        if (t.in == In::Pid && !parsePid(t.text, t.pid)) {
            t.in = In::Nothing;
            if (problem_.empty()) problem_ = L"\"" + t.text + L"\" is not a process number";
        }
        terms_.push_back(std::move(t));
    }
}

// The same few texts, operations and results come up again and again within a chunk: each is
// compared with a term once.
struct EventFilter::Memo {
    enum : u8 { Unknown, No, Yes };
    std::vector<u8> text;
    std::array<u8, (size_t)EvOp::Count> op{};
    std::unordered_map<u32, bool> status;

    template <class Test>
    static bool once(u8& known, Test test) {
        if (known == Unknown) known = test() ? Yes : No;
        return known == Yes;
    }
};

bool EventFilter::hits(const Term& t, const EventChunk& chunk, const StoredEvent& s, Memo& memo) {
    using In = Term::In;
    auto inText = [&](u32 position) {
        return Memo::once(memo.text[position], [&] { return containsI(*chunk.texts[position], t.text); });
    };
    auto inOperation = [&](bool classToo) {
        if (s.e.op >= EvOp::Count) return false;
        return Memo::once(memo.op[(size_t)s.e.op], [&] {
            return containsI(EventTracer::opName(s.e.op), t.text) ||
                   (classToo && containsI(EventTracer::className(s.e.cls), t.text));
        });
    };
    auto inResult = [&] {
        auto it = memo.status.find(s.e.status);
        if (it == memo.status.end())
            it = memo.status.emplace(s.e.status, containsI(EventTracer::statusText(s.e.status), t.text)).first;
        return it->second;
    };
    switch (t.in) {
        case In::Pid: return s.e.pid == t.pid;
        case In::Process: return inText(s.process);
        case In::Operation: return inOperation(true);
        case In::Path: return inText(s.path);
        case In::Result: return inResult();
        case In::Everything: return inText(s.path) || inText(s.process) || inOperation(false) || inResult();
        case In::Nothing: break;
    }
    return false;
}

void EventFilter::select(const EventChunk& chunk, u64 from, std::vector<u64>& numbers) const {
    std::vector<Memo> memos(terms_.size());
    for (Memo& m : memos)
        m.text.assign(chunk.texts.size(), Memo::Unknown);
    for (size_t i = from > chunk.first ? (size_t)(from - chunk.first) : 0; i < chunk.events.size(); ++i) {
        bool all = true;
        for (size_t k = 0; k < terms_.size() && all; ++k)
            all = hits(terms_[k], chunk, chunk.events[i], memos[k]) != terms_[k].exclude;
        if (all) numbers.push_back(chunk.first + i);
    }
}

std::wstring filterWord(const wchar_t* column, std::wstring_view value, bool exclude) {
    return std::wstring(exclude ? L"-" : L"") + column + L":" + quotedWord(value);
}

}   // namespace tw
