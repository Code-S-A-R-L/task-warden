#include "app/dialogs.h"

#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include "app/application.h"
#include "core/machine_com.h"
#include "ui/canvas_context.h"
#include "ui/controls.h"
#include "ui/widget_window.h"

namespace app {

using namespace tw;
using Microsoft::WRL::ComPtr;

// ================================================================ what is typed
bool hasFolder(const std::wstring& path) {
    const bool drive =
        path.size() >= 3 && iswalpha(path[0]) && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    return drive || path.starts_with(L"\\\\");
}

std::wstring pathTyped(const std::wstring& typed, const std::wstring& folder) {
    if (hasFolder(typed)) return fullPath(typed);
    if (folder.empty() || typed.empty() || typed[0] == L'\\' || typed[0] == L'/' ||
        typed.find(L':') != std::wstring::npos)
        return {};
    return fullPath(folder + L"\\" + typed);
}

// ================================================================ asking
namespace {

// What is asked, passed along from step to step. It stays on the UI thread: `done` belongs to whoever asked.
// (The window is still there at every step: they come from its own message loop.)
struct SaveRequest : SaveAs {
    std::function<void(const std::wstring&)> done;
    ui::Window& window;
    Background& work;   // the disk is looked at there
    // for the plain prompt: where a name without a folder goes; empty: no such folder was found
    std::wstring folder;

    void sayNotNow() const { window.toast(std::wstring(L"The file cannot be saved now: ") + kNoMeans, true); }
};
using Request = std::shared_ptr<SaveRequest>;

// ---------------------------------------------------------------- the system's dialog
struct CoTaskMemDeleter {
    void operator()(wchar_t* p) const { CoTaskMemFree(p); }
};

enum class DialogOutcome {
    Chosen,
    Cancelled,
    Unavailable,   // there is no dialog, or it failed: the question has not been answered
};

// Blocks for as long as the dialog is open: on a thread of its own.
DialogOutcome systemSaveDialog(HWND owner, const SaveAs& r, std::wstring& chosen) {
    if (!haveDll(L"ole32.dll") || !haveDll(L"shell32.dll")) return DialogOutcome::Unavailable;
    const ShellApartment apartment;   // (a file dialog runs in no other kind)
    ComPtr<IFileSaveDialog> dialog;
    if (!apartment.ready() ||
        FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return DialogOutcome::Unavailable;
    const std::wstring label = r.typeLabel + L" (*." + r.extension + L")", pattern = L"*." + r.extension;
    const COMDLG_FILTERSPEC types[] = {{label.c_str(), pattern.c_str()}, {L"All files", L"*.*"}};
    FILEOPENDIALOGOPTIONS options = 0;
    // (Only what has a path: the dialog also shows places that are not in the file system.)
    if (FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT)) ||
        FAILED(dialog->SetFileTypes((UINT)std::size(types), types)) ||
        FAILED(dialog->SetDefaultExtension(r.extension.c_str())) || FAILED(dialog->SetFileName(r.name.c_str())) ||
        FAILED(dialog->SetTitle(r.title.c_str())))
        return DialogOutcome::Unavailable;
    const HRESULT shown = dialog->Show(owner);
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return DialogOutcome::Cancelled;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(shown) || FAILED(dialog->GetResult(&item)) || !item ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path)
        return DialogOutcome::Unavailable;
    const std::unique_ptr<wchar_t, CoTaskMemDeleter> held(path);
    chosen = path;
    return DialogOutcome::Chosen;
}

// ---------------------------------------------------------------- the plain prompt
// Where the user's documents are, wherever that folder has been moved to; their profile when it is
// gone. Read from the registry: this prompt is for when the shell cannot be asked. (Looks at the
// disk: not on the UI thread.)
std::wstring userFolder() {
    std::wstring documents;
    regReadString(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders",
                  L"Personal", documents);
    for (const std::wstring& dir :
         {expandEnv(documents), expandEnv(L"%USERPROFILE%\\Documents"), expandEnv(L"%USERPROFILE%")}) {
        if (!hasFolder(dir)) continue;
        const DWORD attributes = GetFileAttributesW(dir.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) return dir;
    }
    return {};
}

void askForPath(const Request& r, const std::wstring& initial);

// The path has been looked at: unlike the system's dialog, this prompt has to ask about a file that
// exists itself, and has to show where a name without a folder ends up.
void confirmPath(const Request& r, const std::wstring& typed, const std::wstring& path, DWORD attributes) {
    ui::Window& w = r->window;
    const bool exists = attributes != INVALID_FILE_ATTRIBUTES;
    if (exists && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        askForPath(r, typed);
        w.toast(path + L" is a folder: add a file name", true);
    } else if (exists) {
        ui::showConfirm(w, L"Replace the file?",
                        path + L"\n\nThis file exists already. What it contains now will be gone.", L"Replace", true,
                        [r, path] { r->done(path); });
    } else if (!equalsI(typed, path)) {
        ui::showConfirm(w, r->title, L"Save to this file?\n\n" + path, L"Save", false, [r, path] { r->done(path); });
    } else {
        r->done(path);
    }
}

void askForPath(const Request& r, const std::wstring& initial) {
    ui::PromptParams ask;
    ask.title = r->title;
    ask.message = L"Save to this file:";
    ask.initial = initial;
    ask.okText = L"Save";
    ask.onOk = [r](const std::wstring& text, bool) {
        std::wstring typed = text;
        if (typed.size() >= 2 && typed.front() == L'"' && typed.back() == L'"')
            typed = trim(typed.substr(1, typed.size() - 2));   // (a path copied from Explorer)
        if (typed.empty()) return;
        const std::wstring path = pathTyped(typed, r->folder);
        if (path.empty()) {
            // (Once this prompt has closed, which it does when this function has returned.)
            ui::Window::postMain([r, typed] {
                askForPath(r, typed);
                r->window.toast(L"Please type the full path, for example C:\\Files\\" + r->name, true);
            });
            return;
        }
        // Is there something there already? The disk is asked in the background.
        r->work.run([path] { return GetFileAttributesW(path.c_str()); },
                    [r, typed, path](const DWORD* attributes) {
                        if (attributes)
                            confirmPath(r, typed, path, *attributes);
                        else
                            r->sayNotNow();
                    });
    };
    ui::showPrompt(r->window, std::move(ask));
}

}   // namespace

void pickSaveFile(App& app, ui::Window& w, const SaveAs& what, std::function<void(const std::wstring&)> done) {
    const Request r = std::make_shared<SaveRequest>(SaveRequest{what, std::move(done), w, app.work, {}});
    // On the rescue screen the helpers of the system's dialog would start on the other desktop.
    const bool system = !app.graphics.safeGraphics() && app.run.onDesktop();
    struct Answer {
        DialogOutcome outcome = DialogOutcome::Unavailable;
        std::wstring path;     // Chosen
        std::wstring folder;   // Unavailable: see SaveRequest
    };
    // The dialog is made of the shell, of its extensions and of whatever drives and network places
    // there are, any of which may hang: it runs on a thread of its own, while this one goes on
    // taking messages and drawing. The window is its owner, and takes no input while it is open.
    app.asked.run(
        [what, system, owner = w.hwnd()] {
            Answer a;
            if (system) a.outcome = systemSaveDialog(owner, what, a.path);
            if (a.outcome == DialogOutcome::Unavailable) a.folder = userFolder();
            return a;
        },
        [r](const Answer* a) {
            if (!a) {
                r->sayNotNow();
            } else if (a->outcome == DialogOutcome::Chosen) {
                r->done(a->path);
            } else if (a->outcome == DialogOutcome::Unavailable) {
                r->folder = a->folder;
                askForPath(r, r->folder.empty() ? r->name : r->folder + L"\\" + r->name);
            }
        });
}

}   // namespace app
