// Tests for what is behind the pages (src/views), with samples and records made by hand: which rows
// there are for a sample, a filter and an order, what an action would be done to, which endpoints are
// new, how the graphs and the figures under them are arranged, and how the result of work in the
// background comes back. No window is opened, no process is looked at, no setting is read, and no thread
// is started.
#include "harness.h"

#include "ui/canvas_context.h"
#include "views/grid.h"
#include "views/grid_util.h"
#include "views/history_list.h"
#include "views/network_watch.h"
#include "views/perf_cells.h"
#include "views/perf_details.h"
#include "views/perf_time_range.h"
#include "views/proc_actions.h"
#include "views/proc_model.h"
#include "views/program_files.h"
#include "views/view_tasks.h"

#include <cmath>
#include <limits>
#include <set>

using namespace tests;
using namespace app;
using tw::format;
using tw::ProcIdentity;
using tw::ProcKind;
using tw::ProcRow;
using tw::Snapshot;
using tw::startsWithI;
using tw::u32;
using tw::u64;

namespace {

constexpr u64 kSecond = 10'000'000, kNow = 133'800'000'000'000'000;   // (a day in 2024)
constexpr float kNoNumber = std::numeric_limits<float>::quiet_NaN();

// ---------------------------------------------------------------- samples made by hand
class Sample {
public:
    explicit Sample(u64 seq = 1) {
        snap_->seq = seq;
        snap_->time = kNow;
        snap_->monotonic = tw::monotonicSeconds();
    }
    // A process that started `age` seconds ago.
    Sample& add(u32 pid, u32 ppid, double age, const wchar_t* name,
                const std::function<void(ProcIdentity&, ProcRow&)>& more = {}) {
        snap_->procs.push_back(row(pid, ppid, age, name, more));
        return *this;
    }
    Sample& ended(u32 pid, u32 ppid, double age, const wchar_t* name, u32 exitCode) {
        snap_->exited.push_back(row(pid, ppid, age, name, [&](ProcIdentity&, ProcRow& r) {
            r.hasExitCode = true;
            r.exitCode = exitCode;
        }));
        return *this;
    }
    std::shared_ptr<const Snapshot> done() {
        std::sort(snap_->procs.begin(), snap_->procs.end(),
                  [](const ProcRow& a, const ProcRow& b) { return a.pid() < b.pid(); });
        return snap_;
    }
    static ProcRow row(u32 pid, u32 ppid, double age, const wchar_t* name,
                       const std::function<void(ProcIdentity&, ProcRow&)>& more = {}) {
        auto id = std::make_shared<ProcIdentity>();
        id->pid = pid;
        id->ppid = ppid;
        // (below zero: not known)
        id->createTime = age < 0 ? 0 : kNow - static_cast<u64>(age * static_cast<double>(kSecond));
        id->name = name;
        ProcRow r;
        if (more) more(*id, r);
        r.flags |= id->flags;
        r.id = std::move(id);
        return r;
    }

private:
    std::shared_ptr<Snapshot> snap_ = std::make_shared<Snapshot>();
};

class Files : public FileFactsSource {
public:
    const FileFacts& facts(const ProcIdentity& id) override {
        ++asked;
        return known[id.path];
    }
    std::map<std::wstring, FileFacts> known;
    int asked = 0;
};

using Layout = ProcListModel::Layout;
Layout layoutOf(ListMode mode, ProcCol sort = static_cast<ProcCol>(-1), bool descending = false) {
    Layout how;
    how.mode = mode;
    how.sortColumn = columnId(sort);
    how.descending = descending;
    return how;
}

// The rows as one line: a dot for every level, "-" behind an open row and "+" behind a closed one, "?"
// behind a parent that is only there because of what it started.
std::wstring shown(const ProcListModel& m) {
    std::wstring s;
    for (const ProcListModel::Row& r : m.rows()) {
        s += (s.empty() ? L"" : L" ") + std::wstring(static_cast<size_t>(r.depth), L'.');
        s += r.kind == ProcListModel::RowKind::Process ? std::to_wstring(m.process(r)->row->pid())
                                                       : L"[" + m.group(r).label + L"]";
        if (r.hasChildren) s += r.expanded ? L"-" : L"+";
        if (r.context) s += L"?";
    }
    return s;
}
// Rebuilds and compares; the rows have to be findable by their keys as well.
bool lists(ProcListModel& m, const Layout& how, const std::wstring& wanted, const wchar_t* what) {
    Files files;
    m.rebuild(how, files);
    bool keys = true;
    for (int i = 0; i < static_cast<int>(m.rows().size()); ++i)
        keys = keys && m.rowOfKey(m.rows()[static_cast<size_t>(i)].key) == i;
    return expect(shown(m) == wanted && keys, what, shown(m) + (keys ? L"" : L"  (two rows with one key)"));
}

// ---------------------------------------------------------------- who started whom
void testRelations() {
    const auto id = [](u32 pid, u32 ppid, double age) {
        return *Sample::row(pid, ppid, age, L"x.exe").id;
    };
    CHECK(startedBy(id(200, 100, 5), id(100, 0, 10)) && !startedBy(id(200, 100, 5), id(104, 0, 10)));
    // a younger process has the number now
    CHECK(!startedBy(id(200, 100, 10), id(100, 0, 5)));
    // each names the other, at one instant: one of them it is
    CHECK(startedBy(id(200, 100, 5), id(100, 200, 5)) && !startedBy(id(100, 200, 5), id(200, 100, 5)));
    CHECK(startedBy(id(200, 100, -1), id(100, 0, -1)) && !startedBy(id(100, 100, 5), id(100, 100, 5)) &&
          !startedBy(id(200, 0, 5), id(0, 0, 10)) && !startedBy(id(4, 100, 5), id(100, 0, 10)));
    CHECK(ageSeconds(id(1, 0, 5), kNow) == 5 && ageSeconds(id(1, 0, 5), kNow - 60 * kSecond) == 0 &&
          ageSeconds(id(1, 0, -1), kNow) == 0);
    CHECK(userLabel(id(1, 0, 0)).empty() && joined({}).empty() && joined({L"a", L"b"}) == L"a, b" &&
          shortened(L"abc", 3) == L"abc" && shortened(L"abcd", 3) == L"abc\u2026");

    const auto snap = Sample()
                          .add(100, 0, 50, L"a")
                          .add(200, 100, 40, L"b")
                          .add(300, 200, 30, L"c")
                          .add(400, 200, 35, L"d")
                          .add(500, 100, 60, L"other")
                          .add(600, 0, 1, L"e")
                          .done();
    const auto pids = [](const std::vector<const ProcRow*>& rows) {
        std::vector<u32> p;
        for (const ProcRow* r : rows)
            p.push_back(r->pid());
        return p;
    };
    CHECK((pids(withDescendants(*snap, {snap->find(100)})) == std::vector<u32>{100, 200, 400, 300}));
    // each once, oldest first
    CHECK((pids(withDescendants(*snap, {snap->find(300), snap->find(200), snap->find(600), snap->find(200)})) ==
           std::vector<u32>{200, 400, 300, 600}));
    CHECK(withDescendants(*snap, {}).empty());
    CHECK(findProcess(*snap, snap->find(300)->ref()) && !findProcess(*snap, tw::ProcRef(300, 1)) &&
          !findProcess(*snap, tw::ProcRef(304, 1)));

    // Two samples that do not follow each other: 200 has ended and was seen to, 300 has not been
    // seen to, and the number 400 belongs to another process now.
    const auto later = Sample(9)
                           .add(100, 0, 50, L"a")
                           .add(400, 0, 1, L"new")
                           .add(500, 100, 60, L"other")
                           .add(600, 0, 1, L"e")
                           .ended(200, 100, 40, L"b", 7)
                           .done();
    std::map<u32, std::wstring> gone;
    for (const ProcRow& r : exitedBetween(*snap, *later))
        gone[r.pid()] += r.id->name + (r.hasExitCode ? format(L" ended with %u", r.exitCode) : L"");
    CHECK((gone == std::map<u32, std::wstring>{{200, L"b ended with 7"}, {300, L"c"}, {400, L"d"}}));
    CHECK(exitedBetween(*snap, *snap).empty());
}

// ---------------------------------------------------------------- the filter
void testFilter() {
    Files files;
    files.known[L"C:\\Programs\\chrome.exe"].description = L"Browser";
    files.known[L"C:\\Programs\\chrome.exe"].company = L"Google LLC";
    const auto describe = [](ProcIdentity& id, ProcRow& r) {
        id.path = L"C:\\Programs\\chrome.exe";
        id.commandLine = L"\"C:\\Programs\\chrome.exe\" --type=renderer -k netsvcs";
        id.user = L"SYSTEM";
        id.domain = L"NT AUTHORITY";
        id.session = 1;
        id.flags = tw::PF_Elevated | tw::PF_ServiceHost;
        r.kind = ProcKind::Windows;
        r.privateWs = 100ull << 20;
        r.cpu = 7.04f;
        r.ioReadRate = 3 * 1024.f * 1024.f;
        r.threads = 12;
        r.windowTitle = std::make_shared<std::wstring>(L"Inbox (3)");
        r.services = std::make_shared<std::vector<std::wstring>>(std::vector<std::wstring>{L"EventLog", L"Dhcp"});
    };
    ProcRow row = Sample::row(1234, 800, 600, L"chrome.exe", describe);
    ListedProcess p{&row};
    const auto asked = [&](const wchar_t* typed) {
        const ProcFilter f(typed);
        const bool holds = f.matches(p, kNow, files);
        return !f.problem().empty() ? (holds || f.empty() ? 'x' : '?') : holds ? 'y' : 'n';   // yes, no, not understood
    };
    const auto all = [&](char wanted, std::initializer_list<const wchar_t*> typed) {
        for (const wchar_t* t : typed) {
            const char got = asked(t);
            expect(got == wanted, std::wstring(L"filter: ") + t,
                   format(L"%c instead of %c; %s", got, wanted, ProcFilter(t).problem().c_str()));
        }
    };
    all('y', {L"",
              L"   ",
              L"-",
              L"chrome",
              L"CHROME inbox",
              L"google",
              L"browser",
              L"1234",
              L"dhcp",
              L"renderer",
              L"--type=renderer",
              L"\"-k\"",
              L"\"-k netsvcs\"",
              L"-firefox",
              L"!firefox",
              L"-\"no such\"",
              L"name:chrome",
              L"name:\"chrome.exe\"",
              L"user:system",
              L"user:\"NT AUTHORITY\\sys\"",
              L"user:AUTHORITY\\sys",
              L"company:google",
              L"desc:browser",
              L"svc:event",
              L"service:dhcp",
              L"title:inbox",
              L"path:programs",
              L"cmd:netsvcs",
              L"pid:1234",
              L"ppid:800",
              L"parent:800",
              L"session:1",
              L"-session:0",
              L"-name:firefox",
              L"PID:1234"});
    all('n', {L"firefox", L"chrome firefox", L"-chrome", L"-k", L"-\"--type\"", L"\"cpu>5\"", L"foo:bar",
              L"\"pid:1234\"", L"name:google", L"user:dhcp", L"user:\"X\\sys\"", L"pid:12", L"pid:123", L"123",
              L"-pid:1234", L"session:0", L"title:chrome", L"a\"b c\"d"});
    all('y', {L"mem=100",    L"mem=100m",    L"mem=100MB",  L"mem>99",     L"mem>=100",    L"mem<=100", L"mem<1g",
              L"mem>0.05g",  L"memory=100",  L"cpu>5",      L"cpu>7%",     L"cpu=7",       L"cpu<7.1",  L"io>2m",
              L"io=3m",      L"io=3mb/s",    L"io>1000",    L"threads=12", L"threads>=12", L"age>5m",   L"age=10m",
              L"age<1h",     L"age<0.5d",    L"age>90",     L"age>90s",    L"pid>1000",    L"net=0",    L"-cpu>50",
              L"is:windows", L"IS:Elevated", L"is:service", L"-is:hung"});
    all('n', {L"mem=101", L"mem>1.5g", L"mem>100", L"cpu>7.1", L"cpu=7.1", L"cpu=8", L"age<5m", L"age=11m",
              L"threads>12", L"net>0", L"-is:windows", L"is:app", L"is:new", L"-cpu>5", L"disk>0.1k"});
    all('?', {L"cpu>5g",
              L"cpu>nan",
              L"cpu>inf",
              L"cpu>",
              L"cpu>-1",
              L"cpu>1e5",
              L"mem>100kg",
              L"mem>.",
              L"mem>\"\"",
              L"age<5w",
              L"threads>5k",
              L"io>3m/h",
              L"pid:",
              L"pid:12x",
              L"pid:4294967296",
              L"pid:chrome",
              L"name:",
              L"user:\"\"",
              L"is:",
              L"is:elevatd",
              L"chrome is:elevatd",
              L"mem>9999999999999999999999999"});
    CHECK(ProcFilter(L"is:elevatd").problem().find(L"is:elevatd") != std::wstring::npos &&
          !ProcFilter(L"is:elevatd").empty() && ProcFilter(L"  ").empty() && !ProcFilter::help().empty());
    CHECK(ProcFilter(L"is:" + std::wstring(5000, L'x')).problem().size() < 300);

    p.state = ItemState::New;
    CHECK(asked(L"is:new") == 'y');
    p.state = ItemState::Running;
    // What is known of the file is looked up once, and only when it is needed.
    files.asked = 0;
    CHECK(asked(L"chrome cpu>5 is:windows") == 'y' && files.asked == 0 &&
          asked(L"google browser desc:browser company:google") == 'y' && files.asked == 1);
    // A user that is only assumed is not found by it.
    ProcRow assumed = Sample::row(1234, 800, 600, L"other.exe", [&](ProcIdentity& id, ProcRow&) {
        id.user = L"SYSTEM";
        id.domain = L"NT AUTHORITY";
        id.userInferred = true;
    });
    p.row = &assumed;
    CHECK(asked(L"system") == 'n' && asked(L"user:system") == 'n' && asked(L"-user:system") == 'y' &&
          asked(L"other") == 'y');
}

// ---------------------------------------------------------------- the tree
void testTree() {
    const Layout tree = layoutOf(ListMode::Tree);
    {
        ProcListModel m;
        lists(m, tree, L"", L"no sample yet: no rows");
        m.setSnapshot(Sample()
                          .add(100, 0, 50, L"a")
                          .add(200, 100, 60, L"b")
                          .add(300, 400, 20, L"c")
                          .add(400, 300, 20, L"d")
                          .add(500, 500, 10, L"e")
                          .add(600, 700, 5, L"f")
                          .done(),
                      0);
        // 200 is older than the process that has its parent's number now; 300 and 400 name each
        // other; 500 names itself; 700 is not there.
        lists(m, tree, L"200 100 300- .400 500 600", L"a tree with numbers that were given out again");
        CHECK(m.listed() == 6 && m.matching() == 6);
    }
    ProcListModel m;
    m.setSnapshot(Sample()
                      .add(100, 0, 50, L"top.exe")
                      .add(200, 100, 40, L"middle.exe")
                      .add(300, 200, 30, L"leaf.exe")
                      .add(400, 0, 20, L"alone.exe")
                      .done(),
                  0);
    lists(m, tree, L"100- .200- ..300 400", L"everything is open at first");
    m.setFilter(ProcFilter(L"name:leaf"));
    lists(m, tree, L"100-? .200-? ..300", L"a filter that matches a grandchild shows where it belongs");
    CHECK(m.matching() == 1 && m.listed() == 4);
    m.toggle(m.rows()[1]);
    lists(m, tree, L"100-? .200+?", L"a branch can be closed while there is a filter");
    m.setFilter(ProcFilter(L"name:leaf"));
    lists(m, tree, L"100-? .200-? ..300", L"the next filter opens it again");
    m.setFilter({});
    m.rebuild(tree, *std::make_unique<Files>());
    m.toggle(m.rows()[0]);
    lists(m, tree, L"100+ 400", L"a closed branch");
    CHECK(m.totals(m.rows()[0]) && m.totals(m.rows()[0])->count == 3 && !m.totals(m.rows()[1]) &&
          !m.branchTotal(m.rows()[0]));
    m.setFilter(ProcFilter(L"name:leaf"));
    lists(m, tree, L"100-? .200-? ..300", L"a filter finds what is in a closed branch");
    m.setFilter({});
    lists(m, tree, L"100+ 400", L"and the branch is closed again without it");
    m.setAllOpen(true);
    lists(m, tree, L"100- .200- ..300 400", L"all open");
    CHECK(!m.totals(m.rows()[0]) && m.branchTotal(m.rows()[0]) && m.branchTotal(m.rows()[0])->count == 3 &&
          !m.branchTotal(m.rows()[2]));
    m.setAllOpen(false);
    lists(m, tree, L"100+ 400", L"all closed");
    const ProcRow leaf = *m.snapshot()->find(300);
    m.reveal(leaf);
    lists(m, tree, L"100- .200- ..300 400", L"a process that is to be shown is no longer hidden");
    m.setFilter(ProcFilter(L"mem>"));
    lists(m, tree, L"", L"a filter that is not understood shows nothing");
    CHECK(m.listed() == 4 && m.matching() == 0);
    m.setFilter({});

    // No list of processes came this time: the last one still holds.
    auto none = std::make_shared<Snapshot>();
    none->valid = false;
    m.setSnapshot(none, 0);
    lists(m, tree, L"100- .200- ..300 400", L"a sample without a list");

    // A chain of processes that each started the next: every one is listed.
    Sample chain;
    for (u32 i = 1; i <= 5000; ++i)
        chain.add(i * 4 + 1000, i == 1 ? 0 : (i - 1) * 4 + 1000, 10000.0 - i, L"again.exe");
    ProcListModel deep;
    deep.setSnapshot(chain.done(), 0);
    Files files;
    deep.rebuild(tree, files);
    CHECK(deep.rows().size() == 5000 && deep.rows().back().depth == 4999 &&
          deep.branchTotal(deep.rows()[0])->count == 5000);
    deep.setAllOpen(false);
    deep.rebuild(tree, files);
    CHECK(deep.rows().size() == 1 && deep.totals(deep.rows()[0])->count == 5000);

    // New ones and ones that have ended are marked for a while.
    ProcListModel marked;
    Layout marks = tree;
    marks.highlightSecs = 1000;
    const auto fresh = [](ProcIdentity& id, ProcRow&) {
        id.firstSeen = tw::monotonicSeconds();
    };
    marked.setSnapshot(Sample(1).add(100, 0, 50, L"a").add(200, 0, 40, L"b").add(300, 0, 30, L"c").done(), 1000);
    marked.setSnapshot(Sample(2)
                           .add(100, 0, 50, L"a")
                           .add(300, 0, 30, L"c")
                           .add(400, 0, 1, L"d", fresh)
                           .ended(200, 0, 40, L"b", 1)
                           .done(),
                       1000);
    // (two samples were not seen: 300 is missed by comparing)
    marked.setSnapshot(Sample(5).add(100, 0, 50, L"a").add(400, 0, 1, L"d", fresh).done(), 1000);
    marked.rebuild(marks, files);
    std::map<u32, ItemState> states;
    for (const ProcListModel::Row& r : marked.rows())
        states[marked.process(r)->row->pid()] = marked.process(r)->state;
    CHECK((states ==
           std::map<u32, ItemState>{
               {100, ItemState::Running}, {200, ItemState::Exited}, {300, ItemState::Exited}, {400, ItemState::New}}));
    CHECK(marked.listed() == 2 && marked.matching() == 2);
    marked.forgetExited();
    marked.rebuild(marks, files);
    CHECK(marked.rows().size() == 2);
}

// ---------------------------------------------------------------- groups
void testGroups() {
    const auto of = [](ProcKind kind) {
        return [kind](ProcIdentity&, ProcRow& r) {
            r.kind = kind;
        };
    };
    ProcListModel m;
    m.setSnapshot(Sample()
                      .add(100, 0, 50, L"chrome.exe", of(ProcKind::App))
                      .add(200, 100, 40, L"Chrome.EXE", of(ProcKind::Background))
                      .add(300, 100, 30, L"chrome.exe", of(ProcKind::Background))
                      .add(400, 0, 20, L"notepad.exe", of(ProcKind::App))
                      .add(500, 0, 20, L"tool.exe", of(ProcKind::Background))
                      .add(600, 0, 60, L"svchost.exe", of(ProcKind::Windows))
                      .add(700, 0, 60, L"svchost.exe", of(ProcKind::Windows))
                      .done(),
                  0);
    const Layout groups = layoutOf(ListMode::Groups);
    const std::wstring atFirst = L"[Apps (2)]- .[chrome.exe (3)]+ .400 [Background processes (1)]- .500 [Windows "
                                 L"processes (1)]- .[svchost.exe (2)]+";
    lists(m, groups, atFirst, L"one row for programs of one name");
    CHECK(m.totals(m.rows()[1])->count == 3 && m.totals(m.rows()[0])->count == 4 && !m.totals(m.rows()[2]));
    m.toggle(m.rows()[0]);
    lists(m, groups, L"[Apps (2)]+ [Background processes (1)]- .500 [Windows processes (1)]- .[svchost.exe (2)]+",
          L"a closed section");
    m.setAllOpen(true);
    lists(m, groups,
          L"[Apps (2)]- .[chrome.exe (3)]- ..100 ..200 ..300 .400 [Background processes (1)]- .500 [Windows processes "
          L"(1)]- .[svchost.exe (2)]- ..600 ..700",
          L"all open, also what was in a closed section");
    m.setAllOpen(false);
    lists(m, groups, L"[Apps (2)]+ [Background processes (1)]+ [Windows processes (1)]+", L"all closed");
    m.reveal(*m.snapshot()->find(200));
    lists(m, groups,
          L"[Apps (2)]- .[chrome.exe (3)]- ..100 ..200 ..300 .400 [Background processes (1)]+ [Windows processes (1)]+",
          L"one process of a closed group is to be shown");
    m.setFilter(ProcFilter(L"pid:300"));
    lists(m, groups, L"[Background processes (1)]+", L"a group of one is no group");

    const auto by = [](const wchar_t* domain, const wchar_t* user, u32 flags = 0, bool inferred = false) {
        return [=](ProcIdentity& id, ProcRow&) {
            id.domain = domain;
            id.user = user;
            id.flags = flags;
            id.userInferred = inferred;
        };
    };
    ProcListModel u;
    u.setSnapshot(Sample()
                      .add(100, 0, 50, L"a", by(L"NT AUTHORITY", L"SYSTEM"))
                      .add(200, 0, 40, L"b", by(L"PC", L"zoe", tw::PF_SameUser))
                      .add(300, 0, 30, L"c", by(L"NT AUTHORITY", L"SYSTEM", 0, true))
                      .add(400, 0, 20, L"d")
                      .add(500, 0, 10, L"e", by(L"PC", L"adam"))
                      .done(),
                  0);
    const Layout users = layoutOf(ListMode::Users);
    lists(u, users,
          L"[PC\\zoe (1)]- .200 [Unknown (access denied) (2, 1 of them assumed)]- .300 .400 [NT AUTHORITY\\SYSTEM "
          L"(1)]- .100 [PC\\adam (1)]- .500",
          L"by user: one's own first, an assumed user is not a known one");
    u.setAllOpen(false);
    lists(
        u, users,
        L"[PC\\zoe (1)]+ [Unknown (access denied) (2, 1 of them assumed)]+ [NT AUTHORITY\\SYSTEM (1)]+ [PC\\adam (1)]+",
        L"all users closed");
    u.reveal(*u.snapshot()->find(500));
    lists(u, users,
          L"[PC\\zoe (1)]+ [Unknown (access denied) (2, 1 of them assumed)]+ [NT AUTHORITY\\SYSTEM (1)]+ [PC\\adam "
          L"(1)]- .500",
          L"one of them opened to show a process");
}

// ---------------------------------------------------------------- order
void testSorting() {
    const auto cpu = [](float v) {
        return [v](ProcIdentity&, ProcRow& r) {
            r.cpu = v;
        };
    };
    ProcListModel m;
    m.setSnapshot(Sample()
                      .add(100, 0, 50, L"b", cpu(5))
                      .add(200, 0, 40, L"a", cpu(kNoNumber))
                      .add(300, 0, 30, L"d", cpu(7))
                      .add(400, 0, 20, L"C", cpu(5))
                      .done(),
                  0);
    lists(m, layoutOf(ListMode::List, ProcCol::Cpu, true), L"300 100 400 200",
          L"a figure that is not a number is the smallest");
    lists(m, layoutOf(ListMode::List, ProcCol::Cpu), L"200 100 400 300",
          L"also the other way round; equal ones by number");
    lists(m, layoutOf(ListMode::List, ProcCol::Name), L"200 100 400 300", L"by name, whatever the case");
    lists(m, layoutOf(ListMode::List, ProcCol::RunTime, true), L"100 200 300 400", L"longest running first");
    lists(m, layoutOf(ListMode::List, ProcCol::StartTime, true), L"400 300 200 100", L"latest first");
    lists(m, layoutOf(ListMode::List), L"100 200 300 400", L"in no order of their own: as they were started");
    lists(m, layoutOf(ListMode::List, static_cast<ProcCol>(999), true), L"100 200 300 400",
          L"by a column there is not");

    // In the tree a parent stands for everything below it, open or closed.
    const auto snap = Sample()
                          .add(100, 0, 50, L"busy", cpu(20))
                          .add(200, 0, 40, L"quiet", cpu(1))
                          .add(300, 200, 30, L"child", cpu(5))
                          .add(400, 200, 20, L"child", cpu(50))
                          .done();
    ProcListModel t;
    t.setSnapshot(snap, 0);
    Layout byCpu = layoutOf(ListMode::Tree, ProcCol::Cpu, true);
    lists(t, byCpu, L"200- .400 .300 100", L"a quiet parent stands where its busy child belongs");
    t.setAllOpen(false);
    lists(t, byCpu, L"200+ 100", L"and stays there when it is closed");
    CHECK(std::abs(t.totals(t.rows()[0])->cpu - 56) < 0.01f);
    byCpu.subtreeTotals = false;
    lists(t, byCpu, L"100 200+", L"without totals it goes by its own figure");
    CHECK(!t.totals(t.rows()[1]));

    Random random(51);
    Sample many;
    for (u32 i = 1; i <= 3000; ++i)
        many.add(i * 4 + 100, random.below(3) ? random.below(3000) * 4 + 100 : 0, random.below(50),
                 i % 2 ? L"x.exe" : L"y.exe", [&](ProcIdentity& id, ProcRow& r) {
                     r.cpu = random.below(3) ? static_cast<float>(random.below(20)) : kNoNumber;
                     r.kind = static_cast<ProcKind>(random.below(3));
                     id.user = random.below(2) ? L"one" : L"";
                 });
    ProcListModel big;
    big.setSnapshot(many.done(), 0);
    Files files;
    size_t wrong = 0;
    for (const ListMode mode : {ListMode::Tree, ListMode::Groups, ListMode::Users, ListMode::List})
        for (const ProcColumn& column : procColumns())
            for (const bool descending : {false, true}) {
                if (mode == ListMode::Groups) big.setAllOpen(true);
                big.rebuild(layoutOf(mode, column.id, descending), files);
                big.setAllOpen(true);
                big.rebuild(layoutOf(mode, column.id, descending), files);
                std::set<int> items;
                for (const ProcListModel::Row& r : big.rows())
                    if (r.kind == ProcListModel::RowKind::Process) items.insert(r.item);
                wrong += items.size() != 3000;
            }
    expect(wrong == 0, L"every process is listed once, in every view and by every column",
           format(L"%zu times not", wrong));
}

// ---------------------------------------------------------------- columns
void testColumns() {
    std::set<int> ids;
    ProcRow one = Sample::row(1234, 800, 600, L"x.exe", [](ProcIdentity& id, ProcRow&) { id.session = 3; });
    one.cpu = 12.5f;
    one.cpuKernel = 2.5f;
    one.gpu = 30;
    one.kernelTime = 70;
    one.userTime = 7;
    one.privateWs = 101;
    one.workingSet = 102;
    one.commit = 103;
    one.gpuDedicated = 104;
    one.ioReadRate = 11;
    one.ioWriteRate = 12;
    one.ioOtherRate = 13;
    one.netSendRate = 14;
    one.netRecvRate = 15;
    one.diskReadRate = 16;
    one.diskWriteRate = 17;
    one.threads = 21;
    one.handles = 22;
    one.gdiObjects = 23;
    one.userObjects = 24;
    ProcAgg alone, two;
    alone.add(one);
    two.add(alone);
    two.add(one);
    const FileFacts none;
    for (const ProcColumn& c : procColumns()) {
        const std::wstring name = std::wstring(L"column ") + c.title;
        expect(ids.insert(columnId(c.id)).second && procColumn(columnId(c.id)) == &c && *c.title,
               name + L" has a number of its own");
        const bool byTime = c.id == ProcCol::StartTime || c.id == ProcCol::RunTime || c.id == ProcCol::Status;
        expect(byTime || (c.show == Show::Text ? c.text != nullptr : c.number != nullptr),
               name + L" says where it comes from");
        if (c.text) (void)c.text(one, none);
        if (!c.sum) continue;
        // What a group of one shows is what the process shows, and two of them show twice that.
        const double single = c.number(ListedProcess{&one}), sum = c.sum(alone);
        expect(std::abs(single - sum) < 0.001 && single != 0 && std::abs(c.sum(two) - 2 * single) < 0.001,
               name + L" adds up", format(L"%g alone, %g as a group", single, sum));
    }
    CHECK(!procColumn(0) && !procColumn(-1) && !procColumn(57) && !procColumn(INT_MAX));
    CHECK(statusOf(ListedProcess{&one}) == ProcStatus::None &&
          statusOf(ListedProcess{&one, ItemState::New}) == ProcStatus::New);
    one.flags = tw::PF_Suspended | tw::PF_Efficiency;
    CHECK(statusOf(ListedProcess{&one, ItemState::New}) == ProcStatus::Suspended &&
          statusOf(ListedProcess{&one, ItemState::Exited}) == ProcStatus::Exited);
    for (const float v : {0.f, 0.05f, 1.f, 100.f, 1e9f, std::numeric_limits<float>::infinity()})
        CHECK(cpuHeat(v) >= 0 && cpuHeat(v) <= 1 && gpuHeat(v) <= 1 && threadHeat(v) <= 1 && rateHeat(v) >= 0 &&
              rateHeat(v) <= 1);
    CHECK(cpuHeat(0.05f) == 0 && rateHeat(-1) == 0 && rateHeat(kNoNumber) == 0 && memoryHeat(5, 0) == 0 &&
          memoryHeat(5, 5) == 1 && memoryHeat(1, 1ull << 34) == 0);
}

// ---------------------------------------------------------------- what an action is done to
void testPlans() {
    const auto critical = [](ProcIdentity& id, ProcRow&) {
        id.flags = tw::PF_Critical;
    };
    const auto snap = Sample()
                          .add(100, 0, 50, L"top.exe")
                          .add(200, 100, 40, L"child.exe")
                          .add(300, 200, 30, L"csrss.exe", critical)
                          .add(400, 0, 20, L"alone.exe")
                          .done();
    const auto refs = [&](std::initializer_list<u32> pids) {
        std::vector<tw::ProcRef> r;
        for (const u32 pid : pids)
            r.push_back(snap->find(pid)->ref());
        return r;
    };
    const auto pids = [](const ActionPlan& plan) {
        std::vector<u32> p;
        for (const ActionTarget& t : plan.targets)
            p.push_back(t.ref.pid);
        return p;
    };
    const ActionPlan tree = planAction(*snap, refs({100}), true);
    // newest first
    CHECK((pids(tree) == std::vector<u32>{300, 200, 100}) && tree.critical() == 1 && !tree.includesSelf &&
          !tree.includesWatcher);
    CHECK((pids(planAction(*snap, refs({100, 400}), false)) == std::vector<u32>{400, 100}));
    std::vector<tw::ProcRef> old = refs({400});
    old.push_back(tw::ProcRef(100, 5));    // the number belongs to another process now
    old.push_back(tw::ProcRef(9999, 5));   // it has gone
    CHECK((pids(planAction(*snap, old, true)) == std::vector<u32>{400}) && planAction(*snap, {}, true).targets.empty());
    const auto withSelf =
        Sample().add(100, 0, 50, L"shell.exe").add(GetCurrentProcessId(), 100, 40, L"this.exe").done();
    const ActionPlan self = planAction(*withSelf, {withSelf->find(100)->ref()}, true);
    CHECK(self.includesSelf && self.targets.size() == 2);

    // Who agreed to one plan has agreed to another only if that one is no worse.
    const ActionPlan harmless = planAction(*snap, refs({100, 200}), false);
    CHECK(tree.covers(harmless) && tree.covers(tree) && !harmless.covers(tree) &&
          harmless.covers(planAction(*snap, refs({400}), false)) && !harmless.covers(self) && self.covers(harmless));

    EndRequest request;
    const Question bad = endQuestion(request, tree), one = endQuestion(request, planAction(*snap, refs({400}), false)),
                   alone = endQuestion(request, planAction(*snap, refs({300}), false));
    const auto says = [](const std::wstring& text, const wchar_t* part) {
        return text.find(part) != std::wstring::npos;
    };
    expect(says(bad.text, L"1 of these 3") && says(bad.text, L"csrss.exe (PID 300)") && says(bad.yes, L"3"),
           L"a question about several names the critical one", bad.text);
    expect(says(one.text, L"alone.exe (PID 400)") && !says(one.text, L"critical"), L"a question about one program",
           one.text);
    expect(says(alone.text, L"csrss.exe (PID 300) is critical to Windows"), L"a question about a critical process",
           alone.text);
    Sample crowd;
    for (u32 i = 1; i <= 100; ++i)
        crowd.add(i * 4, 0, 200.0 - i, L"many.exe",
                  i == 100 ? std::function<void(ProcIdentity&, ProcRow&)>(critical) : nullptr);
    const auto all = crowd.done();
    std::vector<tw::ProcRef> everyone;
    for (const ProcRow& r : all->procs)
        everyone.push_back(r.ref());
    const std::wstring listed = listedTargets(planAction(*all, everyone, false).targets);
    expect(says(listed, L"(PID 400)") && says(listed, L"92 more") && listed.find(L"PID 400") < listed.find(L"(PID 4)"),
           L"a hundred of them: the critical one first, the rest counted", listed);
}

// ---------------------------------------------------------------- words, keys, rows
void testWords() {
    const auto words = [](std::wstring_view typed) {
        std::wstring s;
        for (const FilterWord& w : app::filterWords(typed))
            s += (w.exclude ? L"-[" : L"[") + w.text +
                 (w.firstQuoted == FilterWord::kNotQuoted ? L"]" : format(L"]%zu", w.firstQuoted));
        return s;
    };
    const std::pair<const wchar_t*, const wchar_t*> cases[] = {{L"", L""},
                                                               {L"   ", L""},
                                                               {L"one", L"[one]"},
                                                               {L"  one   two ", L"[one][two]"},
                                                               {L"-", L""},
                                                               {L"!", L""},
                                                               {L"-one", L"-[one]"},
                                                               {L"!x", L"-[x]"},
                                                               {L"\"-k\"", L"[-k]0"},
                                                               {L"-\"two words\"", L"-[two words]0"},
                                                               {L"name:\"a b\"", L"[name:a b]5"},
                                                               {L"\"open quote", L"[open quote]0"},
                                                               {L"\"\"", L""},
                                                               {L"--type=x", L"[--type=x]"},
                                                               {L"--", L"[--]"},
                                                               {L"-!x", L"-[!x]"},
                                                               {L"a-b", L"[a-b]"},
                                                               {L"a\"b c\"d", L"[ab cd]1"},
                                                               {L"- x", L"[x]"}};
    for (const auto& [typed, wanted] : cases)
        expect(words(typed) == wanted, std::wstring(L"words of: ") + typed, words(typed));
    for (const wchar_t* value : {L"a b", L"-k netsvcs", L"C:\\Program Files\\x.exe"})
        CHECK(words(app::quotedWord(value)) == L"[" + std::wstring(value) + L"]0");
    CHECK(app::quotedWord(L"a \"longer piece\" b") == L"\"longer piece\"" && app::quotedWord(L"") == L"\"\"");
    CHECK(textKey(L"Spooler") == textKey(L"SPOOLER") && textKey(L"\u00C4") == textKey(L"\u00E4") &&
          textKey(L"a") != textKey(L"b") && textKey(L"") != textKey(L"a"));
}

enum class Col { Name, Size };
void testGrid() {
    std::map<std::wstring, std::wstring> saved;
    GridHost host;
    host.rowHeight = [] {
        return 26.f;
    };
    host.readLayout = [&](const std::wstring& key) {
        return saved[key];
    };
    host.writeLayout = [&](const std::wstring& key, const std::wstring& layout) {
        saved[key] = layout;
    };
    const auto row = [](u64 key, const wchar_t* name, double size) {
        GridRow r;
        r.key = key;
        setCell(r, Col::Name, name);
        setCell(r, Col::Size, format(L"%g MB", size), size);
        return r;
    };
    const auto names = [](const Grid& g) {
        std::wstring s;
        for (int i = 0; i < g.shown(); ++i)
            s += g.rowAt(i)->cells[0] + L" ";
        return s;
    };
    Grid g(host);
    g.setBounds({0, 0, 500, 300});
    g.setColumns({gridColumn(0, L"Name", 200), gridColumn(1, L"Size", 80, ui::Align::Right, true)});
    g.initialSort(0);
    g.keepLayout(L"columns");
    g.setEmptyText(L"No rows", L"None match");
    g.setRows({});
    CHECK(g.table->emptyText == L"No rows" && g.shown() == 0);

    // Rows that were given one key: each can be selected on its own, and the first has kept its key.
    for (const int n : {2, 3}) {
        std::vector<GridRow> twins;
        for (int i = 0; i < n; ++i)
            twins.push_back(row(5, i ? L"twin" : L"first", i));
        twins.push_back(row(5 + 0x9E3779B97F4A7C15ull, L"unlucky", 9));   // (a key that a twin would get)
        for (int again = 0; again < 2; ++again) {
            g.setRows(twins);
            g.table->selectAll();
            CHECK(g.shown() == n + 1 && g.selected().size() == static_cast<size_t>(n + 1) && g.rowOfKey(5) == 0 &&
                  g.rowAt(0)->cells[0] == L"first");
        }
        g.table->selectRow(1);
        const u64 key = g.rowKey(1);
        g.setRows(twins);
        // the same rows again: the selection stays where it was
        CHECK(g.single() && g.single()->key == key && g.focused() == g.single());
    }
    g.setRows({row(1, L"beta", 10), row(2, L"alpha", 9), row(3, L"Gamma", 100)});
    CHECK(names(g) == L"alpha beta Gamma " && g.single() == nullptr);
    g.table->sortColumn = 1;
    g.table->sortDescending = true;
    g.sortBy(1, true);
    CHECK(names(g) == L"Gamma beta alpha ");   // by the number, not by its text
    std::vector<GridRow> mixed{row(1, L"beta", 10), row(2, L"alpha", 9),
                               row(3, L"Gamma", std::numeric_limits<double>::quiet_NaN())};
    g.setRows(mixed);
    CHECK(names(g) == L"beta alpha Gamma ");
    g.setFilter(L"a -gam");
    CHECK(names(g) == L"beta alpha " && g.total() == 3);
    g.setFilter(L"mb 10");
    CHECK(names(g) == L"beta ");
    g.table->setColumnVisible(1, false);   // what is not on the screen is not found
    CHECK(g.shown() == 0 && g.table->emptyText == L"None match" &&
          saved[L"columns"].find(L"1:80:0") != std::wstring::npos);
    Grid second(host);
    second.setColumns({gridColumn(0, L"Name", 200), gridColumn(1, L"Size", 80)});
    second.keepLayout(L"columns");
    CHECK(!second.table->column(1)->visible && second.table->sortColumn == 1);
    GridRow r;
    r.style(3).heat = 1;
    r.style(3).ink = Ink::Good;
    CHECK(r.styles.size() == 1 && r.styles[0].heat == 1);
}

// ---------------------------------------------------------------- time ranges
void testRanges() {
    const auto offered = [](float interval) {
        std::wstring s;
        for (const TimeRange& r : timeRanges(interval, 3600))
            s += format(L"%d:%s ", r.choice, r.label.c_str());
        return s;
    };
    CHECK(offered(1) == L"0:1 min 1:5 min 2:15 min 3:1 hour " && offered(10) == offered(1));
    CHECK(offered(0.5f) == L"0:1 min 1:5 min 2:15 min 3:30 min ");
    CHECK(offered(0.25f) == L"0:1 min 1:5 min 2:15 min ");   // there is no more
    CHECK(offered(60) == L"1:5 min 2:15 min 3:1 hour ");     // one value is no graph
    CHECK(allTimeRanges().size() == kTimeRanges && timeRangeOptions(allTimeRanges()).size() == kTimeRanges);
    for (const float interval : {0.05f, 0.25f, 0.5f, 1.f, 2.f, 5.f, 10.f, 60.f, 600.f, 3600.f})
        for (const size_t capacity : {size_t(10), size_t(3600), size_t(100000)}) {
            const std::vector<TimeRange> ranges = timeRanges(interval, capacity);
            bool good = !ranges.empty();
            for (size_t i = 0; i < ranges.size(); ++i) {
                const size_t samples = timeRangeSamples(ranges[i], interval, capacity);
                good = good && samples >= 2 && samples <= capacity && (!i || ranges[i].seconds > ranges[i - 1].seconds);
            }
            for (int choice = -1; choice <= kTimeRanges; ++choice)
                good = good && timeRangeIndex(ranges, choice) >= 0 &&
                       timeRangeIndex(ranges, choice) < static_cast<int>(ranges.size());
            expect(good, format(L"ranges for %zu values, %g seconds apart", capacity, interval), offered(interval));
        }
    // A choice that is not offered at this speed: the nearest one is.
    CHECK(timeRangeIndex(timeRanges(60, 3600), 0) == 0 && timeRangeIndex(timeRanges(60, 3600), 2) == 1 &&
          timeRangeIndex(timeRanges(0.25f, 3600), 3) == 2 && timeRangeIndex({}, 3) == 0);
}

// ---------------------------------------------------------------- the history
void testHistory() {
    using tw::EndKind;
    const auto record = [](u32 pid, double startedAgo, double lived, const wchar_t* path, u64 parent = 0) {
        tw::ProcRecord r;
        r.pid = pid;
        r.start = kNow - static_cast<u64>(startedAgo * static_cast<double>(kSecond));
        r.id = tw::recordId(r.start, pid);
        r.path = path;
        r.name = tw::baseName(path);
        r.parentId = parent;
        if (lived >= 0) {
            r.endKind = EndKind::Exact;
            r.end = r.start + static_cast<u64>(lived * static_cast<double>(kSecond));
            r.hasExitCode = true;
            r.exitCode = pid;
        }
        return r;
    };
    std::vector<SharedRecord> all;
    const auto put = [&](tw::ProcRecord r) {
        all.push_back(std::make_shared<const tw::ProcRecord>(std::move(r)));
        return all.back()->id;
    };
    const u64 shell = put(record(100, 1000, -1, L"C:\\Windows\\explorer.exe"));
    tw::ProcRecord child = record(200, 500, 3, L"C:\\Windows\\System32\\cmd.exe", shell);
    child.ppid = 100;
    put(child);
    tw::ProcRecord unseen = record(300, 400, -1, L"C:\\a b\\cmd.exe");
    unseen.endKind = EndKind::NotSeen;
    unseen.ppid = 77;
    unseen.commandLine = L"cmd /c \"name:x\"";
    put(unseen);
    put(record(400, 300, 60, L"C:\\Tools\\Tool.exe", shell));

    const auto rows = [&](const std::wstring& typed, HistCol column = HistCol::Started, bool descending = true,
                          bool shortLived = false) {
        const HistoryList list =
            listHistory(all, TimelineFilter(typed), shortLived, HistoryOrder{column, descending}, kNow);
        std::wstring s;
        for (int i = 0; i < static_cast<int>(list.view.size()); ++i) {
            s += format(L"%u ", list.row(i).pid);
            if (list.rowOfId.at(list.row(i).id) != i || list.all.size() != 4 || !list.find(list.row(i).id))
                s += L"(not found by its number) ";
        }
        return s;
    };
    CHECK(rows(L"") == L"400 300 200 100 " && rows(L"", HistCol::Started, false) == L"100 200 300 400 ");
    CHECK(rows(L"name:cmd.exe") == L"300 200 " && rows(L"NAME:CMD.EXE") == L"300 200 " && rows(L"name:cmd").empty() &&
          rows(L"path:\"C:\\a b\\cmd.exe\"") == L"300 " && rows(L"name:cmd.exe system32") == L"200 ");
    CHECK(rows(TimelineFilter::forProgram(L"cmd.exe", L"")) == L"300 200 " &&
          rows(TimelineFilter::forProgram(L"cmd.exe", L"C:\\a b\\cmd.exe")) == L"300 ");
    CHECK(rows(TimelineFilter::forChildrenOf(shell)) == L"400 200 " &&
          TimelineFilter(TimelineFilter::forChildrenOf(shell)).parent() == shell &&
          rows(TimelineFilter::forChildrenOf(12345)).empty());
    // Not one of these: words like any other.
    CHECK(rows(L"\"name:x\"") == L"300 " && rows(L"parent:xyz").empty() && rows(L"parent:12345678901234567").empty() &&
          TimelineFilter(L"parent: name:").parent() == 0);
    // gone in less than ten seconds; one that nobody saw end is not known to be
    CHECK(rows(L"", HistCol::Started, true, true) == L"200 ");
    CHECK(rows(L"", HistCol::Lived, false) == L"300 200 400 100 ");   // nothing to show comes first
    CHECK(rows(L"", HistCol::Exit, false) == L"100 300 200 400 " &&
          rows(L"", HistCol::Process, false) == L"200 300 100 400 " &&
          rows(L"", HistCol::Process, true) == L"400 100 300 200 ");
    for (int c = 0; c <= static_cast<int>(HistCol::Command); ++c)
        CHECK(rows(L"", static_cast<HistCol>(c)).size() == 16);
    const HistoryList list = listHistory(all, TimelineFilter(L""), false, {}, kNow);
    CHECK(list.parentText(*all[1]) == L"explorer.exe (100)" && list.parentText(*all[2]) == L"(77) not recorded" &&
          list.parentText(*all[0]).empty() && !list.find(1));
    CHECK(exitText(*all[0]).empty() && exitText(*all[1]) == L"200" && !livedText(*all[2], kNow).empty() &&
          commandText(*all[0]) == all[0]->path);
    tw::ProcRecord crashed = *all[1];
    crashed.exitCode = 0xC0000005;
    CHECK(exitText(crashed) == L"0xC0000005" && !describeRecord(crashed, kNow).empty() &&
          !describeRecord(tw::ProcRecord{}, kNow).empty());
}

void testDays() {
    // Every hour of more than a year, changes of the clocks included: each belongs to one day, and
    // one day begins where the other ends.
    int wrong = 0;
    LocalDay day = localDayOf(kNow);
    CHECK(day.holds(kNow));
    for (u64 hour = 0; hour < 24 * 400; ++hour) {
        const u64 t = kNow + hour * 3600 * kSecond;
        const LocalDay now = localDayOf(t);
        const u64 hours = (now.end - now.begin) / (3600 * kSecond);
        wrong += !now.holds(t) || hours < 22 || hours > 26 || (now.begin != day.begin && now.begin != day.end);
        day = now;
    }
    expect(wrong == 0, L"9600 hours, each in its day", format(L"%d are not", wrong));
    const LocalDay none = localDayOf(~0ull);
    CHECK(none.begin == 0 && none.end == 0 && !none.holds(0) && !none.holds(~0ull));
    CHECK(timeText(kNow, day) != timeText(kNow, localDayOf(kNow)) &&
          timeText(kNow, localDayOf(kNow)) == tw::historyTime(kNow, false));
}

// ---------------------------------------------------------------- figures under the graphs
void testDetails() {
    DeviceDetails d;
    d.partsTitle = L"Memory composition";
    d.parts = {{L"In use", 6ull << 30, ui::Series::Blue},
               {L"Modified", 1ull << 20, ui::Series::Blue},
               {L"Standby", 5ull << 30, ui::Series::Blue},
               {L"Free", 5ull << 30, ui::Series::Blue, true}};
    for (const wchar_t* label : {L"In use", L"Available", L"Committed", L"Cached", L"Paged pool", L"Non-paged pool"})
        d.figure(label, L"12.3 GB");
    d.row();
    d.figure(L"Handles", L"123,456");
    for (const wchar_t* label : {L"Speed", L"Slots used", L"Form factor", L"Hardware reserved"})
        d.fact(label, L"3200 MT/s");
    d.fact(L"Not known", L"");
    CHECK(d.facts.size() == 4);
    DeviceDetails disk = d;
    disk.parts.clear();
    disk.volumes = {{L"C: System", 500ull << 30, 100ull << 30}, {L"D:", 0, 0}, {L"E: wrong", 5, 9}};

    ui::RenderContext graphics;
    for (const bool safe : {false, true}) {
        graphics.requestSafeGraphics(safe);
        constexpr int kW = 960, kH = 900;
        ui::Canvas c(ui::Canvas::Use::Picture, graphics);
        if (!c.attachBitmap(kW, kH, 1)) abandon(L"no picture could be made to draw in");
        DetailsPanel panel;
        float wide = 0;
        for (const float width : {900.f, 320.f}) {
            for (const DeviceDetails* details : {&d, &disk}) {
                const float height = panel.arrange(c, *details, width);
                CHECK(height > 0 && height < 860 && panel.arrange(c, *details, width) == height);
                c.begin(ui::Theme::darkTheme());
                c.fill(ui::Rect{0, 0, kW, kH}, ui::Color::hex(0x204060));
                const u32 paper = c.frame()[0];
                panel.paint(c, ui::Point{20, 20});
                c.end();
                int outside = 0, drawn = 0;
                for (int y = 0; y < kH; ++y)
                    for (int x = 0; x < kW; ++x) {
                        if (((c.frame()[y * kW + x] ^ paper) & 0xFFFFFF) == 0) continue;
                        ++drawn;
                        outside += y < 19 || static_cast<float>(y) > 21 + height || x < 19 || (width == 900 && x > 921);
                    }
                expect(outside == 0 && drawn > 500 && c.clipFaults() == 0,
                       format(L"details in a pane %g wide stay in their place", width),
                       format(L"%d pixels outside", outside));
                if (details != &d) continue;
                if (width == 900)
                    wide = height;
                else
                    expect(height > wide, L"what does not fit beside each other goes below",
                           format(L"%g high when narrow, %g when wide", height, wide));
            }
        }
        for (const float width : {0.f, 1.f, 60.f, 100000.f})
            CHECK(std::isfinite(panel.arrange(c, d, width)) && std::isfinite(panel.arrange(c, disk, width)));
        CHECK(panel.arrange(c, DeviceDetails{}, 900) == 0);
        panel.paint(c, ui::Point{0, 0});
    }
}

// ---------------------------------------------------------------- one graph for each logical processor
void testCells() {
    constexpr float kHair = 0.01f;   // (what may be lost in adding up fractions)
    const ui::Rect large{10, 20, 1200, 800};
    size_t wrong = 0;
    std::wstring which;
    for (const ui::Rect& area : {large, ui::Rect{10, 20, 400, 180}, ui::Rect{5, 5, 100, 45}})
        for (const int count : {1, 4, 16, 36, 64, 256})
            for (const int topRow : {-5, 0, 3, 1000}) {
                const CellGrid g = arrangeCells(area, count, topRow);
                const int lastTop = g.rows - g.rowsShown;
                bool good = g.cells.size() == static_cast<size_t>(count) && g.rowsShown >= 1 && lastTop >= 0;
                good = good && g.topRow == std::clamp(topRow, 0, lastTop) && g.scrolled == (lastTop > 0);
                // The scroll bar is there when it is needed, and keeps to the right edge.
                good = good && g.scrollBar.empty() == !g.scrolled;
                const float right = g.scrolled ? g.scrollBar.x : area.r();
                std::vector<ui::Rect> seen;
                for (const ui::Rect& cell : g.cells)
                    if (!cell.empty()) seen.push_back(cell);
                good = good && !seen.empty();
                for (size_t i = 0; i < seen.size(); ++i) {
                    const ui::Rect& a = seen[i];
                    good = good && a.x >= area.x - kHair && a.r() <= right + kHair;
                    good = good && a.y >= area.y - kHair && a.b() <= area.b() + kHair;
                    good = good && a.w >= CellGrid::kLeastWidth - kHair && a.h >= CellGrid::kLeastHeight - kHair;
                    for (size_t j = 0; j < i; ++j)
                        good = good && !a.inset(kHair).intersects(seen[j].inset(kHair));
                    if (!i) continue;
                    // From left to right, and then down.
                    const ui::Rect& before = seen[i - 1];
                    good = good && (a.y == before.y ? a.x > before.x : a.y > before.y && a.x == area.x);
                }
                if (good) continue;
                ++wrong;
                which += format(L"%d in %g x %g from row %d; ", count, area.w, area.h, topRow);
            }
    expect(wrong == 0, L"every graph on the screen lies in the pane, large enough, beside the others", which);

    const auto rows = [&](int count) {
        return arrangeCells(large, count, 0).rows;
    };
    CHECK(rows(1) == 1 && rows(4) == 2 && rows(16) == 4 && rows(36) == 6 && rows(64) == 8);
    // 14 columns are the most that fit, and 16 rows: 256 graphs take 19 rows, the last of them with 4.
    const auto onScreen = [&](int topRow) {
        const CellGrid g = arrangeCells(large, 256, topRow);
        return std::count_if(g.cells.begin(), g.cells.end(), [](const ui::Rect& r) { return !r.empty(); });
    };
    const CellGrid many = arrangeCells(large, 256, 1000);
    expect(many.rows == 19 && many.rowsShown == 16 && many.topRow == 3, L"256 graphs, a screenful at a time",
           format(L"%d rows, %d of them on the screen, from %d", many.rows, many.rowsShown, many.topRow));
    CHECK(onScreen(0) == 16 * 14 && onScreen(1000) == 15 * 14 + 4);

    // Nothing to arrange, and no room for it.
    for (const int count : {0, -1}) {
        const CellGrid none = arrangeCells(large, count, 0);
        CHECK(none.cells.empty() && none.rows == 0);
    }
    CHECK(arrangeCells(ui::Rect{}, 64, 5).cells.size() == 64);
}

// ---------------------------------------------------------------- endpoints that come and go
void testEndpoints() {
    using tw::Connection;
    EndpointWatch watch;
    EndpointWatch::Look look;
    look.now = 100;
    look.highlightSecs = 4;
    look.refreshMs = 1000;   // (so a break is more than 5 seconds: what is marked for 4 seconds, and one more)
    const auto listening = [](tw::u16 port) {
        Connection c;
        c.pid = 40u + port;
        c.localPort = port;
        c.state = Connection::kListen;
        return c;
    };
    // The table `after` seconds later, with a listening socket on each of these ports. What is known then: the
    // ports, "@<time>" behind one that is new, and those that have gone with a dash.
    const auto lookAgain = [&](double after, std::initializer_list<tw::u16> ports) {
        std::vector<Connection> table;
        for (const tw::u16 port : ports)
            table.push_back(listening(port));
        look.now += after;
        watch.track(table, look, [](u32 pid) { return format(L"process %u", pid); });
        std::wstring s;
        for (const EndpointWatch::Endpoint& e : watch.endpoints()) {
            const bool isNew = e.firstSeen != EndpointWatch::kBeforeWeLooked;
            s += std::to_wstring(e.c.localPort) + (isNew ? format(L"@%g ", e.firstSeen) : L" ");
        }
        for (const EndpointWatch::Gone& g : watch.gone())
            s += format(L"-%d@%g ", g.e.c.localPort, g.at);
        return s;
    };
    const auto sees = [&](double after, std::initializer_list<tw::u16> ports, const wchar_t* wanted,
                          const wchar_t* what) {
        const std::wstring found = lookAgain(after, ports);
        expect(found == wanted, what, found);
    };

    sees(0, {80, 443}, L"80 443 ", L"what is there at the first look is not new");
    CHECK(watch.endpoints()[1].process == L"process 483");
    sees(1, {80, 25}, L"80 25@101 -443@101 ", L"one has come and one has gone");
    sees(2, {80, 25, 443}, L"80 25@101 443@103 -443@101 ",
         L"closed and open again: it is new, and the old one still listed");
    sees(3, {80, 25, 443}, L"80 25@101 443@103 ", L"what has gone is listed for as long as it is marked");
    sees(5, {80, 25, 443}, L"80 25@101 443@103 ", L"the next look came late, and not too late");
    sees(5.5, {80, 443, 22}, L"80 443 22 ", L"after a break in time nothing is new, and nothing has just gone");

    // A table with rows missing: what is not in it has not gone, and is nothing new when it is back.
    look.complete = false;
    sees(1, {80}, L"80 ", L"a table that is not complete");
    look.complete = true;
    sees(1, {80, 443}, L"80 443 ", L"the complete one after it");
    sees(1, {80}, L"80 -443@119.5 ", L"and the one after that: from here on it is known again");

    watch.pause();
    sees(1, {80, 25}, L"80 25 ", L"after a pause");
    look.onShow = false;
    sees(1, {80}, L"80 -25@121.5 ", L"the last look before the page is left");
    look.onShow = true;
    sees(1, {80, 22}, L"80 22 ", L"the first one when it is back");

    // Nothing is marked: what has gone is not kept, and a break is measured by the update speed alone.
    look.highlightSecs = 0;
    sees(1, {80, 25}, L"80 25@123.5 ", L"with marking switched off");
    look.refreshMs = 10000;
    sees(20, {80, 25, 22}, L"80 25@123.5 22@143.5 ", L"at a slow update speed a look 20 seconds later is the next one");

    // The state of a connection changes while it lives; its process and its port do not.
    Connection busy = listening(80);
    busy.state = 5;
    Connection taken = listening(25);
    taken.pid = 7;
    look.now += 1;
    look.highlightSecs = 4;
    watch.track({busy, taken}, look, [](u32) { return std::wstring(); });
    if (!CHECK(watch.endpoints().size() == 2 && watch.gone().size() == 2)) return;
    CHECK(watch.endpoints()[0].firstSeen == EndpointWatch::kBeforeWeLooked);
    CHECK(watch.endpoints()[1].firstSeen == look.now);
}

// ---------------------------------------------------------------- work in the background
// Does the work where it is asked for, on the spot, and keeps what is for the window's thread until the test
// lets it through: everything happens in one order, on one thread.
class OnTheSpot final : public Executor {
public:
    bool threads = true;   // there is a thread to be had
    bool window = true;    // there is a window
    bool over = false;     // the program is ending
    std::vector<std::string> failures;

    bool run(std::function<void()> work) override {
        if (threads) work();
        return threads;
    }
    std::unique_ptr<WorkLane> lane(const wchar_t*) override { return std::make_unique<SpotLane>(); }
    bool ending() const override { return over; }
    bool onWindowThread(std::function<void()> call) override {
        if (window) calls_.push_back(std::move(call));
        return window;
    }
    void failed(const char* what) noexcept override { failures.emplace_back(what); }

    // What the message loop does. Returns how many calls there were.
    int letThrough() {
        int n = 0;
        for (; !calls_.empty(); ++n) {
            const std::function<void()> call = std::move(calls_.front());
            calls_.erase(calls_.begin());
            call();
        }
        return n;
    }

private:
    class SpotLane final : public WorkLane {
    public:
        bool post(std::function<void()> job, Finished finished) override {
            return postLatest(0, std::move(job), std::move(finished));
        }
        bool postLatest(int, std::function<void()> job, Finished finished) override {
            if (!closed_) job();
            if (finished) finished(closed_ ? Outcome::Refused : Outcome::Done);
            return !closed_;
        }
        void shutdown(u32) override { closed_ = true; }

    private:
        bool closed_ = false;
    };
    std::vector<std::function<void()>> calls_;
};

// Writes down who heard of which result: "a=7 ", or "a=none " for the null pointer.
struct Heard {
    std::wstring all;
    auto by(const wchar_t* who) {
        return [this, who](const int* result) {
            all += who + (result ? format(L"=%d ", *result) : L"=none ");
        };
    }
    // What has been written since the last time.
    std::wstring take() { return std::exchange(all, {}); }
};

void testBackground() {
    const auto exec = std::make_shared<OnTheSpot>();
    auto work = std::make_unique<Background>(exec);
    Heard heard;
    int worked = 0;
    work->run([&worked] { return ++worked; }, heard.by(L"a"));
    CHECK(worked == 1 && heard.all.empty());   // never from inside the call that started the work
    CHECK(exec->letThrough() == 1 && heard.take() == L"a=1 ");

    exec->threads = false;
    work->run([&worked] { return ++worked; }, heard.by(L"b"));
    CHECK(worked == 1 && heard.all.empty() && exec->letThrough() == 1 && heard.take() == L"b=none ");
    exec->threads = true;

    volatile bool fails = true;   // (volatile, or the compiler sees that nothing comes after it and says so)
    const auto wrong = [&fails] {
        if (fails) throw std::runtime_error("on purpose");
        return 0;
    };
    const auto starved = [&fails] {
        if (fails) throw std::bad_alloc();
        return 0;
    };
    work->run(wrong, heard.by(L"c"));
    work->run(starved, heard.by(L"d"));
    CHECK(exec->letThrough() == 2 && heard.take() == L"c=none d=none ");
    // (Running out of memory is no fault to report.)
    CHECK(exec->failures.size() == 1 && exec->failures[0] == "on purpose");

    // For a widget: when it has gone, nobody hears.
    const auto alive = std::make_shared<bool>(true);
    work->run(alive, [] { return 1; }, heard.by(L"e"));
    CHECK(exec->letThrough() == 1 && heard.take() == L"e=1 ");
    work->run(alive, [] { return 2; }, heard.by(L"f"));
    *alive = false;
    CHECK(exec->letThrough() == 1 && heard.take().empty());

    // On a lane of its own, as long as that takes work.
    *alive = true;
    const std::unique_ptr<WorkLane> lane = work->lane(L"TaskWardenTest lane");
    work->run(*lane, alive, [] { return 3; }, heard.by(L"g"));
    lane->shutdown(0);
    work->run(*lane, alive, [&worked] { return ++worked; }, heard.by(L"h"));
    CHECK(worked == 1 && exec->letThrough() == 2 && heard.take() == L"g=3 h=none ");

    exec->window = false;
    work->run([] { return 4; }, heard.by(L"i"));
    exec->window = true;
    CHECK(exec->letThrough() == 0 && heard.take().empty());

    // Gone before the result is there: with it goes whatever those who waited held on to, on this thread.
    const auto held = std::make_shared<int>(0);
    work->run([] { return 5; }, [held, then = heard.by(L"j")](const int* result) mutable { then(result); });
    CHECK(held.use_count() == 2);
    work.reset();
    CHECK(held.use_count() == 1 && exec->letThrough() == 1 && heard.take().empty());
}

void testLatestTask() {
    using Stop = LatestTask::Stop;
    const auto exec = std::make_shared<OnTheSpot>();
    Background by(exec);
    Heard heard;
    {
        LatestTask task;
        const auto start = [&](int result, const wchar_t* who) {
            task.start(by, 0, [result](const Stop& stop) { return stop() ? -1 : result; }, heard.by(who));
        };
        CHECK(!task.busy());
        start(1, L"a");
        CHECK(task.busy() && heard.all.empty() && exec->letThrough() == 1 && heard.take() == L"a=1 " && !task.busy());

        // Something else was asked for before the result was there.
        start(2, L"b");
        start(3, L"c");
        CHECK(exec->letThrough() == 2 && heard.take() == L"c=3 " && !task.busy());

        // ... and while the work was still going on: it is told to give up, and the next begins when it has.
        std::wstring order;
        const auto next = [&order](const Stop& stop) {
            order += stop() ? L"next, stopped" : L"next";
            return 5;
        };
        const auto first = [&](const Stop& stop) {
            order += stop() ? L"stopped too early; " : L"";
            task.start(by, 0, next, heard.by(L"e"));
            order += stop() ? L"stopped; " : L"not stopped; ";
            return 4;
        };
        task.start(by, 0, first, heard.by(L"d"));
        expect(order == L"stopped; next", L"one after the other, the first told to stop", order);
        CHECK(exec->letThrough() == 2 && heard.take() == L"e=5 " && !task.busy());

        start(6, L"f");
        task.cancel();
        CHECK(!task.busy() && exec->letThrough() == 1 && heard.take().empty());

        exec->over = true;   // the program is ending: whoever asks is told to stop
        start(7, L"g");
        exec->over = false;
        CHECK(exec->letThrough() == 1 && heard.take() == L"g=-1 ");

        // Without a thread that is said, and the next request finds the way free.
        exec->threads = false;
        start(8, L"h");
        exec->threads = true;
        CHECK(task.busy() && heard.all.empty());
        CHECK(exec->letThrough() == 1 && heard.take() == L"h=none " && !task.busy());
        start(9, L"i");
        CHECK(exec->letThrough() == 1 && heard.take() == L"i=9 ");

        volatile bool fails = true;   // (as in testBackground)
        const auto wrong = [&fails](const Stop&) {
            if (fails) throw std::runtime_error("on purpose");
            return 0;
        };
        task.start(by, 0, wrong, heard.by(L"j"));
        CHECK(exec->letThrough() == 1 && heard.take() == L"j=none " && !task.busy() && exec->failures.size() == 1);

        start(10, L"k");
    }
    CHECK(exec->letThrough() == 1 && heard.take().empty());   // the task has gone, and nobody waits any more
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"views_test",
                    {{L"relations", L"who started whom, and who has gone", testRelations},
                     {L"filter", L"the filter of the Processes page", testFilter},
                     {L"tree", L"processes as a tree", testTree},
                     {L"groups", L"processes by name and by user", testGroups},
                     {L"sorting", L"the order of the rows", testSorting},
                     {L"columns", L"what the columns say", testColumns},
                     {L"plans", L"what an action would be done to, and what is asked before", testPlans},
                     {L"words", L"filter boxes and row keys", testWords},
                     {L"grid", L"lists of rows made of text", testGrid},
                     {L"ranges", L"the time ranges of graphs", testRanges},
                     {L"history", L"the timeline of the History page", testHistory},
                     {L"days", L"local days", testDays},
                     {L"details", L"the figures under the graphs", testDetails},
                     {L"cells", L"one graph for each logical processor", testCells},
                     {L"endpoints", L"which endpoints are new, and which have gone", testEndpoints},
                     {L"background", L"work in the background, and who hears of it", testBackground},
                     {L"latest", L"work of which only the latest request matters", testLatestTask}});
}
