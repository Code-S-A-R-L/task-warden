// Installing, updating and the settings that are registered with Windows, as far as the window has to
// do with them (the work itself is in core/install.h and core/bootcapture.h); and handing over to
// another copy of the program.
#include "app/mainwindow_setup.h"

#include "app/mainwindow.h"
#include "app/rescue.h"
#include "core/bootcapture.h"
#include "core/buildinfo.h"
#include "core/process_launch.h"
#include "ui/controls.h"

namespace app {

using namespace tw;
using ui::showConfirm;
using ui::showMessage;

// ================================================================ looking
InstallView InstallView::read() {
    InstallView v;
    v.folder = installDir();
    v.copy = installedCopy();
    v.runningInstalled = runningInstalledCopy();
    v.key = currentTaskManager();
    v.autoStart = isAutoStartEnabled();
    return v;
}

InstallWatch::FileStamp InstallWatch::FileStamp::of(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    FileStamp s;
    s.exists = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) != 0;
    if (s.exists) {
        s.written = fileTimeToU64(fad.ftLastWriteTime);
        s.size = u64(fad.nFileSizeHigh) << 32 | fad.nFileSizeLow;
    }
    return s;
}

void InstallWatch::look() {
    constexpr int kSlot = 1;   // one look is as good as several
    lane_.postLatest(kSlot, [this, alive = std::weak_ptr<bool>(alive_), own = ownFile_] {
        InstallView view = InstallView::read();
        const std::wstring exe = exePath();
        const FileStamp now = FileStamp::of(exe);
        bool other = false;
        std::optional<BuildId> build;
        if (!own->has_value()) *own = now;
        // (gone, for a moment, while an installer exchanges it: not yet another one)
        else if (now.exists && now != **own) {
            other = true;
            if (BuildId id; buildOfFile(exe, id)) build = std::move(id);
        }
        ui::Window::postMain([this, alive, view = std::move(view), other, build = std::move(build)]() mutable {
            const auto live = alive.lock();
            if (!live || !*live) return;
            view_ = std::move(view);
            const bool found = other && !replaced_;
            if (found) {
                replaced_ = true;
                replacedBy_ = std::move(build);
            }
            looked_(found);
        });
    });
}

std::wstring describeTaskManagerKey(const InstallView& v) {
    switch (v.key.role) {
        case TaskManagerRole::Windows: return L"Ctrl+Shift+Esc opens Windows Task Manager";
        case TaskManagerRole::Installed:
            return v.runningInstalled ? L"Ctrl+Shift+Esc opens this copy"
                                      : L"Ctrl+Shift+Esc opens the installed copy of Task Warden";
        case TaskManagerRole::OtherCopy: return L"Ctrl+Shift+Esc opens Task Warden, " + v.key.program;
        case TaskManagerRole::MissingCopy:
            return L"Ctrl+Shift+Esc is set to a copy that no longer exists (" + v.key.program + L")";
        case TaskManagerRole::OtherProgram: break;
    }
    return L"Ctrl+Shift+Esc opens another program, " + v.key.program;
}

std::wstring describeThisCopy(const InstallView* v, bool replaced, const std::optional<BuildId>& replacedBy) {
    std::wstring text = L"This copy: " + buildText();
    if (*buildTime()) text += format(L", built %s", buildTime());
    // What it takes to make the same program again: the sources, the configuration and the tools.
    if (*buildSources())
        text += format(L"\nMade from sources %s (%s) with %s", buildSources(), buildConfiguration(), buildTools());
    else
        text += format(L"\nNot made by build.ps1 (%s): its sources and tools are not recorded.", buildConfiguration());
    text += L"\nRunning from: " + exePath();
    if (!v) return text + L"\nLooking for an installed copy\u2026";
    if (v->runningInstalled) {
        const std::wstring which = replacedBy ? buildComparedToThis(*replacedBy) : L"another build";
        text += replaced ? L"\nInstalled since this copy started: " + which + L". Restart Task Warden to use it."
                         : L"\nThis is the installed copy.";
    } else if (!v->copy.present) {
        text += L"\nNot installed on this computer (Settings > Install).";
    } else if (!v->copy.readable) {
        text += L"\nInstalled copy: which build it is could not be read.";
    } else {
        text += L"\nInstalled copy: " + buildComparedToThis(v->copy.id) + L".";
    }
    text += L"\n" + describeTaskManagerKey(*v);
    return text + (v->opensNothing() ? L": turn the setting on again to repair it." : L".");
}

// ================================================================ changing
// Changes something that is registered with Windows, on a thread of its own (see shellAction):
// Windows may put its administrator question on screen and keep the caller waiting for the answer.
// One such change at a time: a second one would put a second question on top of the first.
void MainWindow::runSetupStep(std::function<std::wstring()> step, std::function<void(const InstallView&)> done,
                              std::function<void()> always) {
    if (setupStepRunning_) {
        toast(L"The previous change is not finished: Windows may be asking for administrator rights", true);
        return;
    }
    setupStepRunning_ = true;
    const auto after = std::make_shared<std::optional<InstallView>>();   // how things stand once the step is through
    const std::weak_ptr<bool> alive = alive_;
    const auto here = [alive] {
        const auto live = alive.lock();
        return live && *live;
    };
    shellAction(
        [step = std::move(step), after] {
            std::wstring error = step();
            *after = InstallView::read();
            return error;
        },
        [here, done = std::move(done), after] {
            if (here() && done) done(**after);
        },
        [this, here, always = std::move(always), after] {
            if (!here()) return;
            setupStepRunning_ = false;
            if (*after) installWatch_.take(std::move(**after));
            if (always) always();
            invalidate();
        });
}

void MainWindow::installThisCopy() {
    runSetupStep(
        [] {
            std::vector<std::wstring> log;
            return installFromHere(TaskMgrChoice::Keep, log);
        },
        // What the key does now is what matters most to whoever asked: installing may have changed it.
        [this](const InstallView& after) {
            toast(format(L"%s is installed in %s  \u2022  ", buildText().c_str(), after.folder.c_str()) +
                  describeTaskManagerKey(after));
        });
}

void MainWindow::setTaskManagerReplacement(bool replace) {
    runSetupStep(
        [replace] {
            std::vector<std::wstring> log;
            return setTaskManagerFromHere(replace, log);
        },
        // (Switched off, the key goes back to what had it before, which need not be Windows' own.)
        [this](const InstallView& after) { toast(describeTaskManagerKey(after)); });
}

void MainWindow::setStartAtSignIn(bool on) {
    runSetupStep(
        [on] {
            const std::wstring error = setAutoStart(on);
            return error.empty() ? error : L"Could not change the sign-in setting: " + error;
        },
        [this, on](const InstallView&) {
            if (on && !app_.opt.showTrayIcon) {   // it starts hidden, so it needs its icon
                app_.opt.showTrayIcon = true;
                optionsChanged();
            }
            toast(on ? L"Task Warden will start when you sign in"
                     : L"Task Warden will no longer start when you sign in");
        });
}

void MainWindow::lookUpBootCapture(std::function<void()> then) {
    app_.work.run(
        alive_, [] { return bootCaptureState().on; },
        [this, then](const bool* on) {
            if (on)
                bootCapture_ = *on;
            else
                toast(kNoMeans, true);
            if (then) then();
        });
}

void MainWindow::toggleBootCapture(std::function<void()> changed) {
    if (!bootCapture_) {   // not looked up yet: which question to ask depends on it
        lookUpBootCapture([this, changed = std::move(changed)] {
            if (bootCapture_)
                toggleBootCapture(changed);
            else if (changed)
                changed();   // (it cannot be told, and the user has been told why)
        });
        return;
    }
    const bool turnOn = !*bootCapture_;
    const std::wstring text =
        turnOn
            ? format(L"Windows records every process start and end from boot, also while Task Warden is not running. "
                     L"Task Warden reads the recording into the history when it runs as administrator.\n\n"
                     L"\u2022  At most %u MB of disk; the oldest events are overwritten.\n"
                     L"\u2022  Each start of Windows replaces the last recording.\n"
                     L"\u2022  Turning it on or off, and reading the recording, needs administrator rights.\n"
                     L"\u2022  Adds two entries under HKLM\\SYSTEM\\CurrentControlSet\\Control\\WMI\\Autologger; "
                     L"turning it off removes them and the files.",
                     bootCaptureMaxMb())
            : std::wstring(L"The trace sessions, their registry entries and their files are removed. What has been "
                           L"read into the history stays.");
    showConfirm(*this, turnOn ? L"Capture from boot?" : L"Stop capturing from boot?", text,
                turnOn ? L"Turn on" : L"Turn off", false, [this, turnOn, changed = std::move(changed)] {
                    runSetupStep(
                        [turnOn] {
                            std::vector<std::wstring> log;
                            return setBootCaptureFromHere(turnOn, log);
                        },
                        [this, turnOn](const InstallView&) {
                            toast(turnOn ? L"Capture from boot is on" : L"Capture from boot is off");
                        },
                        [this, changed] { lookUpBootCapture(changed); });
                });
}

// ================================================================ handing over to another copy
// What a successor gets of the command line this copy was started with (see Args::relaunchArgs), and
// which process it has to wait for before it becomes the one Ctrl+Shift+Esc finds.
std::wstring MainWindow::successorArguments() const {
    std::wstring args = app_.relaunchArgs;
    if (!args.empty()) args += L' ';
    return args + format(L"--after %u", GetCurrentProcessId());
}

void MainWindow::restartElevated() {
    if (app_.run.rescueChild) {
        toast(L"Not available on the rescue screen", true);
        return;
    }
    if (const std::wstring no = thisMachine().rightsRefusal(); !no.empty()) {
        toast(no, true);
        return;
    }
    saveAll();
    // The elevated copy waits for this one to go and takes its place: with the same arguments, and
    // as the copy that Ctrl+Shift+Esc finds.
    runSetupStep([args = successorArguments()] { return launch::restartAsAdministrator(args).text; },
                 [this](const InstallView&) { exitApp(); });   // (whatever the close button is set to do)
}

void MainWindow::restartIntoNewBuild() {
    // The file at our path is not the one this copy was started from. Without administrator rights it
    // gets no more than whoever put it there already has. With them it would be handed those rights
    // unseen, so then only a file in the installation folder, which takes those rights to change.
    const InstallView* view = installWatch_.view();
    if (app_.run.elevated && !(view && view->runningInstalled)) {
        showMessage(*this, L"Please restart Task Warden yourself",
                    L"This copy runs as administrator, and its file was replaced outside the installation folder. "
                    L"Close Task Warden and start it again.");
        return;
    }
    saveAll();
    app_.work.run(
        alive_,
        [args = successorArguments()]() -> std::wstring {
            const std::wstring exe = exePath();
            std::wstring command = L"\"" + exe + L"\" " + args;
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_DEFAULT_ERROR_MODE,
                                nullptr, nullptr, &si, &pi))
                return errorMessage(GetLastError());
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return {};
        },
        [this](const std::wstring* error) {
            if (error && error->empty())
                exitApp();
            else
                toast(L"Could not start the new build: " + (error ? *error : std::wstring(kNoMeans)), true);
        });
}

}   // namespace app
