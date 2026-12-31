// Graphics adapters and their load, read straight from the graphics kernel (dxgkrnl) through the
// D3DKMT entry points in gdi32. No DXGI, no Direct3D device and no performance counters involved,
// so the GPU figures on the Performance page do not depend on any of those components working. The
// one library this does need is gdi32: where it cannot be loaded there are no adapters to report.
#pragma once

#include "core/common.h"

namespace tw {

struct KernelGpu {
    u64 luid = 0;   // identifies the adapter for as long as it is there
    std::wstring name;
    u64 dedicatedTotal = 0, sharedTotal = 0;
};

struct KernelGpuLoad {
    float usage = 0;   // busiest engine, 0..100
    float engine3D = 0, engineCopy = 0, engineVideoDecode = 0, engineVideoEncode = 0, engineCompute = 0;
    float engineVideoProcessing = 0;   // scaling and colour conversion of video (what a player uses beside the decoder)
    u64 dedicatedUsed = 0, sharedUsed = 0;
    float temperatureC = -1;   // < 0 when the driver does not report it
    float powerPct = -1;
    u32 fanRpm = 0;
};

// Not thread-safe: use from one thread.
class GpuKernel {
public:
    GpuKernel();
    ~GpuKernel();
    GpuKernel(const GpuKernel&) = delete;
    GpuKernel& operator=(const GpuKernel&) = delete;

    // The hardware render adapters. Looks for them on the first call, and again when their number
    // has changed or one of them stopped answering (at growing intervals while that does not
    // help). Adapters that are still there keep what is known about them, so their load goes on
    // without a gap. Call it once per round of samples.
    std::vector<KernelGpu> adapters();
    // Load since the previous call for it of the adapter at a position in the list that adapters()
    // returned last. False when it has gone away or does not answer; adapters() then looks again
    // by itself.
    bool sample(size_t index, KernelGpuLoad& out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// True while some program owns a display outright (exclusive full screen): nothing another program
// draws on that display can be seen until it lets go. Asked of the graphics kernel directly.
bool exclusiveFullscreenOwned();

}   // namespace tw
