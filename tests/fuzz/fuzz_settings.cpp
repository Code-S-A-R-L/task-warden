// app/settings_text: the text of settings.ini, which any program of the user can write to. An input is
// such a file.
#include "fuzz.h"

#include "app/settings_text.h"

using namespace fuzz;

std::vector<Seed> fuzz::seeds() {
    using samples::bytesOf;
    const std::string plain = "# Task Warden settings\r\npage=Events\r\ntheme = 1\r\nquoted=\" two words "
                              "\"\r\nempty=\r\ntext=h\xC3\xA9llo\r\n";
    std::vector<Seed> out{
        {"plain", bytesOf(plain)}, {"utf-8-marked", bytesOf("\xEF\xBB\xBF" + plain)}, {"nothing", {}}};
    Bytes wide{0xFF, 0xFE};
    samples::putWide(wide, widen(plain), false);
    out.push_back({"utf-16", wide});
    out.push_back({"utf-16-big", Bytes{0xFE, 0xFF, 0, 'a', 0, '=', 0, 'b'}});
    out.push_back({"utf-16-halves", Bytes{0xFF, 0xFE, 0, 0xD8, '=', 0, 'a', 0, '\n', 0, 1, 0xD8, '=', 0, 'b', 0}});
    out.push_back({"no-line-end", bytesOf("page=Events")});
    out.push_back({"odd-lines", bytesOf("=\n==\n =x\nx\n#\n\"=\"\na=\"\nb=\"\"\nc=\"\"\"\n\t\n\r\r\n")});
    out.push_back({"control-characters", bytesOf(std::string("key=a\0b\x1B[2J\x7F\n", 13))});
    out.push_back({"long-key", bytesOf(std::string(2000, 'k') + "=1\n")});
    out.push_back({"not-utf-8", bytesOf("key=\xFF\xC3\x28\xED\xA0\x80\n")});
    std::string many;
    for (int i = 0; i < 300; ++i)
        many += "key" + std::to_string(i) + "=" + std::to_string(i) + "\n";
    out.push_back({"many", bytesOf(many)});
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    app::SettingValues values;
    if (!app::parseSettings(std::string_view(reinterpret_cast<const char*>(data), size), values)) return 0;
    for (const auto& [key, value] : values) {
        require(!key.empty() && key.size() + value.size() <= size, "a setting that is longer than the file");
        require(value.find_first_of(L"\r\n") == std::wstring::npos, "a value of more than one line");
    }
    // What is written is read back as the same - for text that UTF-8 can hold. UTF-16 can have half a
    // character, which is written as the sign for that, and two names can become one that way. So the
    // comparison is made with what has been written once.
    app::SettingValues written, again;
    require(app::parseSettings(app::settingsText(values), written), "settings that were written cannot be read");
    require(written.size() <= values.size() && written.empty() == values.empty(),
            "settings came or went on the way through the file");
    require(app::parseSettings(app::settingsText(written), again) && again == written,
            "settings are not read back as they were written");
    return 0;
}
