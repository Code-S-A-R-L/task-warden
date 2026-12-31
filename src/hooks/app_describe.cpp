// What a page shows, in a line for a script's log. Nothing in a page is made for this: it is read from the
// controls, found by their identifiers.
#include "hooks/test_only.h"

#include "hooks/app_window.h"

#include "core/history.h"
#include "ui/controls.h"
#include "ui/table.h"
#include "views/history_mothers.h"
#include "views/history_timeline.h"

namespace app::hooks {

using namespace tw;
using ui::Segmented;
using ui::Table;
using ui::Widget;

namespace {

constexpr int kMostRows = 3;   // that are named
constexpr size_t kMostSelected = 6;

// The control of this kind in the page, whether it can be seen now or not. (An empty name: whatever it is called.)
template <class Kind>
Kind* findIn(Widget* root, std::wstring_view id = {}) {
    if (!root) return nullptr;
    if (auto* it = dynamic_cast<Kind*>(root); it && (id.empty() || it->scriptId == id)) return it;
    for (auto& child : root->children())
        if (Kind* found = findIn<Kind>(child.get(), id)) return found;
    return nullptr;
}

std::wstring textAt(const Table& table, int row, std::wstring_view heading) {
    for (const ui::TableColumn& column : table.columns) {
        if (!equalsI(column.title, heading)) continue;
        ui::TableCell cell;
        table.model()->cell(row, column.id, cell);
        return cell.text;
    }
    return {};
}

}   // namespace

std::wstring describeProcesses(Widget* page) {
    const Table* const table = findIn<Table>(page, L"processes.table");
    const Segmented* const mode = findIn<Segmented>(page, L"processes.mode");
    if (!table || !table->model() || !mode) return {};
    const int rows = table->model()->rowCount();
    std::wstring line = format(L"mode=%d rows=%d sort=%d%s selected=", mode->selected, rows, table->sortColumn,
                               table->sortDescending ? L"desc" : L"asc");
    const std::vector<int> selected = table->selectedRows();
    for (size_t i = 0; i < selected.size() && i < kMostSelected; ++i) {
        const std::wstring name = textAt(*table, selected[i], L"Name"), pid = textAt(*table, selected[i], L"PID");
        line += (i ? L"," : L"") + name + L"(" + pid + L")";
    }
    if (selected.size() > kMostSelected) line += format(L",+%zu", selected.size() - kMostSelected);
    line += L" first=";
    for (int row = 0; row < rows && row < kMostRows; ++row)
        line += (row ? L"|" : L"") + textAt(*table, row, L"Name");
    return line;
}

std::wstring describeHistory(Widget* page, const ProcessHistory& history) {
    const Segmented* const mode = findIn<Segmented>(page, L"history.mode");
    const HistoryTimeline* const timeline = findIn<HistoryTimeline>(page);
    const HistoryMothers* const mothers = findIn<HistoryMothers>(page);
    if (!mode || !timeline || !mothers) return {};
    std::wstring chain;
    for (const AncestryStep& step : timeline->chain()) {
        if (!chain.empty()) chain += L">";
        chain += step.recorded ? step.rec.name : std::wstring(L"?");
    }
    return format(L"history: mode=%s listed=%zu total=%zu exact=%d pane=%d chain=%s mothers=%zu",
                  mode->selected == 1 ? L"mothers" : L"timeline", timeline->listed(), timeline->total(),
                  history.exactCapture() ? 1 : 0, timeline->chainShown() ? 1 : 0, chain.c_str(), mothers->count());
}

}   // namespace app::hooks
