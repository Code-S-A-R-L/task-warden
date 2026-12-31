// tw sys, taskbar, window-at and version: the machine, what is on its screen, and this program on it.
#include "cli/cli.h"

#include "core/buildinfo.h"
#include "core/hardening.h"
#include "core/install.h"
#include "core/product.h"
#include "core/taskbar.h"

namespace tw::cli {
namespace {

std::wstring systemAsJson(const SystemStats& s, const ProcTotals& totals) {
    const SystemInfo& i = *s.info;
    const std::wstring cpu = JsonObject()
                                 .text(L"name", i.cpuName)
                                 .number(L"usage", s.cpu.usage)
                                 .number(L"kernel", s.cpu.kernel)
                                 .number(L"mhz", s.cpu.currentMHz)
                                 .number(L"cores", i.cores)
                                 .number(L"logical", i.logical)
                                 .number(L"processes", totals.processes)
                                 .number(L"threads", totals.threads)
                                 .number(L"handles", totals.handles)
                                 .done();
    const std::wstring memory = JsonObject()
                                    .number(L"total", (double)s.mem.total)
                                    .number(L"used", (double)s.mem.used)
                                    .number(L"available", (double)s.mem.available)
                                    .number(L"commitUsed", (double)s.mem.commitUsed)
                                    .number(L"commitLimit", (double)s.mem.commitLimit)
                                    .number(L"cached", (double)s.mem.cached)
                                    .done();
    std::vector<std::wstring> disks, networks, gpus;
    for (const DiskStats& d : s.disks)
        disks.push_back(JsonObject()
                            .number(L"index", d.index)
                            .text(L"model", d.model)
                            .text(L"type", d.kind)
                            .number(L"size", (double)d.size)
                            .number(L"activePct", d.activePct)
                            .number(L"readBps", d.readBps)
                            .number(L"writeBps", d.writeBps)
                            .done());
    for (const NetStats& n : s.nets)
        networks.push_back(JsonObject()
                               .text(L"name", n.name)
                               .text(L"type", n.kind)
                               .text(L"ipv4", n.ipv4)
                               .number(L"sendBps", n.sendBps)
                               .number(L"recvBps", n.recvBps)
                               .done());
    for (const GpuStats& g : s.gpus)
        gpus.push_back(JsonObject()
                           .text(L"name", g.name)
                           .number(L"usage", g.usage)
                           .number(L"dedicatedUsed", (double)g.dedicatedUsed)
                           .number(L"dedicatedTotal", (double)g.dedicatedTotal)
                           .number(L"temperatureC", g.temperatureC)
                           .done());
    const std::wstring all = JsonObject()
                                 .text(L"machine", i.machineName)
                                 .text(L"os", i.osName + L" " + i.osVersion)
                                 .number(L"uptimeSeconds", (double)s.cpu.uptimeSec)
                                 .json(L"cpu", cpu)
                                 .json(L"memory", memory)
                                 .json(L"disks", jsonList(disks))
                                 .json(L"network", jsonList(networks))
                                 .json(L"gpus", jsonList(gpus))
                                 .done();
    return all + L"\n";
}

std::wstring systemAsText(const SystemStats& s, const ProcTotals& totals) {
    const SystemInfo& i = *s.info;
    std::wstring text;
    auto titled = [&](const std::wstring& title, const std::wstring& rest) {
        text += bold(safe(title)) + safe(rest) + L"\n";
    };
    auto line = [&](const std::wstring& rest) {
        text += L"         " + safe(rest) + L"\n";
    };

    titled(i.machineName + L"  \u2022  " + i.osName + L" " + i.osVersion, L"");
    text += L"Up " + fmtDuration(s.cpu.uptimeSec) + L"\n\n";

    titled(L"CPU      ", i.cpuName);
    std::wstring load = meter(s.cpu.usage, 24) + L" " + fmtPercent(s.cpu.usage) + L" (" + fmtPercent(s.cpu.kernel) +
                        L" kernel)   " + fmtFrequency(s.cpu.currentMHz);
    load += format(L"   %u cores, %u logical", i.cores, i.logical);
    if (i.performanceCores) load += format(L" (%uP + %uE)", i.performanceCores, i.efficiencyCores);
    line(load);
    std::wstring counts = format(L"%u processes, %u threads, %s handles", totals.processes, totals.threads,
                                 fmtCount(totals.handles).c_str());
    counts += L"   L1 " + fmtBytes(i.l1Cache) + L"  L2 " + fmtBytes(i.l2Cache) + L"  L3 " + fmtBytes(i.l3Cache);
    line(counts);
    text += L"\n";

    std::wstring use = meter(s.mem.usedPct, 24) + L" " + fmtPercent(s.mem.usedPct, 0) + L"   ";
    use += fmtBytes(s.mem.used) + L" of " + fmtBytes(s.mem.total) + L" in use, " + fmtBytes(s.mem.available) +
           L" available";
    titled(L"Memory   ", use);
    std::wstring commit = L"committed " + fmtBytes(s.mem.commitUsed) + L" of " + fmtBytes(s.mem.commitLimit);
    commit += L"   cached " + fmtBytes(s.mem.cached) + (s.mem.pageListsExact ? L"" : L" (estimated)") +
              L"   compressed " + fmtBytes(totals.compressed);
    if (i.memorySlotsTotal)
        commit += format(L"   %s %u MHz, %u of %u slots", i.memoryType.c_str(), i.memorySpeedMHz, i.memorySlotsUsed,
                         i.memorySlotsTotal);
    line(commit);
    text += L"\n";

    for (const DiskStats& d : s.disks) {
        titled(format(L"Disk %u   ", d.index),
               d.model + L"  [" + d.kind + L" " + d.bus + L", " + fmtBytes(d.size) + L"]");
        line(L"active " + fmtPercent(d.activePct, 0) + L"   read " + fmtRate(d.readBps) + L"   write " +
             fmtRate(d.writeBps) + L"   response " + fmtNumber(d.responseMs, 1) + L" ms");
        for (const VolumeInfo& v : d.volumes) {
            constexpr int kPercentWidth = 4;   // "100%"
            const float usedPct = v.total ? (float)(100.0 * (double)(v.total - v.free) / (double)v.total) : 0.f;
            line(v.letter + L" " + meter(usedPct, 16) + L" " + fit(fmtPercent(usedPct, 0), kPercentWidth, true) +
                 L"   " + fmtBytes(v.free) + L" free of " + fmtBytes(v.total) + L"   " + v.fileSystem + L" " + v.label);
        }
    }
    text += L"\n";

    for (const NetStats& n : s.nets) {
        titled(L"Network  ", n.name + L"  [" + n.kind + L"]  " + n.description);
        line((n.ipv4.empty() ? n.ipv6 : n.ipv4) + L"   \u2193 " + fmtBitRate(n.recvBps * 8) + L"   \u2191 " +
             fmtBitRate(n.sendBps * 8) + L"   link " + fmtBitRate((double)n.linkSpeedBps));
    }
    text += L"\n";

    for (const GpuStats& g : s.gpus) {
        titled(L"GPU      ", g.name);
        std::wstring gpu = meter(g.usage, 24) + L" " + fmtPercent(g.usage, 0) + L"   memory " +
                           fmtBytes(g.dedicatedUsed) + L" of " + fmtBytes(g.dedicatedTotal);
        if (g.temperatureC >= 0) gpu += format(L"   %.0f \u00B0C", g.temperatureC);
        line(gpu);
    }
    if (const BatteryStats& b = s.battery; b.present) {
        // (not every battery says)
        std::wstring charge = b.percent < 0 ? std::wstring(L"charge unknown") : format(L"%d%%", b.percent);
        charge += std::wstring(L"   ") + (b.charging ? L"charging" : b.onAc ? L"plugged in" : L"on battery");
        if (b.designCapacityMwh && b.fullChargeCapacityMwh)
            charge +=
                L"   health " + fmtPercent(std::min(100.0, 100.0 * b.fullChargeCapacityMwh / b.designCapacityMwh), 0);
        text += L"\n";
        titled(L"Battery  ", charge);
    }
    return text;
}

}   // namespace

Exit cmdSys(const Args& a) {
    const auto snap = lookOnce(kSystemMs, true);
    if (!snap) return Exit::Failed;
    out(a.has(L"json") ? systemAsJson(snap->sys, snap->totals) : systemAsText(snap->sys, snap->totals));
    return Exit::Ok;
}

// Where the taskbar is and where its buttons end: what the taskbar readout goes by.
Exit cmdTaskbar(const Args&) {
    const TaskbarPlace p = locateTaskbar();
    if (!p.found) {
        err(L"no taskbar was found (Explorer is not running, or its notification area could not be located)");
        return Exit::Failed;
    }
    out(format(L"taskbar            %ld,%ld - %ld,%ld  (%s, %u dpi, %s)\n", p.barRect.left, p.barRect.top,
               p.barRect.right, p.barRect.bottom, p.horizontal ? L"horizontal" : L"vertical", p.dpi,
               taskbarIsLight(p.bar) ? L"light" : L"dark"));
    out(format(L"notification area  %ld,%ld - %ld,%ld\n", p.trayRect.left, p.trayRect.top, p.trayRect.right,
               p.trayRect.bottom));
    constexpr LONG kReadoutWidth = 160;   // about what the readout takes, just left of the notification area
    const RECT beside{p.trayRect.left - kReadoutWidth, p.barRect.top, p.trayRect.left, p.barRect.bottom};
    out(format(L"on screen          %s\n", p.onScreen ? L"yes" : L"no (hidden by auto-hide)"));
    out(format(L"covered            %s\n",
               taskbarCoveredAt(p.bar, beside, nullptr) ? L"yes (a full-screen program has the screen)" : L"no"));
    LONG end = 0;
    const double t0 = monotonicSeconds();
    if (taskbarButtonsEnd(p.bar, p.trayRect.left, end))
        out(format(L"buttons end at     %ld   (free space before the notification area: %ld pixels; read in %.0f ms)\n",
                   end, p.trayRect.left - end, (monotonicSeconds() - t0) * 1000));
    else
        out(L"buttons end at     unknown (the taskbar's buttons could not be read through UI Automation)\n");
    return Exit::Ok;
}

// Which program owns the window at a point on the screen (what the window finder in the Processes
// page looks up while its target is dragged over a window).
Exit cmdWindowAt(const Args& a) {
    i64 at[2] = {};
    for (size_t i = 0; i < 2; ++i) {
        if (parseWhole(a.pos[i], at[i]) && at[i] >= LONG_MIN && at[i] <= LONG_MAX) continue;
        err(L"'" + a.pos[i] +
            L"' is not a place on the screen (two whole numbers: pixels from the left and from the top)");
        return Exit::Usage;
    }
    const u32 pid = processFromPoint(POINT{(LONG)at[0], (LONG)at[1]});
    if (!pid) {
        err(L"no window there");
        return Exit::Failed;
    }
    std::wstring image;
    if (const Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)); h)
        image = processImagePath(h.get());
    out(format(L"%u  ", pid) +
        (image.empty() ? std::wstring(L"(a process whose file cannot be read from here)") : safe(image)) + L"\n");
    return Exit::Ok;
}

// Which copy is this, which one is installed, and which one does Ctrl+Shift+Esc start? The others are
// held against this one by their sources (see core/buildinfo.h), not by their numbers alone.
Exit cmdVersion(const Args&) {
    out(L"tw " + versionText() + L"\n");
    const std::wstring sources = buildSources(), tools = buildTools();
    static const wchar_t kNotRecorded[] = L"not recorded: this build was not made by build.ps1";
    out(L"  made from       " + (sources.empty() ? std::wstring(kNotRecorded) : L"sources " + sources) + L" (" +
        buildConfiguration() + L" build)\n");
    out(L"  made with       " + (tools.empty() ? std::wstring(kNotRecorded) : tools) + L"\n");
    const std::wstring here = exePath();
    out(L"  this copy       " + (here.empty() ? std::wstring(L"(Windows does not say where it is)") : safe(here)) +
        L"\n");
    BuildId other;
    if (!here.empty() && buildOfFile(dirName(here) + L"\\" + product::kGuiExe, other))
        out(L"  taskwarden.exe  next to it: " + buildComparedToThis(other) + L"\n");
    out(L"  protections     " + safe(hardeningText()) + L"\n");
    if (!installedCopy().present)
        out(L"  installed       no (taskwarden.exe --install, or Settings > Install on this computer)\n");
    else if (buildOfFile(installedExePath(), other))
        out(L"  installed       " + buildComparedToThis(other) + L", in " + safe(installDir()) + L"\n");
    else
        out(L"  installed       in " + safe(installDir()) + L" (its build number could not be read)\n");
    const std::wstring standIn = taskManagerStandIn();
    if (standIn.empty())
        out(L"  Ctrl+Shift+Esc  opens Windows Task Manager\n");
    else if (taskManagerStandInBroken())
        out(L"  Ctrl+Shift+Esc  is set to a copy that no longer exists: " + safe(standIn) + L"\n");
    else
        out(L"  Ctrl+Shift+Esc  opens " + safe(standIn) +
            (buildOfFile(standIn, other) ? L"  (" + buildComparedToThis(other) + L")" : std::wstring()) + L"\n");
    return Exit::Ok;
}

}   // namespace tw::cli
