#include "core/fileinfo_manifest.h"

namespace tw::package {

// ---------------------------------------------------------------- the text
std::wstring decodeText(const std::vector<u8>& bytes) {
    const bool little = bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE;
    const bool big = bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF;
    if (little || big) {
        std::wstring out((bytes.size() - 2) / sizeof(wchar_t), L'\0');   // (an odd byte at the end is half a character)
        memcpy(out.data(), bytes.data() + 2, out.size() * sizeof(wchar_t));
        if (big)
            for (wchar_t& c : out)
                c = wchar_t(_byteswap_ushort(c));
        return out;
    }
    const bool marked = bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF;
    const size_t skip = marked ? 3 : 0;
    return widen(std::string_view(reinterpret_cast<const char*>(bytes.data()) + skip, bytes.size() - skip));
}

namespace {

std::optional<u32> hexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return u32(c - L'0');
    if (c >= L'a' && c <= L'f') return u32(c - L'a' + 10);
    if (c >= L'A' && c <= L'F') return u32(c - L'A' + 10);
    return std::nullopt;
}

// "&#38;" or "&#x26;" at the start of `s`: adds the character to `out` and returns the length of the
// reference; 0 when it is none.
size_t decodeCharacterReference(std::wstring_view s, std::wstring& out) {
    if (!s.starts_with(L"&#")) return 0;
    const bool hex = s.size() > 2 && s[2] == L'x';
    u32 code = 0;
    size_t i = hex ? 3 : 2;
    const size_t first = i;
    for (; i < s.size() && s[i] != L';'; ++i) {
        const std::optional<u32> digit = hexDigit(s[i]);
        if (!digit || (!hex && *digit > 9)) return 0;
        code = code * (hex ? 16 : 10) + *digit;
        if (code > 0x10FFFF) return 0;
    }
    const bool surrogate = code >= 0xD800 && code <= 0xDFFF;
    if (i == first || i >= s.size() || !code || surrogate) return 0;
    if (code >= 0x10000) {
        out.push_back(wchar_t(0xD800 + ((code - 0x10000) >> 10)));
        out.push_back(wchar_t(0xDC00 + ((code - 0x10000) & 0x3FF)));
    } else {
        out.push_back(wchar_t(code));
    }
    return i + 1;
}

std::wstring decodeXmlEntities(std::wstring_view s) {
    static constexpr std::pair<std::wstring_view, wchar_t> kEntities[] = {
        {L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&quot;", L'"'}, {L"&apos;", L'\''}};
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        size_t taken = 0;
        if (s[i] == L'&') {
            taken = decodeCharacterReference(s.substr(i), out);
            for (const auto& [text, ch] : kEntities) {
                if (taken || !s.substr(i).starts_with(text)) continue;
                out.push_back(ch);
                taken = text.size();
            }
        }
        if (!taken) {
            out.push_back(s[i]);
            taken = 1;
        }
        i += taken;
    }
    return out;
}

struct XmlTag {
    std::wstring_view name;         // without its namespace prefix
    std::wstring_view attributes;   // everything between the name and the end of the tag
    size_t end = 0;                 // where the text after the tag begins
    bool closing = false;           // </name>
    bool empty = false;             // <name/>
};

// What a part of a document that is not a tag ends with; empty: `rest` begins with a tag.
std::wstring_view endOfNonTag(std::wstring_view rest) {
    if (rest.starts_with(L"<!--")) return L"-->";
    if (rest.starts_with(L"<![CDATA[")) return L"]]>";
    if (rest.starts_with(L"<?")) return L"?>";
    if (rest.starts_with(L"<!")) return L">";
    return {};
}

// Goes through the tags of a document one by one. Comments, CDATA sections, declarations and
// processing instructions are passed over: what looks like a tag in there is none.
class XmlTags {
public:
    explicit XmlTags(std::wstring_view xml) noexcept : xml_(xml) {}

    bool next(XmlTag& tag) {
        while ((pos_ = xml_.find(L'<', pos_)) != std::wstring_view::npos) {
            const std::wstring_view end = endOfNonTag(xml_.substr(pos_));
            if (end.empty()) return read(tag);
            const size_t at = xml_.find(end, pos_ + 2);
            if (at == std::wstring_view::npos) return false;
            pos_ = at + end.size();
        }
        return false;
    }

private:
    bool read(XmlTag& tag) {
        size_t p = pos_ + 1;
        tag.closing = p < xml_.size() && xml_[p] == L'/';
        if (tag.closing) ++p;
        const size_t name = p;
        while (p < xml_.size() && !iswspace(xml_[p]) && xml_[p] != L'>' && xml_[p] != L'/')
            ++p;
        tag.name = xml_.substr(name, p - name);
        if (const size_t colon = tag.name.find(L':'); colon != std::wstring_view::npos)
            tag.name.remove_prefix(colon + 1);
        const size_t attributes = p;
        wchar_t quote = 0;   // a '>' inside a quoted value does not end the tag
        for (; p < xml_.size() && (quote || xml_[p] != L'>'); ++p) {
            if (quote) {
                if (xml_[p] == quote) quote = 0;
            } else if (xml_[p] == L'"' || xml_[p] == L'\'') {
                quote = xml_[p];
            }
        }
        if (p >= xml_.size()) return false;
        tag.empty = p > attributes && xml_[p - 1] == L'/';
        tag.attributes = xml_.substr(attributes, p - attributes - (tag.empty ? 1 : 0));
        pos_ = p + 1;
        tag.end = pos_;
        return true;
    }

    std::wstring_view xml_;
    size_t pos_ = 0;
};

// Value of an attribute called exactly `name`.
std::wstring xmlAttribute(std::wstring_view attributes, std::wstring_view name) {
    size_t p = 0;
    const auto skipBlanks = [&] {
        while (p < attributes.size() && iswspace(attributes[p]))
            ++p;
    };
    for (;;) {
        skipBlanks();
        const size_t start = p;
        while (p < attributes.size() && !iswspace(attributes[p]) && attributes[p] != L'=')
            ++p;
        const std::wstring_view found = attributes.substr(start, p - start);
        skipBlanks();
        if (p >= attributes.size() || attributes[p] != L'=') return {};
        ++p;
        skipBlanks();
        if (p >= attributes.size() || (attributes[p] != L'"' && attributes[p] != L'\'')) return {};
        const size_t close = attributes.find(attributes[p], p + 1);
        if (close == std::wstring_view::npos) return {};
        if (found == name) return trim(decodeXmlEntities(attributes.substr(p + 1, close - p - 1)));
        p = close + 1;
    }
}

// "#RRGGBB" or a name; nothing for "transparent" and what is not known.
std::optional<u32> parseColor(const std::wstring& name) {
    if (name.size() == 7 && name[0] == L'#') {
        u32 rgb = 0;
        for (const wchar_t c : name.substr(1)) {
            const std::optional<u32> digit = hexDigit(c);
            if (!digit) return std::nullopt;
            rgb = rgb * 16 + *digit;
        }
        return rgb;
    }
    static constexpr std::pair<const wchar_t*, u32> kNamed[] = {
        {L"black", 0x000000u},    {L"gray", 0x808080u},   {L"grey", 0x808080u},   {L"dimgray", 0x696969u},
        {L"darkgray", 0xA9A9A9u}, {L"red", 0xFF0000u},    {L"maroon", 0x800000u}, {L"green", 0x008000u},
        {L"olive", 0x808000u},    {L"blue", 0x0000FFu},   {L"navy", 0x000080u},   {L"teal", 0x008080u},
        {L"purple", 0x800080u},   {L"orange", 0xFFA500u}, {L"brown", 0xA52A2Au},
    };
    for (const auto& [text, rgb] : kNamed)
        if (equalsI(name, text)) return rgb;
    return std::nullopt;
}

// The number in a qualifier; 0 when it is none, or not from 1 to `most`.
int qualifierNumber(std::wstring_view digits, int most) {
    int n = 0;
    for (const wchar_t c : digits) {
        if (c < L'0' || c > L'9') return 0;
        n = n * 10 + (c - L'0');
        if (n > most) return 0;
    }
    return n;
}

}   // namespace

// ---------------------------------------------------------------- the manifest
Manifest readManifest(std::wstring_view xml, const std::wstring& program) {
    std::wstring_view first, ours;   // the attributes of each one's VisualElements
    std::wstring storeLogo;
    bool inProperties = false, inOurs = false;
    XmlTag tag;
    for (XmlTags tags(xml); tags.next(tag);) {
        if (tag.name == L"Properties") {
            inProperties = !tag.closing && !tag.empty;
        } else if (tag.name == L"Logo" && inProperties && !tag.closing && storeLogo.empty()) {
            const std::wstring_view text = xml.substr(tag.end);
            storeLogo = trim(decodeXmlEntities(text.substr(0, text.find(L'<'))));
        } else if (tag.name == L"Application") {
            std::wstring executable = tag.closing ? std::wstring() : xmlAttribute(tag.attributes, L"Executable");
            std::replace(executable.begin(), executable.end(), L'/', L'\\');
            inOurs = !executable.empty() && endsWithI(program, L"\\" + executable);
        } else if (tag.name == L"VisualElements" && !tag.closing) {
            if (first.empty()) first = tag.attributes;
            if (inOurs && ours.empty()) ours = tag.attributes;
        }
    }
    const std::wstring_view look = ours.empty() ? first : ours;
    Manifest m;
    m.logos = {
        {xmlAttribute(look, L"Square44x44Logo"), 44},
        {xmlAttribute(look, L"Square30x30Logo"), 30},   // Windows 8.1 manifests
        {xmlAttribute(look, L"SmallLogo"), 30},         // Windows 8 manifests
        {xmlAttribute(look, L"Square150x150Logo"), 150},
        {xmlAttribute(look, L"Logo"), 150},
        {storeLogo, 50},   // the store logo under <Properties>
    };
    m.background = parseColor(xmlAttribute(look, L"BackgroundColor"));
    return m;
}

std::wstring relativeLogoPath(const std::wstring& value) {
    if (value.find(L"..") != std::wstring::npos) return {};
    std::wstring relative = value;
    std::replace(relative.begin(), relative.end(), L'/', L'\\');
    relative.erase(0, relative.find_first_not_of(L'\\'));   // (all of it, when there is nothing else)
    return relative;
}

bool parseQualifiers(std::wstring_view qualifiers, int nominalPx, LogoForm& form) {
    constexpr int kMostTargetSize = 1024;   // pixels
    constexpr int kMostScale = 1000;        // per cent
    bool targetSize = false, scale = false, unplated = false, lightUnplated = false;
    int extras = 0;
    form.px = nominalPx;
    for (const std::wstring& q : split(qualifiers, L'_')) {
        const size_t dash = q.find(L'-');
        const std::wstring_view key = std::wstring_view(q).substr(0, dash);
        const std::wstring_view value =
            dash == std::wstring::npos ? std::wstring_view() : std::wstring_view(q).substr(dash + 1);
        if (equalsI(key, L"targetsize")) {
            const int n = qualifierNumber(value, kMostTargetSize);
            if (!n) return false;
            form.px = n;
            targetSize = true;
        } else if (equalsI(key, L"scale")) {
            const int n = qualifierNumber(value, kMostScale);
            if (!n) return false;
            form.px = std::max(1, nominalPx * n / 100);
            scale = true;
        } else if (equalsI(key, L"altform")) {
            if (equalsI(value, L"unplated"))
                unplated = true;
            else if (equalsI(value, L"lightunplated"))
                lightUnplated = true;
            else
                ++extras;
        } else if (equalsI(key, L"contrast")) {
            if (!equalsI(value, L"standard")) return false;
        } else if (equalsI(key, L"theme")) {
            extras += equalsI(value, L"light") ? 2 : 1;   // dark-theme art (a light shape) is what gets a plate
        } else {
            ++extras;   // language, device family...: usable, but a neutral asset is the safer pick
        }
    }
    const int kind = unplated ? 0 : lightUnplated ? 1 : targetSize ? 2 : scale ? 3 : 4;
    form.rank = kind * 8 + std::min(extras, 7);
    return true;
}

// ---------------------------------------------------------------- the resource index
std::wstring indexReference(const std::wstring& packageFullName, std::wstring relative) {
    // would end the reference it is put into, or cannot be in a file's name
    constexpr const wchar_t* kNotInAPath = L"@{}?:*\"<>|";
    if (packageFullName.empty() || relative.empty()) return {};
    if (relative.find_first_of(kNotInAPath) != std::wstring::npos ||
        packageFullName.find_first_of(kNotInAPath) != std::wstring::npos)
        return {};
    std::replace(relative.begin(), relative.end(), L'\\', L'/');
    return L"@{" + packageFullName + L"?ms-resource:///Files/" + relative + L"}";
}

std::wstring withoutQualifiers(const std::wstring& path) {
    const std::wstring dir = dirName(path), file = baseName(path);
    const size_t firstDot = file.find(L'.'), lastDot = file.find_last_of(L'.');
    if (dir.empty() || firstDot == std::wstring::npos || firstDot == 0) return {};
    return dir + L"\\" + file.substr(0, firstDot) + file.substr(lastDot);
}

}   // namespace tw::package
