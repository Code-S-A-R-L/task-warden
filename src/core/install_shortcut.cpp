#include "core/install_shortcut.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include "core/machine_com.h"

namespace tw {

using Microsoft::WRL::ComPtr;

namespace {

// A shell link and the part of it that reads and writes files. False when the shell has none to give.
bool newLink(ComPtr<IShellLinkW>& link, ComPtr<IPersistFile>& file) {
    return SUCCEEDED(
               CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) &&
           SUCCEEDED(link.As(&file));
}

}   // namespace

bool writeShortcut(const std::wstring& file, const std::wstring& target, const std::wstring& description) {
    if (!haveDll(L"shell32.dll")) return false;
    const ShellApartment com;   // (declared first: the links below are let go before COM is)
    if (!com.ready()) return false;
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    if (!newLink(link, persist)) return false;
    if (FAILED(link->SetPath(target.c_str())) || FAILED(link->SetWorkingDirectory(dirName(target).c_str())))
        return false;
    link->SetDescription(description.c_str());   // (a tooltip: a shortcut without it is a shortcut)
    return SUCCEEDED(persist->Save(file.c_str(), TRUE));
}

std::wstring shortcutTarget(const std::wstring& file) {
    if (!haveDll(L"shell32.dll")) return {};
    const ShellApartment com;
    if (!com.ready()) return {};
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    wchar_t path[MAX_PATH] = L"";
    if (!newLink(link, persist) || FAILED(persist->Load(file.c_str(), STGM_READ)) ||
        link->GetPath(path, _countof(path), nullptr, SLGP_RAWPATH) != S_OK)
        return {};
    return path;
}

}   // namespace tw
