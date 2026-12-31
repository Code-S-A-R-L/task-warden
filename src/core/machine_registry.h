// The registry, for code that changes it: a key named by root, path and view, and what can be done
// with it. (Reading a single value from a fixed key: regReadString and the like in core/common.h,
// which the reading functions here go through.)
#pragma once

#include "core/common.h"
#include "core/owned.h"

namespace tw {

// A registry key, by name. (For one of the machine's or the user's: machineKey and userKey in
// core/machine.h.)
struct RegPath {
    HKEY root = nullptr;
    std::wstring path;
    REGSAM view = 0;
};

namespace reg {

// An open key, closed when it goes out of scope. False when it could not be opened.
using OpenKey = Owned<HKEY, RegCloseKey>;
// Opens a key that is there already. A null `parent` (one that could not be opened itself) has no keys.
OpenKey openKey(HKEY parent, const wchar_t* sub, REGSAM access);
OpenKey openKey(const RegPath& k, REGSAM access);   // (the view is that of the path)
// the names of the keys below it; `key` needs KEY_ENUMERATE_SUB_KEYS
std::vector<std::wstring> subKeysOf(HKEY key);

// SOFTWARE\Task Warden: what this program keeps for the whole machine is under this path.
const std::wstring& productKeyPath();

bool keyExists(const RegPath& k);   // also when this copy may not open it

// Strings with variables in them (REG_EXPAND_SZ) are returned filled in from the environment...
bool readString(const RegPath& k, const wchar_t* value, std::wstring& out);
// ... or exactly as they are written: for a copy with administrator rights, which must not act on
// an environment that whoever started it had a hand in.
bool readStringAsWritten(const RegPath& k, const wchar_t* value, std::wstring& out);
bool readDword(const RegPath& k, const wchar_t* value, DWORD& out);

// These return a Win32 error code (ERROR_SUCCESS when done). Deleting what is not there succeeds.
LONG writeString(const RegPath& k, const wchar_t* value, const std::wstring& data);
LONG writeDword(const RegPath& k, const wchar_t* value, DWORD data);
LONG writeQword(const RegPath& k, const wchar_t* value, u64 data);
LONG writeBinary(const RegPath& k, const wchar_t* value, const void* data, DWORD bytes);
// type and bytes as they are
LONG copyValue(const RegPath& from, const wchar_t* value, const RegPath& to, const wchar_t* as);
LONG deleteValue(const RegPath& k, const wchar_t* value);
LONG deleteKey(const RegPath& k);   // with the values in it; a key that has subkeys is refused
// only a key with neither values nor subkeys; anything else stays, which is not an error
LONG deleteKeyIfEmpty(const RegPath& k);

}   // namespace reg

}   // namespace tw
