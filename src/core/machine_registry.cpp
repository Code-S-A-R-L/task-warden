#include "core/machine_registry.h"

namespace tw::reg {

namespace {

LONG writeValue(const RegPath& k, const wchar_t* value, DWORD type, const void* data, DWORD bytes) {
    OpenKey key;
    const LONG rc =
        RegCreateKeyExW(k.root, k.path.c_str(), 0, nullptr, 0, KEY_SET_VALUE | k.view, nullptr, key.put(), nullptr);
    if (rc != ERROR_SUCCESS) return rc;
    return RegSetValueExW(key.get(), value, 0, type, static_cast<const BYTE*>(data), bytes);
}

// A value's type and bytes, whatever they are.
LONG readValue(const RegPath& k, const wchar_t* value, DWORD& type, std::vector<BYTE>& data) {
    OpenKey key;
    LONG rc = RegOpenKeyExW(k.root, k.path.c_str(), 0, KEY_QUERY_VALUE | k.view, key.put());
    if (rc != ERROR_SUCCESS) return rc;
    data.resize(512);
    for (;;) {
        DWORD bytes = (DWORD)data.size();
        rc = RegQueryValueExW(key.get(), value, nullptr, &type, data.data(), &bytes);
        if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) return rc;
        const bool whole = rc == ERROR_SUCCESS;
        data.resize(bytes);   // (what it holds, or, when it did not fit, what it takes)
        if (whole) return ERROR_SUCCESS;
    }
}

bool isMissing(LONG rc) {
    return rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND;
}

}   // namespace

const std::wstring& productKeyPath() {
    static const std::wstring path = std::wstring(L"SOFTWARE\\") + product::kName;
    return path;
}

OpenKey openKey(HKEY parent, const wchar_t* sub, REGSAM access) {
    OpenKey key;
    HKEY opened = nullptr;
    if (parent && RegOpenKeyExW(parent, sub, 0, access, &opened) == ERROR_SUCCESS) key.reset(opened);
    return key;
}
OpenKey openKey(const RegPath& k, REGSAM access) {
    return openKey(k.root, k.path.c_str(), access | k.view);
}

std::vector<std::wstring> subKeysOf(HKEY key) {
    std::vector<std::wstring> names;
    wchar_t name[256];   // a key's name has at most 255 characters
    for (DWORD index = 0;; ++index) {
        DWORD length = _countof(name);
        const LSTATUS rc = RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_SUCCESS)
            names.emplace_back(name, length);
        else if (rc != ERROR_MORE_DATA)
            return names;   // ERROR_NO_MORE_ITEMS
    }
}

bool keyExists(const RegPath& k) {
    OpenKey key;
    return !isMissing(RegOpenKeyExW(k.root, k.path.c_str(), 0, KEY_QUERY_VALUE | k.view, key.put()));
}

bool readString(const RegPath& k, const wchar_t* value, std::wstring& out) {
    return regReadString(k.root, k.path.c_str(), value, out, k.view);
}
bool readDword(const RegPath& k, const wchar_t* value, DWORD& out) {
    return regReadDword(k.root, k.path.c_str(), value, out, k.view);
}

bool readStringAsWritten(const RegPath& k, const wchar_t* value, std::wstring& out) {
    return regReadStringRaw(k.root, k.path.c_str(), value, out, k.view);
}

LONG writeString(const RegPath& k, const wchar_t* value, const std::wstring& data) {
    return writeValue(k, value, REG_SZ, data.c_str(), (DWORD)((data.size() + 1) * sizeof(wchar_t)));
}
LONG writeDword(const RegPath& k, const wchar_t* value, DWORD data) {
    return writeValue(k, value, REG_DWORD, &data, sizeof(data));
}
LONG writeQword(const RegPath& k, const wchar_t* value, u64 data) {
    return writeValue(k, value, REG_QWORD, &data, sizeof(data));
}
LONG writeBinary(const RegPath& k, const wchar_t* value, const void* data, DWORD bytes) {
    return writeValue(k, value, REG_BINARY, data, bytes);
}

LONG copyValue(const RegPath& from, const wchar_t* value, const RegPath& to, const wchar_t* as) {
    DWORD type = 0;
    std::vector<BYTE> data;
    const LONG rc = readValue(from, value, type, data);
    return rc == ERROR_SUCCESS ? writeValue(to, as, type, data.data(), (DWORD)data.size()) : rc;
}

LONG deleteValue(const RegPath& k, const wchar_t* value) {
    OpenKey key;
    LONG rc = RegOpenKeyExW(k.root, k.path.c_str(), 0, KEY_SET_VALUE | k.view, key.put());
    if (rc == ERROR_SUCCESS) rc = RegDeleteValueW(key.get(), value);
    return isMissing(rc) ? ERROR_SUCCESS : rc;
}

LONG deleteKey(const RegPath& k) {
    const LONG rc = RegDeleteKeyExW(k.root, k.path.c_str(), k.view, 0);
    return isMissing(rc) ? ERROR_SUCCESS : rc;
}

LONG deleteKeyIfEmpty(const RegPath& k) {
    {
        OpenKey key;
        LONG rc = RegOpenKeyExW(k.root, k.path.c_str(), 0, KEY_QUERY_VALUE | k.view, key.put());
        DWORD subkeys = 0, values = 0;
        if (rc == ERROR_SUCCESS)
            rc = RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr,
                                  nullptr, nullptr, nullptr);
        if (rc != ERROR_SUCCESS) return isMissing(rc) ? ERROR_SUCCESS : rc;
        if (subkeys || values) return ERROR_SUCCESS;
    }
    return deleteKey(k);
}

}   // namespace tw::reg
