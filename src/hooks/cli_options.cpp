// The table of the options that only tw-test takes. The build reads their names out of it - the word in
// quotes behind every brace that opens a row - and looks for each of them in the tw.exe that is handed
// out, where it must not be (res/test_switches.cmake). So no other line in this file begins that way.
#include "hooks/test_only.h"

#include "hooks/cli_options.h"

#include "cli/cli.h"
#include "hooks/core_sandbox.h"

namespace tw::cli {

namespace {

const Option kTestOptions[] = {
    {L"sandbox", nullptr, Takes::Text, L"folder",
     L"for tests: that folder stands in for the settings, the registry and Program\n"
     L"Files (refused with administrator rights)",
     false, true},
    {L"no-optional-dlls", nullptr, Takes::Nothing, L"",
     L"for tests: as after a crash, no library of Windows is used that the program\ncan do without", false, true},
    {L"dll-report", nullptr, Takes::Text, L"file",
     L"for tests: what the program noted about the libraries of Windows it used\ngoes into that file", false, true},
};

class TestOptions final : public MoreOptions {
public:
    std::vector<Option> options() const override { return {std::begin(kTestOptions), std::end(kTestOptions)}; }

    std::wstring begin(const Args& a) override {
        if (a.has(L"no-optional-dlls")) setEssentialsOnly(true);
        report_ = a.get(L"dll-report");
        if (!a.has(L"sandbox")) {
            hooks::changeNothing();
            return {};
        }
        // Dropping the option and carrying on would do for real what was meant for the sandbox.
        if (isElevated()) {
            return L"--sandbox is a test option, and a copy that runs with administrator rights does not take test "
                   L"options. Nothing was done.";
        }
        const std::wstring folder = a.get(L"sandbox");
        const bool onDrive = folder.size() > 3 && folder[1] == L':' && folder[2] == L'\\';
        const bool absolute = onDrive || (folder.size() > 3 && folder.starts_with(L"\\\\"));
        if (!absolute) return L"--sandbox needs the full path of a folder, not '" + folder + L"'";
        hooks::enterSandbox(folder);
        hooks::setAppDataRoot(folder + L"\\AppData");
        return {};
    }

    // What was written down while the command ran (see note() in core/common_dllpolicy.cpp), a line each:
    // "used without asking: x.dll" is a call into a library nobody had asked haveDll() about.
    void end() override {
        if (report_.empty()) return;
        std::string text = "dll report\r\n";
        for (const auto& [name, at] : startupMarks())
            text += narrow(name) + "\r\n";
        const HANDLE file =
            CreateFileW(report_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr);
        CloseHandle(file);
    }

private:
    std::wstring report_;
};

// (Before main: nothing in tw reads its command line earlier.)
constinit TestOptions g_options;
const bool g_added = [] {
    moreOptions = &g_options;
    return true;
}();

}   // namespace

std::vector<std::wstring> testOptionNames() {
    std::vector<std::wstring> names;
    for (const Option& o : kTestOptions)
        names.emplace_back(o.name);
    return names;
}

}   // namespace tw::cli
