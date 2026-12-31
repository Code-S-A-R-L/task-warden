// core/fileinfo_version: the version resource of a program file, repaired and then looked through with
// Windows' own VerQueryValue. An input is such a resource.
#include "fuzz.h"

#include "core/fileinfo_version.h"

using namespace fuzz;

namespace {

u32 word(const Bytes& b, size_t at) {
    return at + 2 <= b.size() ? u32(b[at]) | u32(b[at + 1]) << 8 : 0;
}

// What VerQueryValue counts on without looking: every block ends within the one around it, or within
// the few bytes up to the next multiple of four, and is long enough to go on from.
void checkTree(const Bytes& b, size_t at, size_t limit, int depth) {
    const size_t length = word(b, at), end = at + length;
    require(length >= 4 && end <= (limit + 3) / 4 * 4, "a block reaches out of the one around it");
    size_t p = at + 6;
    while (p + 2 <= end && word(b, p))
        p += 2;
    if (p + 2 > end) return;   // (the filling at the end of a block: too short for a name)
    const size_t value = (p + 2 + 3) / 4 * 4, unit = at && word(b, at + 4) == 1 ? 2 : 1, bytes = word(b, at + 2) * unit;
    require(!bytes || value + bytes <= end, "a value reaches out of its block");
    if (depth == 3) return;
    for (size_t child = (value + bytes + 3) / 4 * 4; child < end; child = (child + word(b, child) + 3) / 4 * 4)
        checkTree(b, child, end, depth + 1);
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using namespace samples;
    VersionSpec spec;
    spec.strings = kStrings;
    const Bytes good = versionBlock(spec);
    std::vector<Seed> out{{"whole", good}};
    spec.translation.reset();
    spec.table = L"040C04B0";
    out.push_back({"no-translation", versionBlock(spec)});
    out.push_back({"numbers-only", versionBlock(VersionSpec{})});
    spec.file = spec.product = {0, 0, 0, 0};
    spec.strings = {{L"FileVersion", L"1, 2, 0, 5"}, {L"ProductVersion", L"101.7 (release/branch, build details)"}};
    out.push_back({"texts-only", versionBlock(spec)});
    const auto at = [&](const wchar_t* key) {   // the start of the block with this key
        const auto* p = reinterpret_cast<const u8*>(key);
        return static_cast<size_t>(std::search(good.begin(), good.end(), p, p + wcslen(key) * 2) - good.begin()) - 6;
    };
    const std::pair<const char*, size_t> places[] = {{"root", 0},
                                                     {"texts", at(L"StringFileInfo")},
                                                     {"table", at(L"040904B0")},
                                                     {"a-text", at(L"CompanyName")},
                                                     {"translation", at(L"Translation")}};
    for (const auto& [name, place] : places)
        for (const u32 length : {0u, 1u, 6u, 0xFFFFu}) {
            Bytes odd = good;
            odd[place] = static_cast<u8>(length);
            odd[place + 1] = static_cast<u8>(length >> 8);
            out.push_back({std::string(name) + "-length-" + std::to_string(length), odd});
            odd = good;
            odd[place + 2] = static_cast<u8>(length);
            odd[place + 3] = static_cast<u8>(length >> 8);
            out.push_back({std::string(name) + "-value-" + std::to_string(length), odd});
        }
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Bytes block(data, data + size);
    if (version::repairBlock(block)) {
        require(block.size() > size, "nothing behind the block to end in");
        checkTree(block, 0, size, 0);
        Bytes again(block.begin(), block.begin() + static_cast<ptrdiff_t>(size));
        require(version::repairBlock(again) && again == block, "a block that was repaired needs it again");
    }
    if (!haveDll(L"version.dll")) return 0;
    block.assign(data, data + size);
    VersionInfo v;
    if (!version::readBlock(block, v)) return 0;
    for (const std::wstring* text : {&v.description, &v.company, &v.productName, &v.originalName, &v.copyright})
        require(text->size() * sizeof(wchar_t) <= size, "a text longer than the whole block");
    return 0;
}
