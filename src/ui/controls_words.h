// The words that dialogs, text boxes and tables themselves put on the screen, or have a screen reader
// say, in one place. What their owner tells them to show comes from the owner. (The graph's own are in
// ui/graph_words.h.)
#pragma once

namespace ui::words {

constexpr wchar_t kOk[] = L"OK";
constexpr wchar_t kCancel[] = L"Cancel";
constexpr wchar_t kCarefulKey[] = L"Ctrl+Enter: ";         // followed by the caption of the button it stands for
constexpr wchar_t kEnterCancels[] = L"Enter: Cancel.  ";   // before kCarefulKey, where Enter does not say yes

constexpr wchar_t kCopyFailed[] = L"Could not copy: another program is using the clipboard";
constexpr wchar_t kCopiedRow[] = L"Copied 1 row";
constexpr wchar_t kCopiedRows[] = L"Copied %zu rows";

constexpr wchar_t kColumnsGeneral[] = L"General";   // columns that belong to no category
constexpr wchar_t kColumnNoTitle[] = L"(icon)";
constexpr wchar_t kFitColumn[] = L"Size to fit: %s";   // %s: the title of the column whose heading the menu is for
constexpr wchar_t kColumnLeft[] = L"Move left: %s";
constexpr wchar_t kColumnRight[] = L"Move right: %s";
constexpr wchar_t kFitColumns[] = L"Auto-fit all columns";
constexpr wchar_t kResetColumns[] = L"Reset columns to default";

// ---- for those who cannot see it: heard, not seen
constexpr wchar_t kList[] = L"List";   // a table whose owner gives it no name
constexpr wchar_t kHeadings[] = L"Column headings";
constexpr wchar_t kNoTitle[] = L"Untitled column";
constexpr wchar_t kSortedUp[] = L"sorted, smallest first";
constexpr wchar_t kSortedDown[] = L"sorted, largest first";
constexpr wchar_t kWithBranch[] = L"%s with everything below it";   // %s: TableCell::total
constexpr wchar_t kScrollBar[] = L"Scroll bar";
constexpr wchar_t kSplitter[] = L"Divider";
constexpr wchar_t kSplitterKeys[] = L"Arrow keys up and down move it";
constexpr wchar_t kSplitterKeysSideways[] = L"Arrow keys left and right move it";
constexpr wchar_t kTextBox[] = L"Text";   // a text box without a hint in it
constexpr wchar_t kMenu[] = L"Menu";
constexpr wchar_t kDialog[] = L"Question";     // a dialog without a title
constexpr wchar_t kDialogKind[] = L"dialog";   // what kind of thing it is, said after its name
constexpr wchar_t kGraphKind[] = L"graph";

}   // namespace ui::words
