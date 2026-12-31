#include "core/hardening_export.h"

namespace tw {

std::wstring spreadsheetSafe(std::wstring_view text) {
    // (A tab or a line end counts as well: a spreadsheet may drop it and take what follows for the formula.)
    const bool formula = !text.empty() && std::wstring_view(L"=+-@\t\r").find(text[0]) != std::wstring_view::npos;
    return formula ? L"'" + std::wstring(text) : std::wstring(text);
}

}   // namespace tw
