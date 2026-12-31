// What the user has chosen, and has it back the next time: as the pages see it. The program keeps it in
// a file (app/settings.h). For the window's thread.
#pragma once

#include <string>

#include "views/settings_keys.h"

namespace app {

class SettingsStore {
public:
    virtual ~SettingsStore() = default;

    // The settings the program knows. A number outside what the key allows comes back as the nearest one
    // allowed; what is not a number, as the default.
    virtual int get(const NumberKey& key) const = 0;
    virtual bool get(const FlagKey& key) const = 0;
    virtual std::wstring get(const TextKey& key) const = 0;
    virtual void set(const NumberKey& key, int value) = 0;
    virtual void set(const FlagKey& key, bool value) = 0;
    virtual void set(const TextKey& key, const std::wstring& value) = 0;

    // The same by name, for names put together at run time.
    virtual std::wstring str(const std::wstring& key, const std::wstring& def = L"") const = 0;
    virtual void set(const std::wstring& key, const std::wstring& value) = 0;
    virtual void remove(const std::wstring& key) = 0;
};

}   // namespace app
