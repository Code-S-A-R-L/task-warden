#include "core/gpukmt.h"

// The kernel-mode thunk interface of the graphics subsystem. The header ships with the Windows SDK;
// it is kept out of every other translation unit because it drags in driver-model declarations.
// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winternl.h>
#include <d3dkmthk.h>
// clang-format on

namespace tw {

namespace {

// Upper bounds for what a driver reports; real adapters have about a dozen engines and a handful of segments.
constexpr u32 kMaxNodes = 64;
constexpr u32 kMaxSegments = 64;
constexpr double kRunningTimePerSecond = 1e7;   // RunningTime counts in 100 ns units
// D3DKMT_ADAPTER_PERFDATA: tenths of a degree Celsius, tenths of a percent. 0 stands for "not measured".
constexpr ULONG kMaxTemperatureTenths = 2000;   // 200 degrees: anything hotter is not a measurement
constexpr ULONG kMaxPowerTenths = 1000;         // 100 %

constexpr double kCheckSeconds = 15.0;      // how often the number of adapters is looked at
constexpr double kFullLookSeconds = 60.0;   // how often the adapters themselves are, whatever their number
// an adapter does not answer, or there is none: look again after this,
constexpr double kFirstRetrySeconds = 2.0;
constexpr double kMaxRetrySeconds = 60.0;   // ... then after twice as long each time, up to this
constexpr int kEnumAttempts = 4;            // an adapter may appear between the sizing call and the real one

enum class Engine : u8 { ThreeD, Copy, VideoDecode, VideoEncode, VideoProcessing, Compute, Other };

// An open adapter. Every handle the enumeration returns has an owner before anything else happens.
class AdapterHandle {
public:
    AdapterHandle() = default;
    AdapterHandle(AdapterHandle&& o) noexcept : handle_(std::exchange(o.handle_, 0u)) {}
    AdapterHandle& operator=(AdapterHandle&& o) noexcept {
        if (this != &o) {
            close();
            handle_ = std::exchange(o.handle_, 0u);
        }
        return *this;
    }
    ~AdapterHandle() { close(); }
    D3DKMT_HANDLE get() const { return handle_; }
    void own(D3DKMT_HANDLE handle) {
        close();
        handle_ = handle;
    }

private:
    void close() {
        if (!handle_) return;
        D3DKMT_CLOSEADAPTER request{handle_};
        (void)D3DKMTCloseAdapter(&request);   // (there is nothing to do about a handle that will not close)
        handle_ = 0;
    }
    D3DKMT_HANDLE handle_ = 0;
};

struct Node {
    Engine engine = Engine::Other;
    u64 running = 0;     // how long the engine had been busy when it was last read
    double readAt = 0;   // when that was; 0 = never
};

struct Adapter {
    KernelGpu info;
    LUID luid{};
    AdapterHandle handle;
    std::vector<Node> nodes;
    u32 segmentCount = 0;
    bool failed = false;   // the last sample got no answer: to be opened afresh
};

u64 luidValue(const LUID& luid) {
    return (u64(u32(luid.HighPart)) << 32) | luid.LowPart;
}

// Text in a fixed-size array that a display driver filled in: it need not be terminated.
template <size_t N>
std::wstring_view driverText(const WCHAR (&text)[N]) {
    return std::wstring_view(text, wcsnlen(text, N));
}

template <class T>
bool adapterInfo(D3DKMT_HANDLE h, KMTQUERYADAPTERINFOTYPE type, T& data) {
    D3DKMT_QUERYADAPTERINFO q{};
    q.hAdapter = h;
    q.Type = type;
    q.pPrivateDriverData = &data;
    q.PrivateDriverDataSize = sizeof(data);
    return NT_SUCCESS(D3DKMTQueryAdapterInfo(&q));
}

Engine engineOf(D3DKMT_HANDLE h, u32 node) {
    D3DKMT_NODEMETADATA meta{};
    meta.NodeOrdinalAndAdapterIndex = node;   // low word: node ordinal; high word: physical adapter 0
    if (!adapterInfo(h, KMTQAITYPE_NODEMETADATA, meta)) return Engine::Other;
    switch (meta.NodeData.EngineType) {
        case DXGK_ENGINE_TYPE_3D: return Engine::ThreeD;
        case DXGK_ENGINE_TYPE_COPY: return Engine::Copy;
        case DXGK_ENGINE_TYPE_VIDEO_DECODE: return Engine::VideoDecode;
        case DXGK_ENGINE_TYPE_VIDEO_ENCODE: return Engine::VideoEncode;
        case DXGK_ENGINE_TYPE_VIDEO_PROCESSING: return Engine::VideoProcessing;
        default: break;
    }
    // There is no engine type for compute: such engines come as "other", and only the name the
    // driver gives them tells.
    const std::wstring_view name = driverText(meta.NodeData.FriendlyName);
    return containsI(name, L"Compute") || containsI(name, L"Cuda") ? Engine::Compute : Engine::Other;
}

// Everything about an adapter that does not change. False when it is not one to show: a software
// rasterizer, a display-only or remote display adapter, or one that does not answer the questions
// its load is measured with (`unanswered` is set then: it may a little later).
bool describe(D3DKMT_HANDLE h, Adapter& a, bool& unanswered) {
    D3DKMT_ADAPTERTYPE type{};
    if (!adapterInfo(h, KMTQAITYPE_ADAPTERTYPE, type) || type.SoftwareDevice || !type.RenderSupported) return false;
    D3DKMT_QUERYSTATISTICS qs{};
    qs.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
    qs.AdapterLuid = a.luid;
    if (!NT_SUCCESS(D3DKMTQueryStatistics(&qs)) || !qs.QueryResult.AdapterInformation.NodeCount) {
        unanswered = true;
        return false;
    }
    a.nodes.resize(std::min<u32>(qs.QueryResult.AdapterInformation.NodeCount, kMaxNodes));
    for (u32 n = 0; n < a.nodes.size(); ++n)
        a.nodes[n].engine = engineOf(h, n);
    a.segmentCount = std::min<u32>(qs.QueryResult.AdapterInformation.NbSegments, kMaxSegments);

    D3DKMT_ADAPTERREGISTRYINFO reg{};
    if (adapterInfo(h, KMTQAITYPE_ADAPTERREGISTRYINFO, reg)) a.info.name = driverText(reg.AdapterString);
    if (a.info.name.empty()) a.info.name = L"Graphics adapter";
    D3DKMT_SEGMENTSIZEINFO seg{};
    if (adapterInfo(h, KMTQAITYPE_GETSEGMENTSIZE, seg)) {
        a.info.dedicatedTotal = seg.DedicatedVideoMemorySize;
        a.info.sharedTotal = seg.SharedSystemMemorySize;
    }
    return true;
}

}   // namespace

struct GpuKernel::Impl {
    std::vector<Adapter> list;
    std::vector<u64> reported;   // the adapters in the list handed out last, by position
    ULONG adapterCount = 0;      // of all kinds, as the sizing call said at the last look
    bool looked = false;
    bool stale = false;   // the last look failed, or an adapter stopped answering since
    double nextCheck = 0, nextFull = 0, nextRetry = 0;
    double retryDelay = kFirstRetrySeconds;

    static bool countAdapters(ULONG& count) {
        D3DKMT_ENUMADAPTERS2 e{};
        if (!NT_SUCCESS(D3DKMTEnumAdapters2(&e))) return false;
        count = e.NumAdapters;
        return true;
    }

    // Finds the adapters. Those already known and working stay as they are, with their history.
    // False when Windows did not answer (the list is then unchanged), or one adapter did not.
    bool scan() {
        std::vector<D3DKMT_ADAPTERINFO> found;
        std::vector<AdapterHandle> handles;
        for (int attempt = 0;; ++attempt) {
            if (attempt == kEnumAttempts || !countAdapters(adapterCount)) return false;
            found.assign(adapterCount, {});
            // (nothing may fail between the enumeration and the handles having an owner)
            handles.resize(adapterCount);
            if (!adapterCount) break;
            D3DKMT_ENUMADAPTERS2 e{};
            e.NumAdapters = adapterCount;
            e.pAdapters = found.data();
            if (!NT_SUCCESS(D3DKMTEnumAdapters2(&e))) continue;
            found.resize(std::min(e.NumAdapters, adapterCount));
            for (size_t i = 0; i < found.size(); ++i)
                handles[i].own(found[i].hAdapter);
            break;
        }
        bool unanswered = false;
        std::vector<Adapter> now;
        now.reserve(found.size());
        for (size_t i = 0; i < found.size(); ++i) {
            const u64 luid = luidValue(found[i].AdapterLuid);
            const auto same = [&](const Adapter& x) {
                return x.info.luid == luid;
            };
            if (std::any_of(now.begin(), now.end(), same)) continue;
            const auto known = std::find_if(list.begin(), list.end(), same);
            // (empty: moved from by a look that ran out of memory)
            if (known != list.end() && !known->failed && !known->nodes.empty()) {
                now.push_back(std::move(*known));
                continue;
            }
            Adapter a;
            a.luid = found[i].AdapterLuid;
            a.info.luid = luid;
            if (!describe(handles[i].get(), a, unanswered)) continue;
            a.handle = std::move(handles[i]);
            now.push_back(std::move(a));
        }
        list = std::move(now);
        return !unanswered;
    }

    void lookIfDue() {
        const double now = monotonicSeconds();
        const bool trouble = stale || list.empty();
        if (looked) {
            if (now < (trouble ? nextRetry : nextCheck)) return;
            if (!trouble) {
                retryDelay = kFirstRetrySeconds;   // all adapters have been answering for a while
                nextCheck = now + kCheckSeconds;
                ULONG count = 0;
                // (The number alone does not tell when one adapter has taken another's place.)
                if (now < nextFull && countAdapters(count) && count == adapterCount) return;
            }
        }
        if (!haveDll(L"gdi32.dll")) {
            looked = true;
            nextRetry = now + kMaxRetrySeconds;
            return;
        }
        looked = true;
        nextCheck = now + kCheckSeconds;
        nextFull = now + kFullLookSeconds;
        nextRetry = now + retryDelay;
        retryDelay = std::min(retryDelay * 2, kMaxRetrySeconds);
        stale = true;   // (stays so if the look below is cut short)
        stale = !scan();
    }

    Adapter* find(u64 luid) {
        const auto it = std::find_if(list.begin(), list.end(), [&](const Adapter& a) { return a.info.luid == luid; });
        return it == list.end() ? nullptr : &*it;
    }

    bool sample(Adapter& a, KernelGpuLoad& out);
};

GpuKernel::GpuKernel() : impl_(std::make_unique<Impl>()) {}
GpuKernel::~GpuKernel() = default;

std::vector<KernelGpu> GpuKernel::adapters() {
    impl_->lookIfDue();
    std::vector<KernelGpu> infos;
    impl_->reported.clear();
    for (const Adapter& a : impl_->list) {
        infos.push_back(a.info);
        impl_->reported.push_back(a.info.luid);
    }
    return infos;
}

bool exclusiveFullscreenOwned() {
    if (!haveDll(L"gdi32.dll")) return false;
    return D3DKMTCheckExclusiveOwnership() != FALSE;
}

bool GpuKernel::sample(size_t index, KernelGpuLoad& out) {
    out = {};
    if (!impl_->looked) adapters();
    Adapter* const a = index < impl_->reported.size() ? impl_->find(impl_->reported[index]) : nullptr;
    return a && impl_->sample(*a, out);
}

bool GpuKernel::Impl::sample(Adapter& a, KernelGpuLoad& out) {
    // Engines: how long each has been running since it was last read.
    bool any = false;
    for (u32 n = 0; n < a.nodes.size(); ++n) {
        D3DKMT_QUERYSTATISTICS qs{};
        qs.Type = D3DKMT_QUERYSTATISTICS_NODE;
        qs.AdapterLuid = a.luid;
        qs.QueryNode.NodeId = n;
        if (!NT_SUCCESS(D3DKMTQueryStatistics(&qs))) continue;
        any = true;
        const u64 running = (u64)qs.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart;
        const double now = monotonicSeconds();
        Node& node = a.nodes[n];
        const double dt = node.readAt > 0 ? now - node.readAt : 0;
        if (dt > 0 && running >= node.running) {
            const float pct =
                (float)std::clamp(100.0 * (double)(running - node.running) / (dt * kRunningTimePerSecond), 0.0, 100.0);
            out.usage = std::max(out.usage, pct);
            float* figure = nullptr;
            switch (node.engine) {
                case Engine::ThreeD: figure = &out.engine3D; break;
                case Engine::Copy: figure = &out.engineCopy; break;
                case Engine::VideoDecode: figure = &out.engineVideoDecode; break;
                case Engine::VideoEncode: figure = &out.engineVideoEncode; break;
                case Engine::VideoProcessing: figure = &out.engineVideoProcessing; break;
                case Engine::Compute: figure = &out.engineCompute; break;
                case Engine::Other: break;
            }
            if (figure) *figure = std::max(*figure, pct);
        }
        node.running = running;
        node.readAt = now;
    }
    if (!any) {   // the adapter is gone (driver update, device removed)
        a.failed = true;
        stale = true;
        return false;
    }

    // Memory: resident bytes per segment; aperture segments are system memory shared with the GPU.
    for (u32 s = 0; s < a.segmentCount; ++s) {
        D3DKMT_QUERYSTATISTICS qs{};
        qs.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
        qs.AdapterLuid = a.luid;
        qs.QuerySegment.SegmentId = s;
        if (!NT_SUCCESS(D3DKMTQueryStatistics(&qs))) continue;
        const auto& si = qs.QueryResult.SegmentInformation;
        (si.Aperture ? out.sharedUsed : out.dedicatedUsed) += si.BytesResident;
    }

    D3DKMT_ADAPTER_PERFDATA perf{};
    if (adapterInfo(a.handle.get(), KMTQAITYPE_ADAPTERPERFDATA, perf)) {
        if (perf.Temperature > 0 && perf.Temperature < kMaxTemperatureTenths)
            out.temperatureC = (float)perf.Temperature / 10.f;
        if (perf.Power > 0 && perf.Power <= kMaxPowerTenths) out.powerPct = (float)perf.Power / 10.f;
        out.fanRpm = perf.FanRPM;
    }
    return true;
}

}   // namespace tw
