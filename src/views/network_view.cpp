// Network page: every TCP/UDP endpoint with its owning process (TCPView / Resource Monitor),
// new and closed endpoints highlighted, reverse DNS resolved in the background.
#include "core/netconn.h"
#include "views/list_page.h"
#include "views/network_watch.h"
#include "views/pages.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum NetCol {
    NC_Process,
    NC_Pid,
    NC_Proto,
    NC_State,
    NC_LocalAddr,
    NC_LocalPort,
    NC_RemoteAddr,
    NC_RemoteHost,
    NC_RemotePort,
    NC_Service,
    NC_Age
};
enum class Scope { All, Connected, Listening };   // in the order of the switch in the toolbar

constexpr u64 kNotListed = ~0ull;   // GridRow::data of a row that is no endpoint any more
// tells the row of a closed endpoint from that of the same one opened again
constexpr u64 kGoneKey = 0xC105EDull;

// A UDP port or a TCP port waiting for callers, as opposed to a connection.
bool isOpenPort(const Connection& c) {
    return c.isListening() || !c.isTcp();
}

std::wstring processName(const Snapshot* snap, u32 pid) {
    if (const ProcRow* p = snap ? snap->find(pid) : nullptr) return p->id->name;
    const std::wstring system = systemProcessName(pid);
    return system.empty() ? format(L"(PID %u)", pid) : system;
}

class NetworkPage : public ListPage {
public:
    explicit NetworkPage(const PageContext& context) : ListPage(context) {
        scope_ = tool<Segmented>();
        scope_->scriptId = L"network.scope";
        scope_->accessName = L"Show";
        scope_->options = {{L"All", 0, L"", L"network.all"},
                           {L"Connected", 0, L"Established TCP connections", L"network.connected"},
                           {L"Listening", 0, L"Listening TCP ports and bound UDP ports", L"network.listening"}};
        scope_->select(cx_.settings.get(setting::networkScope));
        scope_->onChange = [this](int i) {
            cx_.settings.set(setting::networkScope, i);
            rebuildRows();
        };
        closeBtn_ = tool<Button>(L"Close connection", icon::Cancel, Button::Style::Standard);
        closeBtn_->tip = L"Forcibly close the selected TCP connections (IPv4, needs administrator)";
        closeBtn_->onClick = [this] {
            confirmClose(closable(grid_->selected()));
        };
        closeBtn_->scriptId = L"network.close";

        grid_->nameList(L"network.table", L"Connections");
        grid_->setColumns(
            {gridColumn(NC_Process, L"Process", 210), gridColumn(NC_Pid, L"PID", 66, Align::Right),
             gridColumn(NC_Proto, L"Protocol", 76), gridColumn(NC_State, L"State", 104),
             gridColumn(NC_LocalAddr, L"Local address", 170), gridColumn(NC_LocalPort, L"Local port", 82, Align::Right),
             gridColumn(NC_RemoteAddr, L"Remote address", 190), gridColumn(NC_RemoteHost, L"Remote host", 240),
             gridColumn(NC_RemotePort, L"Remote port", 90, Align::Right), gridColumn(NC_Service, L"Service", 96),
             gridColumn(NC_Age, L"Open for", 90, Align::Right, true)});
        grid_->stretchColumn(NC_RemoteHost);
        grid_->initialSort(NC_Process);
        grid_->keepLayout(setting::networkColumns.name);
        grid_->setEmptyText(L"Loading\u2026", kNoneMatch);
        grid_->onSelection = [this] {
            syncButtons();
        };
        grid_->onContext = [this](const GridRow* row, int col, Point pos) {
            menu(row, col, pos);
        };
        grid_->onActivate = [this](const GridRow& row) {
            if (const Endpoint* e = endpoint(row)) cx_.host.goToProcess(e->c.pid);
        };
        syncButtons();
    }

    const wchar_t* name() const override { return L"Network"; }
    wchar_t glyph() const override { return icon::Network; }
    std::wstring filterPlaceholder() const override {
        return L"Filter connections   (process, address, port, state \u2026)";
    }

    void onShown() override { refresh(); }
    void onHidden() override { watch_.pause(); }

    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        if (visible) refresh();
    }

    void onOptionsChanged() override {
        ListPage::onOptionsChanged();
        if (visible) rebuildRows();   // names or numbers for the remote hosts
    }

    bool onCommand(const KeyEvent& e) override {
        if (e.vk == VK_F5) refresh();   // while updates are paused nothing else reads the table again
        return false;
    }

protected:
    std::wstring summary() const override {
        if (read_.overdue()) return L"Windows is not answering with the list of connections";
        if (error_) return L"Windows did not give the whole list: " + errorMessage(error_);
        if (watch_.endpoints().empty()) return read_.busy() ? L"Loading\u2026" : L"";
        // Counted without the rows of connections that have just closed: those are no endpoints.
        const int listed = connected_ + listening_;
        if (!filterText_.empty()) return format(L"%d of %d endpoints", grid_->shown() - goneShown(), listed);
        return format(L"%d endpoints   (%d connected, %d listening)", listed, connected_, listening_);
    }

private:
    static constexpr wchar_t kNoneMatch[] = L"No endpoints match the filter";

    using Endpoint = EndpointWatch::Endpoint;
    struct Table {
        std::vector<Connection> rows;
        u32 error = 0;   // not every row may be there
    };

    const Endpoint* endpoint(const GridRow& row) const {
        return row.data < watch_.endpoints().size() ? &watch_.endpoints()[(size_t)row.data] : nullptr;
    }
    Scope scope() const { return (Scope)scope_->selected; }

    // Names of remote addresses that have been found: the list is made again with them.
    DnsCache::Options namesFound() {
        DnsCache::Options how;
        how.onResolved = whileAlive(alive_, [this] {
            if (visible) rebuildRows();   // the same endpoints, with more of their names
        });
        how.post = [executor = cx_.work.executor()](std::function<void()> call) {
            executor->onWindowThread(std::move(call));
        };
        return how;
    }

    // The connection table is read on a background thread of this page; the page only ever applies
    // finished results.
    void refresh() {
        std::shared_ptr<void> ticket = read_.request();
        if (!ticket) return;
        cx_.work.run(
            *lane_, alive_,
            [reader = reader_] {
                Table t;
                t.error = reader->read(t.rows);
                return t;
            },
            [this, ticket](Table* t) {
                const bool again = read_.arrived();
                if (t)
                    apply(*t);
                else
                    error_ = ERROR_NOT_ENOUGH_MEMORY;   // (what is listed stays; the next sample tries again)
                invalidate();
                if (again) refresh();
            });
    }

    void apply(const Table& table) {
        error_ = table.error;
        EndpointWatch::Look look;
        look.now = monotonicSeconds();
        look.complete = table.error == 0;
        look.onShow = visible;
        look.highlightSecs = cx_.options.highlightSecs;
        look.refreshMs = cx_.options.refreshMs;
        watch_.track(table.rows, look, [snap = cx_.samples.latest().get()](u32 pid) { return processName(snap, pid); });
        grid_->setEmptyText(watch_.endpoints().empty() ? L"No endpoints" : L"No endpoints of this kind", kNoneMatch);
        rebuildRows();
    }

    void rebuildRows() {
        const double now = monotonicSeconds();
        const int highlight = cx_.options.highlightSecs;
        const std::vector<Endpoint>& endpoints = watch_.endpoints();
        connected_ = listening_ = 0;
        std::vector<GridRow> rows;
        rows.reserve(endpoints.size() + watch_.gone().size());
        for (size_t i = 0; i < endpoints.size(); ++i) {
            const Endpoint& e = endpoints[i];
            if (!inScope(e.c)) continue;
            if (isOpenPort(e.c))
                ++listening_;
            else
                ++connected_;
            rows.push_back(makeRow(e, now - e.firstSeen < highlight ? RowChange::Added : RowChange::None));
            rows.back().data = i;
        }
        for (const EndpointWatch::Gone& g : watch_.gone()) {
            if (!inScope(g.e.c)) continue;
            rows.push_back(makeRow(g.e, RowChange::Removed));
            rows.back().key ^= kGoneKey;
            rows.back().data = kNotListed;
        }
        grid_->setRows(std::move(rows));
        syncButtons();
        invalidate();
    }

    bool inScope(const Connection& c) const {
        return scope() == Scope::All || (scope() == Scope::Listening) == isOpenPort(c);
    }

    GridRow makeRow(const Endpoint& e, RowChange change) {
        const Connection& c = e.c;
        const bool gone = change == RowChange::Removed;
        const u64 nowFt = nowFileTime();
        const bool aged = c.createTime && nowFt > c.createTime;
        const std::wstring remote = connRemoteAddress(c);
        const wchar_t* service = portServiceName(isOpenPort(c) ? c.localPort : c.remotePort, c.isTcp());
        if (!*service) service = portServiceName(c.localPort, c.isTcp());
        GridRow r;
        r.key = c.key();
        r.change = change;
        r.dim = gone;
        const auto& snap = cx_.samples.latest();
        if (const ProcRow* p = snap && !gone ? snap->find(c.pid) : nullptr)
            r.image = cx_.files.icon(p->id->path, p->id->packageFullName);
        r.cells = {e.process,
                   format(L"%u", c.pid),
                   protoName(c.proto),
                   gone        ? L"Closed"
                   : c.isTcp() ? tcpStateName(c.state)
                               : L"",
                   connLocalAddress(c),
                   format(L"%u", c.localPort),
                   remote,
                   !remote.empty() && cx_.options.resolveAddresses ? dns_.lookup(c.remoteAddr, c.isV6())
                                                                   : std::wstring(),
                   c.remotePort ? format(L"%u", c.remotePort) : L"",
                   service,
                   aged ? fmtDurationShort((double)(nowFt - c.createTime) / 1e7) : L""};
        r.num(NC_Pid, c.pid);
        r.num(NC_LocalPort, c.localPort);
        r.num(NC_RemotePort, c.remotePort ? (double)c.remotePort : -1.0);
        r.num(NC_Age, aged ? (double)(nowFt - c.createTime) : -1.0);
        return r;
    }

    // Rows of closed connections among those that pass the filter.
    int goneShown() const {
        if (watch_.gone().empty()) return 0;
        int n = 0;
        for (int i = 0; i < grid_->shown(); ++i)
            if (grid_->rowAt(i)->data == kNotListed) ++n;
        return n;
    }

    // ---------------------------------------------------------------- closing
    std::vector<Endpoint> closable(const std::vector<const GridRow*>& rows) const {
        std::vector<Endpoint> out;
        for (const GridRow* row : rows)
            if (const Endpoint* e = endpoint(*row); e && canCloseConnection(e->c)) out.push_back(*e);
        return out;
    }

    void syncButtons() { closeBtn_->setEnabled(!closable(grid_->selected()).empty()); }

    void confirmClose(const std::vector<Endpoint>& targets) {
        Window* w = window();
        if (!w || targets.empty()) return;
        constexpr size_t kNamed = 8;
        std::wstring list;
        for (size_t i = 0; i < targets.size() && i < kNamed; ++i)
            list += format(L"\n    %s (PID %u)  to  %s:%u", targets[i].process.c_str(), targets[i].c.pid,
                           connRemoteAddress(targets[i].c).c_str(), targets[i].c.remotePort);
        if (targets.size() > kNamed) list += format(L"\n    \u2026 and %zu more", targets.size() - kNamed);
        const bool one = targets.size() == 1;
        showConfirm(*w, one ? std::wstring(L"Close connection?") : format(L"Close %zu connections?", targets.size()),
                    std::wstring(one ? L"This connection is" : L"These connections are") +
                        L" cut off at once. The program may lose what it was sending or receiving.\n" + list,
                    one ? std::wstring(L"Close it") : format(L"Close %zu connections", targets.size()), true,
                    whileAlive(alive_, [this, targets] { closeAll(targets); }));
    }

    void closeAll(const std::vector<Endpoint>& targets) {
        struct Outcome {
            size_t closed = 0;
            std::wstring error;   // the first one
        };
        cx_.work.run(
            alive_,
            [targets] {
                Outcome out;
                for (const Endpoint& e : targets) {
                    // (its message says when administrator rights are what is missing)
                    CloseOutcome one = closeConnection(e.c);
                    if (one.result == CloseResult::Closed)
                        ++out.closed;
                    else if (out.error.empty())
                        out.error = std::move(one.message);
                }
                return out;
            },
            [this, asked = targets.size()](Outcome* out) {
                if (Window* w = window()) {
                    if (!out)
                        w->toast(std::wstring(L"Not everything could be closed: ") + kNoMeans, true);
                    else if (out->error.empty())
                        w->toast(asked == 1 ? std::wstring(L"Connection closed")
                                            : format(L"%zu connections closed", asked));
                    else
                        w->toast(out->closed ? format(L"Closed %zu of %zu. ", out->closed, asked) + out->error
                                             : out->error,
                                 true);
                }
                refresh();
            });
    }

    // Everything the commands need is copied: the rows are replaced while the menu is open.
    void menu(const GridRow* row, int col, Point pos) {
        Window* w = window();
        if (!w) return;
        Menu m;
        if (const Endpoint* e = row ? endpoint(*row) : nullptr) {
            const std::wstring remote = connRemoteAddress(e->c);
            // A row inside a selection of several stands for all of them, any other row for itself.
            std::vector<const GridRow*> rows = grid_->selected();
            if (std::find(rows.begin(), rows.end(), row) == rows.end()) rows = {row};
            const std::vector<Endpoint> targets = closable(rows);
            m.add(L"Go to process", [this, pid = e->c.pid] { cx_.host.goToProcess(pid); }).makeDefault();
            m.add(targets.size() > 1 ? format(L"Close %zu connections\u2026", targets.size())
                                     : std::wstring(L"Close connection\u2026"),
                  [this, targets] { confirmClose(targets); })
                .enable(!targets.empty());
            m.sep();
            addWebSearch(cx_, m, L"Look up remote address online", L"whois " + remote).enable(!remote.empty());
        }
        if (row) {
            if (col >= 0 && (size_t)col < row->cells.size() && !row->cells[(size_t)col].empty())
                m.add(L"Copy value", [this, text = row->cells[(size_t)col]] { copyText(cx_, text, L""); });
            m.add(L"Copy row\tCtrl+C", [this] { grid_->copySelection(); });
            m.sep();
        }
        m.add(L"Refresh\tF5", [this] { refresh(); });
        m.add(L"Resolve addresses to host names", [this] {
             cx_.host.setResolveAddresses(!cx_.options.resolveAddresses);
         }).check(cx_.options.resolveAddresses);
        popupWhileAlive(alive_, m, *w, pos);
    }

    Segmented* scope_ = nullptr;
    Button* closeBtn_ = nullptr;
    DnsCache dns_{namesFound()};
    // reads the connection table, about once a second
    const std::unique_ptr<WorkLane> lane_ = cx_.work.lane(L"" TW_PRODUCT_NAME L" network lane");
    std::shared_ptr<ConnectionReader> reader_ = std::make_shared<ConnectionReader>();   // used on that thread only
    BackgroundRead read_;
    u32 error_ = 0;                       // why the last table was not complete
    EndpointWatch watch_;                 // the endpoints, and those that were closed a moment ago
    int connected_ = 0, listening_ = 0;   // the endpoints in scope
};

}   // namespace

std::unique_ptr<Page> makeNetworkPage(const PageContext& cx) {
    return std::make_unique<NetworkPage>(cx);
}

}   // namespace app
