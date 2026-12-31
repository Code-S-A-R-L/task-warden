#include "hooks/test_only.h"

#include "hooks/core_sandbox.h"

#include "core/bootcapture_sessions.h"
#include "core/machine.h"
#include "core/seams.h"
#include "core/tracefile.h"
#include "hooks/program_names.h"

namespace tw::hooks {

namespace {

// Trace sessions that record nothing: they are only remembered as running, by this process.
class RememberedSessions final : public BootSessions {
public:
    explicit RememberedSessions(const std::wstring& folder) : folder_(folder) {}

    std::wstring refusal() const override { return {}; }
    std::wstring folder() const override { return folder_; }
    std::wstring start(const TraceFileSession& s) override {
        const std::lock_guard lk(mu_);
        CreateDirectoryW(folder_.c_str(), nullptr);
        running_.insert(s.name);
        return {};
    }
    u32 stop(const std::wstring& name) override {
        const std::lock_guard lk(mu_);
        return running_.erase(name) ? ERROR_SUCCESS : ERROR_WMI_INSTANCE_NOT_FOUND;
    }
    std::optional<bool> running(const std::wstring& name) override {
        const std::lock_guard lk(mu_);
        return running_.count(name) != 0;
    }

private:
    const std::wstring folder_;
    std::mutex mu_;
    std::unordered_set<std::wstring> running_;
};

// The name of its key, and of its folder in the Task Scheduler. The first part is for people, and for the
// test scripts, which find the key by it; the digits (FNV-1a, 32 bits, over the characters of the full
// path in lower case) keep two folders of one name apart.
std::wstring nameOfSandbox(const std::wstring& folder) {
    std::wstring path = fullPath(folder);
    while (!path.empty() && path.back() == L'\\')
        path.pop_back();
    u32 digits = 2166136261u;
    for (const wchar_t ch : toLower(path))
        digits = (digits ^ ch) * 16777619u;
    std::wstring name = baseName(path);
    for (wchar_t& ch : name)
        if (!iswalnum(ch) && ch != L'-' && ch != L'_' && ch != L'.') ch = L'_';
    return name + format(L".%08x", digits);
}

class Sandbox final : public Machine {
public:
    explicit Sandbox(const std::wstring& folder)
        : folder_(folder), name_(nameOfSandbox(folder)),
          sessions_(std::make_unique<RememberedSessions>(folder + L"\\BootTrace")) {}
    const std::wstring& folder() const { return folder_; }

    bool mayChange() const override { return true; }
    std::wstring rightsRefusal() const override { return L"A test copy cannot be restarted as administrator"; }

    RegPath machineKey(std::wstring_view sub) const override { return key(L"\\Machine\\", sub); }
    RegPath userKey(std::wstring_view sub) const override { return key(L"\\User\\", sub); }

    const wchar_t* guiProgram() const override { return L"" TW_TEST_GUI_EXE; }
    const wchar_t* cliProgram() const override { return L"" TW_TEST_CLI_EXE; }
    std::wstring programFiles() const override { return folder_ + L"\\Program Files"; }
    std::wstring startMenu() const override { return folder_ + L"\\Start Menu"; }

    bool historiesApart() const override { return false; }
    std::wstring sharedData() const override { return {}; }

    bool ownUserOnly() const override { return true; }
    std::optional<std::wstring> startupFolder(bool everybody) const override {
        return folder_ + (everybody ? L"\\Startup\\Machine" : L"\\Startup\\User");
    }
    std::wstring taskFolder() const override { return L"\\" + root() + L"\\" + name_; }

    BootSessions* bootSessions() const override { return sessions_.get(); }

private:
    static std::wstring root() { return std::wstring(product::kId) + L"Test"; }
    RegPath key(const wchar_t* part, std::wstring_view sub) const {
        return {HKEY_CURRENT_USER, L"Software\\" + root() + L"\\" + name_ + part + std::wstring(sub), 0};
    }

    const std::wstring folder_, name_;
    const std::unique_ptr<RememberedSessions> sessions_;
};

// This computer, looked at and left as it is.
class Untouched final : public Machine {
public:
    std::wstring refusal() const override {
        return L"This is a program for tests: it changes nothing on this computer outside a sandbox "
               L"(--sandbox <folder>).";
    }
    std::wstring rightsRefusal() const override { return refusal(); }
    const wchar_t* guiProgram() const override { return L"" TW_TEST_GUI_EXE; }
    const wchar_t* cliProgram() const override { return L"" TW_TEST_CLI_EXE; }
};

// (Made once and never destroyed, like whatever a program goes by to its very end.)
const Sandbox* g_sandbox = nullptr;

void work(const Machine* machine) {
    // Going on without it would do to the real machine what was meant for the sandbox.
    if (!seam::machine.set(machine))
        endOnMisuse("another machine was chosen twice, or after something had asked for this one");
}

}   // namespace

void enterSandbox(const std::wstring& folder) {
    const Sandbox* const made = new Sandbox(folder);
    work(made);
    g_sandbox = made;
}
bool sandboxed() {
    return g_sandbox != nullptr;
}
const std::wstring& sandboxFolder() {
    static const std::wstring none;
    return g_sandbox ? g_sandbox->folder() : none;
}

void changeNothing() {
    work(new Untouched);
}

void setAppDataRoot(const std::wstring& root) {
    if (!seam::appDataRoot.set(root)) endOnMisuse("setAppDataRoot() was called twice, or after appDataDir()");
    createFolders(root);   // (a sandbox starts out empty)
}

}   // namespace tw::hooks
