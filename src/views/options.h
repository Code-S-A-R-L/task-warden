// The choices that concern more than one part of the program: the Settings menu sets them, the pages and
// the window go by them. (What concerns one page alone, that page keeps itself: see SettingsStore.)
#pragma once

#include <optional>

#include "ui/widget_theme.h"

namespace app {

class SettingsStore;

struct Options {
    int refreshMs = 1000;   // 0: paused; otherwise never less than kFastestMs
    ui::ThemeMode themeMode = ui::ThemeMode::System;
    int zoomPercent = 100;   // everything in the window that much larger or smaller (see ui::Window::setZoom)
    bool alwaysOnTop = false;
    bool compactRows = false;
    bool smoothScrolling = true;       // lists glide to their new position; off: they jump (several times cheaper)
    bool confirmEndTask = true;        // only for trees / critical processes / multi-selection
    int highlightSecs = 4;             // new / exited process highlight duration (0 = off)
    bool showPseudoProcesses = true;   // Idle / Interrupts rows
    bool verifySignatures = false;
    bool minimizeToTray = false;
    // the close button hides the window in the notification area instead of exiting
    bool closeToTray = false;
    bool historyOnDisk = true;   // process history is kept in files (off: only while the program runs)
    int historyDays = 7;         // how long those files are kept
    bool resolveAddresses = true;
    bool showTrayIcon = true;

    // From the command line, for this run: it goes before the setting and is not stored.
    std::optional<bool> smoothScrollingThisRun;

    // Faster than this the window would do little else than take in samples - not even let the
    // speed be set back.
    static constexpr int kFastestMs = 250;

    void load(const SettingsStore& from);
    void store(SettingsStore& to) const;
    // Hands the toolkit the options it keeps for itself. After load(), and whenever one has changed.
    void applyToToolkit() const;
    float rowHeight() const { return compactRows ? 22.f : 26.f; }
};

}   // namespace app
