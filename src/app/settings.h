// Persistent settings: %APPDATA%\Task Warden\settings.ini, one "key=value" per line.
//
// The values live in memory and belong to the window's thread. Writing them down is done by a
// thread of its own, because a disk can take as long as it likes: save() hands over what has
// changed and returns at once. Only at the end of the program is it waited for (flush).
//
// Several copies of the program may be running (with and without administrator rights, or while one
// takes over from another). Each writes only what was changed in it: the file is read again, the
// changes are put in, and it is replaced as a whole.
#pragma once

#include <optional>

#include "app/lane.h"
#include "app/settings_text.h"
#include "core/common.h"
#include "views/settings_store.h"

namespace app {

class Settings final : public SettingsStore {
public:
    Settings();   // (the thread that makes it is the one that may use it)
    ~Settings() override;
    Settings(const Settings&) = delete;
    Settings& operator=(const Settings&) = delete;

    enum class Loaded : tw::u8 {
        Nothing,   // there is no file yet: every setting has its default
        Yes,
        Unreadable,   // there is one, but it could not be read: defaults for this run, and the file is left alone
    };
    Loaded load();
    // Why the last load() said Unreadable, for a person to read.
    const std::wstring& loadProblem() const { return loadProblem_; }
    // Puts the settings file aside as "settings.ini.bak", so that every setting has its default
    // again. An error message, or nothing.
    std::wstring setAside();
    static const wchar_t* backupName() { return L"settings.ini.bak"; }

    // Hands what has changed to the writing thread. Does nothing when nothing has, or when read-only.
    void save();
    // save(), and then waits (up to waitMs) until everything is in the file. False: it is not.
    bool flush(tw::u32 waitMs);
    void setReadOnly(bool ro) { readOnly_ = ro; }   // test/screenshot runs never touch the user's file
    bool dirty() const;                             // something waits for a save()
    // Told once when the settings cannot be written, until they can be again. Runs on the writing thread.
    void setProblemHandler(std::function<void(const std::wstring&)> handler);

    // The settings the program knows (see views/settings_store.h).
    int get(const NumberKey& key) const override { return num(key.name, key.def, key.min, key.max); }
    bool get(const FlagKey& key) const override { return flag(key.name, key.def); }
    std::wstring get(const TextKey& key) const override { return str(key.name, key.def); }
    // A setting that is not in the file and is given its default stays out of it.
    void set(const NumberKey& key, int value) override;
    void set(const FlagKey& key, bool value) override;
    void set(const TextKey& key, const std::wstring& value) override;

    // The same by name, for names put together at run time.
    std::wstring str(const std::wstring& key, const std::wstring& def = L"") const override;
    int num(const std::wstring& key, int def) const;
    int num(const std::wstring& key, int def, int min, int max) const;
    bool flag(const std::wstring& key, bool def) const { return num(key, def ? 1 : 0) != 0; }
    // (a value is one line: line breaks become spaces)
    void set(const std::wstring& key, const std::wstring& value) override;
    void set(const std::wstring& key, int value);
    void remove(const std::wstring& key) override;
    std::wstring path() const;   // where the settings file lives

    using Values = SettingValues;
    using Changes = std::map<std::wstring, std::optional<std::wstring>>;   // no value: the setting is removed

private:
    bool handOver();
    void checkThread() const;

    Values values_;
    Changes changed_;   // since the last save()
    bool readOnly_ = false;
    std::wstring loadProblem_;
    DWORD thread_ = 0;   // the one thread that may use the values
    struct Writer;
    std::shared_ptr<Writer> writer_;   // shared with the job that writes
    Lane lane_{L"" TW_PRODUCT_NAME L" settings writer"};
};

}   // namespace app
