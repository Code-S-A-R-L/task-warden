#include "core/fileinfo_version.h"

#include <winver.h>

namespace tw::version {

namespace {

constexpr size_t kMaxTranslations = 16;        // languages of one file that are looked through
constexpr size_t kLongestVersionText = 1024;   // characters of one entry that are kept

// Every block is {WORD length, WORD valueLength, WORD type, WCHAR key[], padding, value, padding,
// blocks inside it}. Lengths are in bytes and count from the block's first one, except that a text's
// value length (type 1) is in characters. Everything begins at a multiple of four.
constexpr size_t kHeaderBytes = 6;
constexpr size_t kSmallestBlock = kHeaderBytes + sizeof(wchar_t);   // with a key of no characters
constexpr size_t kDeepest = 3;                                      // root, StringFileInfo, a table, a text
// zeros behind the whole, so that a look at one block more ends in them
constexpr size_t kSlack = 16;

constexpr size_t align4(size_t v) {
    return (v + 3) & ~size_t(3);
}

class Words {
public:
    Words(u8* data, size_t size) : data_(data), size_(size) {}
    u32 get(size_t at) const {
        u16 v = 0;
        if (at + sizeof(v) <= size_) memcpy(&v, data_ + at, sizeof(v));
        return v;
    }
    void set(size_t at, size_t value) const {
        const u16 v = static_cast<u16>(std::min<size_t>(value, 0xFFFF));
        if (at + sizeof(v) <= size_) memcpy(data_ + at, &v, sizeof(v));
    }

private:
    u8* data_;
    size_t size_;
};

// Where the value of the block at `at` begins; 0 when its key does not end before the block does.
size_t valueOf(const Words& words, size_t at, size_t end) {
    size_t p = at + kHeaderBytes;
    while (p + sizeof(wchar_t) <= end && words.get(p))
        p += sizeof(wchar_t);
    return p + sizeof(wchar_t) <= end ? align4(p + sizeof(wchar_t)) : 0;
}

// How the value's length counts. (That of the whole block's own value, a structure, is in bytes
// whatever its type says.)
size_t unitOf(const Words& words, size_t at) {
    return at && words.get(at + 4) == 1 ? sizeof(wchar_t) : 1;
}

// Makes the rest of a block, from `at` (a multiple of four) to `end`, into one that has no name and
// nothing in it: whatever is there is its value. When it is too little for a block, the bytes up to the
// next multiple of four, in which nothing begins, count as well.
void makeEmpty(const Words& words, size_t at, size_t end) {
    const size_t left = end - at, length = left < kSmallestBlock ? align4(left) : left;
    words.set(at, length);
    words.set(at + 2, length > kSmallestBlock ? length - kSmallestBlock : 0);
    if (length < kSmallestBlock) return;
    words.set(at + 4, 0);
    words.set(at + kHeaderBytes, 0);
}

// The block at `at`, which may go up to `limit`. False: it is none.
bool repair(const Words& words, size_t at, size_t limit, size_t depth) {
    if (limit < at + kSmallestBlock) return false;
    size_t length = words.get(at);
    if (length < kSmallestBlock) return false;
    if (length > limit - at) {
        length = limit - at;
        words.set(at, length);
    }
    const size_t end = at + length, value = valueOf(words, at, end);
    if (!value) return false;
    const size_t unit = unitOf(words, at), room = value < end ? end - value : 0;
    size_t valueLength = words.get(at + 2);
    if (valueLength * unit > room) {
        valueLength = room / unit;
        words.set(at + 2, valueLength);
    }
    if (depth >= kDeepest) return true;
    for (size_t child = align4(value + valueLength * unit); child < end;) {
        if (!repair(words, child, end, depth + 1)) {
            makeEmpty(words, child, end);
            break;
        }
        child = align4(child + words.get(child));
    }
    return true;
}

std::wstring keyOf(const Words& words, size_t at, size_t end) {
    std::wstring key;
    for (size_t p = at + kHeaderBytes; p + sizeof(wchar_t) <= end && words.get(p); p += sizeof(wchar_t))
        key.push_back(static_cast<wchar_t>(words.get(p)));
    return key;
}

// Key ("040904B0") of the first string table in a repaired block. Needed for resources whose
// \VarFileInfo\Translation is missing or names a table that does not exist.
std::wstring firstStringTableKey(const Words& words) {
    const size_t rootEnd = words.get(0);
    const auto firstChild = [&](size_t at, size_t end) {
        return align4(valueOf(words, at, end) + words.get(at + 2) * unitOf(words, at));
    };
    for (size_t p = firstChild(0, rootEnd); p + kSmallestBlock <= rootEnd;) {
        const size_t length = words.get(p);
        if (length < kSmallestBlock) break;
        const size_t end = p + length;
        if (keyOf(words, p, end) == L"StringFileInfo") {
            const size_t table = firstChild(p, end);
            const std::wstring key = table + kSmallestBlock <= end ? keyOf(words, table, end) : std::wstring();
            if (key.size() == 8) return key;
        }
        p = align4(end);
    }
    return {};
}

struct BlockValue {
    const u8* data = nullptr;
    size_t bytes = 0;     // from there to the end of the block
    size_t claimed = 0;   // the length the resource gives the value, in bytes or characters
};

// VerQueryValueW is not told how large the block is, and passes on whatever length the resource
// claims: nothing is read past `bytes`.
BlockValue queryBlock(const std::vector<u8>& block, const std::wstring& name) {
    void* value = nullptr;
    UINT claimed = 0;
    if (!VerQueryValueW(block.data(), name.c_str(), &value, &claimed) || !value || !claimed) return {};
    const uintptr_t at = reinterpret_cast<uintptr_t>(value), begin = reinterpret_cast<uintptr_t>(block.data()),
                    end = begin + block.size();
    if (at < begin || at >= end) return {};
    return {static_cast<const u8*>(value), static_cast<size_t>(end - at), claimed};
}

std::wstring versionString(const std::vector<u8>& block, const std::wstring& table, const wchar_t* name) {
    const BlockValue v = queryBlock(block, L"\\StringFileInfo\\" + table + L"\\" + name);
    // (Some resource compilers give the length in bytes instead of characters: it is an upper limit only.)
    const size_t chars = std::min({v.claimed, v.bytes / sizeof(wchar_t), kLongestVersionText});
    if (!chars) return {};
    std::wstring s(chars, L'\0');
    memcpy(s.data(), v.data, chars * sizeof(wchar_t));
    s.resize(wcsnlen(s.data(), chars));
    return trim(s);
}

std::wstring dottedVersion(DWORD ms, DWORD ls) {
    return format(L"%u.%u.%u.%u", HIWORD(ms), LOWORD(ms), HIWORD(ls), LOWORD(ls));
}

// A free-form version string cut down to the version itself: "1, 2, 0, 5" -> "1.2.0.5",
// "101.7 (release/branch, build details)" -> "101.7".
std::wstring tidyVersionString(std::wstring s) {
    if (!s.empty() && s.find_first_not_of(L"0123456789, ") == std::wstring::npos) {
        std::wstring dotted;
        for (const std::wstring& part : split(s, L',')) {
            if (!dotted.empty()) dotted += L'.';
            dotted += trim(part);
        }
        return dotted;
    }
    const size_t space = s.find_first_of(L" \t");
    if (space != std::wstring::npos) s.resize(space);
    return s;
}

// The string tables to try, in order: the declared translations, the usual suspects, whatever is really there.
std::vector<std::wstring> tablesOf(const std::vector<u8>& block, const Words& words) {
    std::vector<std::wstring> tables;
    const auto add = [&](const std::wstring& t) {
        const bool known =
            std::any_of(tables.begin(), tables.end(), [&](const std::wstring& x) { return equalsI(x, t); });
        if (!t.empty() && !known) tables.push_back(t);
    };
    const BlockValue translations = queryBlock(block, L"\\VarFileInfo\\Translation");
    WORD pair[2];   // language, code page
    const size_t count = std::min(std::min(translations.claimed, translations.bytes) / sizeof(pair), kMaxTranslations);
    for (size_t i = 0; i < count; ++i) {
        memcpy(pair, translations.data + i * sizeof(pair), sizeof(pair));
        add(format(L"%04X%04X", pair[0], pair[1]));
    }
    for (const wchar_t* t : {L"040904B0", L"040904E4", L"000004B0", L"04090000"})
        add(t);
    add(firstStringTableKey(words));
    return tables;
}

}   // namespace

bool repairBlock(std::vector<u8>& block) {
    const size_t size = block.size();
    block.resize(size + kSlack, 0);
    const Words words(block.data(), block.size());
    return repair(words, 0, size, 0) && keyOf(words, 0, words.get(0)) == L"VS_VERSION_INFO";
}

bool readBlock(std::vector<u8>& block, VersionInfo& out) {
    if (!repairBlock(block)) return false;
    VS_FIXEDFILEINFO fixed{};
    const BlockValue root = queryBlock(block, L"\\");
    bool haveFixed = root.claimed >= sizeof(fixed) && root.bytes >= sizeof(fixed);
    if (haveFixed) memcpy(&fixed, root.data, sizeof(fixed));
    haveFixed = haveFixed && fixed.dwSignature == VS_FFI_SIGNATURE;

    const std::vector<std::wstring> tables = tablesOf(block, Words(block.data(), block.size()));
    const auto lookup = [&](const wchar_t* name) {
        for (const std::wstring& t : tables) {
            std::wstring s = versionString(block, t, name);
            if (!s.empty()) return s;
        }
        return std::wstring();
    };
    out.description = lookup(L"FileDescription");
    out.company = lookup(L"CompanyName");
    out.productName = lookup(L"ProductName");
    out.originalName = lookup(L"OriginalFilename");
    out.copyright = lookup(L"LegalCopyright");

    // A zeroed fixed block next to a real version string means the author only filled in the strings.
    const auto version = [&](DWORD ms, DWORD ls, const wchar_t* name) {
        if (haveFixed && (ms || ls)) return dottedVersion(ms, ls);
        const std::wstring text = tidyVersionString(lookup(name));
        return text.empty() && haveFixed ? dottedVersion(ms, ls) : text;
    };
    out.fileVersion = version(fixed.dwFileVersionMS, fixed.dwFileVersionLS, L"FileVersion");
    out.productVersion = version(fixed.dwProductVersionMS, fixed.dwProductVersionLS, L"ProductVersion");
    return true;
}

}   // namespace tw::version
