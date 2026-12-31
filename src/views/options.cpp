#include "views/options.h"

#include "ui/table.h"
#include "views/settings_store.h"

namespace app {

namespace {
// Which option is kept under which setting. Loading and storing both go through this list, so an
// option that is in it is in both. (The theme, the one that is neither a number nor a flag, has its
// two lines there.)
struct NumberOption {
    const NumberKey& key;
    int Options::* option;
};
struct FlagOption {
    const FlagKey& key;
    bool Options::* option;
};
const NumberOption kNumbers[] = {
    {setting::refreshMs, &Options::refreshMs},
    {setting::highlightSecs, &Options::highlightSecs},
    {setting::historyDays, &Options::historyDays},
    {setting::zoom, &Options::zoomPercent},
};
const FlagOption kFlags[] = {
    {setting::alwaysOnTop, &Options::alwaysOnTop},
    {setting::compactRows, &Options::compactRows},
    {setting::smoothScrolling, &Options::smoothScrolling},
    {setting::confirmEndTask, &Options::confirmEndTask},
    {setting::showPseudoProcesses, &Options::showPseudoProcesses},
    {setting::verifySignatures, &Options::verifySignatures},
    {setting::minimizeToTray, &Options::minimizeToTray},
    {setting::closeToTray, &Options::closeToTray},
    {setting::historyOnDisk, &Options::historyOnDisk},
    {setting::resolveAddresses, &Options::resolveAddresses},
    {setting::showTrayIcon, &Options::showTrayIcon},
};
}   // namespace

void Options::load(const SettingsStore& from) {
    for (const NumberOption& o : kNumbers)
        this->*o.option = from.get(o.key);
    for (const FlagOption& o : kFlags)
        this->*o.option = from.get(o.key);
    themeMode = (ui::ThemeMode)from.get(setting::theme);   // (the key lets nothing through that is not one)
    if (refreshMs > 0) refreshMs = std::max(refreshMs, kFastestMs);
}

void Options::store(SettingsStore& to) const {
    for (const NumberOption& o : kNumbers)
        to.set(o.key, this->*o.option);
    for (const FlagOption& o : kFlags)
        to.set(o.key, this->*o.option);
    to.set(setting::theme, (int)themeMode);
}

void Options::applyToToolkit() const {
    ui::Table::smoothScrolling = smoothScrollingThisRun.value_or(smoothScrolling);
}

}   // namespace app
