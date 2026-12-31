// Which process a person means by a number, a name or a pattern.
#include "cli/cli.h"

namespace tw::cli {

std::shared_ptr<const Snapshot> lookOnce(u32 watchMs, bool gpu) {
    Sampler sampler;
    sampler.setGpuEnabled(gpu);
    auto snap = sampler.sampleOnce(watchMs);
    if (snap->valid) return snap;
    err(L"Windows gave no list of the processes (it may be out of memory)");
    return nullptr;
}

Target findTarget(const std::wstring& what, u32 watchMs, bool gpu) {
    Target t;
    t.snap = lookOnce(watchMs, gpu);
    if (!t.snap) return t;
    const std::vector<const ProcRow*> found = resolveTargets(*t.snap, what);
    if (found.empty()) {
        err(L"no process matches '" + what + L"'");
    } else if (found.size() > 1) {
        err(format(L"'%s' matches %zu processes; use a PID:", what.c_str(), found.size()));
        for (const ProcRow* p : found)
            errLine(format(L"  %7u  ", p->id->pid) + (p->id->commandLine.empty() ? p->id->name : p->id->commandLine));
    } else {
        t.row = found[0];
    }
    return t;
}

}   // namespace tw::cli
