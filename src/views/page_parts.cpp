#include "views/page_parts.h"

#include "core/process_launch.h"
#include "ui/controls.h"

namespace app {

using namespace tw;
using namespace ui;

void paintToolbarSummary(Canvas& c, const Page& page, float toolbarEnd, const std::wstring& text) {
    constexpr float kGap = 6, kLeastWidth = 80;   // less room than that shows nothing but an ellipsis
    const float x = toolbarEnd + kGap, width = page.bounds.r() - page.reserveRight - x;
    if (!text.empty() && width > kLeastWidth)
        c.text(text, Rect{x, page.bounds.y, width, Page::kToolbarHeight}, c.theme().text2, Font::Body);
}

bool typeToFilter(const PageContext& cx, wchar_t ch) {
    if (ch < 32 || ch == 127) return false;   // control characters: Enter, Backspace, Ctrl+letter
    cx.host.focusSearch(ch);
    return true;
}

void copyText(const PageContext& cx, const std::wstring& text, const std::wstring& what) {
    if (text.empty())
        cx.host.say(what.empty() ? std::wstring(L"There is nothing to copy") : L"There is no " + what + L" to copy",
                    true);
    else
        ui::copyText(cx.host.window(), text, what.empty() ? std::wstring(L"Copied") : L"Copied " + what);
}

// ================================================================ the web search
namespace {
constexpr std::wstring_view kSecure = L"https://";

// The computer named in a web address: letters, digits, dots, hyphens. Empty: there is none.
std::wstring_view hostOf(std::wstring_view address) {
    if (!startsWithI(address, kSecure)) return {};
    const std::wstring_view rest = address.substr(kSecure.size()), host = rest.substr(0, rest.find_first_of(L"/?#"));
    const bool plain = std::all_of(host.begin(), host.end(),
                                   [](wchar_t ch) { return ch < 128 && (iswalnum(ch) || ch == L'.' || ch == L'-'); });
    return plain && host.find(L'.') != std::wstring_view::npos ? host : std::wstring_view();
}
}   // namespace

std::wstring searchAddress(const SettingsStore& settings) {
    // The settings file can be written by anything that runs as this user: what is not an ordinary
    // address of a web server, reached over an encrypted connection, is not used.
    constexpr size_t kLongest = 500;
    std::wstring address = trim(settings.get(setting::searchAddress));
    const bool usable =
        address.size() <= kLongest && !hostOf(address).empty() &&
        std::all_of(address.begin(), address.end(), [](wchar_t ch) { return ch > L' ' && ch < 127 && ch != L'"'; });
    return usable ? address : std::wstring(kDefaultSearchAddress);
}

std::wstring searchServiceName(const SettingsStore& settings) {
    const std::wstring address = searchAddress(settings);
    std::wstring_view host = hostOf(address);
    if (startsWithI(host, L"www.")) host.remove_prefix(4);
    return std::wstring(host);
}

MenuItem& addWebSearch(const PageContext& cx, Menu& m, const std::wstring& label, std::wstring query) {
    const std::wstring service = searchServiceName(cx.settings);
    return m.add(service.empty() ? label : label + L" (" + service + L")", [&cx, query = std::move(query)] {
        cx.host.shellAction([query, address = searchAddress(cx.settings)] { return searchOnline(query, address); });
    });
}

// ================================================================ files and reading
std::wstring datedFileName(const wchar_t* what, const wchar_t* extension) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return format(L"%s_%04u%02u%02u_%02u%02u%02u.%s", what, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                  now.wSecond, extension);
}

std::shared_ptr<void> BackgroundRead::request() {
    if (busy()) {
        again_ = true;
        return nullptr;
    }
    again_ = false;
    startedAt_ = monotonicSeconds();
    std::shared_ptr<void> ticket = std::make_shared<char>('\0');
    ticket_ = ticket;
    return ticket;
}

bool BackgroundRead::arrived() {
    ticket_.reset();
    return std::exchange(again_, false);
}

}   // namespace app
