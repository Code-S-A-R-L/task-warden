// What the product is called and whose it is. The words themselves are in core/product_names.h,
// which the resource scripts use as well; to build a longer constant out of one (a registry path, a
// file name), put its macro from there between the literals.
#pragma once

#include "core/product_names.h"

namespace tw::product {

// as people read it: titles, folders, the entry under Apps
inline constexpr wchar_t kName[] = L"" TW_PRODUCT_NAME;
// where a name must be one word: kernel objects, registry keys, window classes
inline constexpr wchar_t kId[] = L"" TW_PRODUCT_ID;
inline constexpr wchar_t kGuiExe[] = L"" TW_PRODUCT_GUI_EXE;
inline constexpr wchar_t kCliExe[] = L"" TW_PRODUCT_CLI_EXE;
inline constexpr wchar_t kPublisher[] = L"" TW_PRODUCT_PUBLISHER;
inline constexpr wchar_t kCopyright[] = L"" TW_PRODUCT_COPYRIGHT;
inline constexpr wchar_t kHomepage[] = L"" TW_PRODUCT_HOMEPAGE;

inline constexpr wchar_t kDescription[] =
    L"A fast, native task manager that brings together the process tree and inspection tools of Process Explorer, the "
    L"performance views of "
    L"Task Manager and Performance Monitor, the per-resource detail of Resource Monitor, and live file, registry and "
    L"network activity tracing.\n\n"
    L"It is built to work when the rest of Windows does not. It needs only ntdll and kernel32 to start, comes to the "
    L"front over a hung "
    L"full-screen program, and keeps running when system libraries are damaged, when handles or memory run out, or "
    L"after it crashes. When no "
    L"window can be made at all, it falls back to a text console that can still end programs.";

// The licence, and the additional term under section 7(b) of the GPL: a modified version must keep
// the attribution line below in its About box and in the legal notices it displays. The line is
// written out in full, not put together from the names above: it names this program also in a
// version that calls itself something else.
inline constexpr wchar_t kLicence[] =
    L"Licensed under the GNU General Public License v3.0, with an additional term under section 7(b).";
inline constexpr wchar_t kAttribution[] = L"Based on Task Warden, https://github.com/Code-S-A-R-L/task-warden";

// The name the program had before. An installation and settings under that name are carried over
// (see core/install_former.cpp and core/common_paths.cpp) and then not referred to again.
inline constexpr wchar_t kFormerName[] = L"AppManager";
inline constexpr wchar_t kFormerGuiExe[] = L"appmanager.exe";
inline constexpr wchar_t kFormerCliExe[] = L"am.exe";

}   // namespace tw::product
