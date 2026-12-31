#include "core/sysinfo_lane.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <wlanapi.h>
#include <poclass.h>
#include <setupapi.h>
// clang-format on

#include <limits>

#include "core/counters.h"
#include "core/gpukmt.h"
#include "core/netconn_addr.h"
#include "core/resilience.h"
#include "core/sysinfo_parse.h"

namespace tw {

namespace {

// How often each thing is gathered, in seconds. The lane runs once per sample; a thing that is not due yet
// is left out of that round.
constexpr double kDrivesEvery = 10, kAddressesEvery = 10, kWifiEvery = 5, kBatteryEvery = 60;
constexpr double kVolumeNamesEvery = 60;   // label and file system, which change when somebody changes them
// A performance counter that cannot be added (its library is being rebuilt, its service starts late) is
// tried again, at growing intervals: a computer that does not have it is not asked for ever.
constexpr double kFirstCounterRetry = 30, kLastCounterRetry = 15 * 60;
constexpr auto kPauseAfterFailure = std::chrono::seconds(2);

// Drives are numbered from 0, but not without gaps. Trying a number nobody has costs next to nothing.
constexpr u32 kMaxDriveNumber = 64;
constexpr int kMaxGap = 16;   // so many missing in a row: there are no more
constexpr size_t kMaxDescriptorBytes = 64 * 1024;
constexpr size_t kUsualDescriptorBytes = 1024;
constexpr ULONG kMaxAdapterListBytes = 4 * 1024 * 1024;
constexpr DWORD kMaxBatteries = 8;
constexpr size_t kMaxSsidBytes = 32;   // as the standard has it

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

const GUID kBatteryClassGuid = {0x72631e54, 0x78a4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}};

// Something the lane repeats by time, not by the number of samples: how fresh a figure is must not
// depend on the update speed.
class Repeat {
public:
    explicit Repeat(double seconds) : seconds_(seconds) {}
    bool due(double now, bool anyway) {
        if (!anyway && now < next_) return false;
        next_ = now + seconds_;
        return true;
    }

private:
    double seconds_, next_ = 0;
};

// ---------------------------------------------------------------- drives
const wchar_t* busName(STORAGE_BUS_TYPE bus) {
    switch (bus) {
        case BusTypeScsi: return L"SCSI";
        case BusTypeAtapi: return L"ATAPI";
        case BusTypeAta: return L"ATA";
        case BusTypeUsb: return L"USB";
        case BusTypeRAID: return L"RAID";
        case BusTypeiScsi: return L"iSCSI";
        case BusTypeSas: return L"SAS";
        case BusTypeSata: return L"SATA";
        case BusTypeSd: return L"SD";
        case BusTypeMmc: return L"MMC";
        case BusTypeVirtual: return L"Virtual";
        case BusTypeFileBackedVirtual: return L"Virtual";
        case BusTypeSpaces: return L"Storage Spaces";
        case BusTypeNvme: return L"NVMe";
        case BusTypeUfs: return L"UFS";
        default: return L"";
    }
}

DiskKind diskKind(bool removableMedia, STORAGE_BUS_TYPE bus, bool seekKnown, bool seekPenalty) {
    const bool solidState = seekKnown && !seekPenalty;
    if (removableMedia || bus == BusTypeSd || bus == BusTypeMmc) return DiskKind::Removable;
    if (bus == BusTypeUsb) return solidState ? DiskKind::SolidState : DiskKind::Removable;
    if (bus == BusTypeNvme || solidState) return DiskKind::SolidState;
    return seekKnown ? DiskKind::HardDisk : DiskKind::Unknown;
}

// The descriptor a device has for a property. Its size is asked for first; empty when there is none.
std::vector<u8> storageDescriptor(HANDLE device, STORAGE_PROPERTY_ID property) {
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = property;
    q.QueryType = PropertyStandardQuery;
    STORAGE_DESCRIPTOR_HEADER head{};
    DWORD ret = 0;
    size_t size = kUsualDescriptorBytes;
    if (DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &head, sizeof(head), &ret, nullptr) &&
        ret >= sizeof(head))
        size = std::clamp<size_t>(head.Size, sizeof(head), kMaxDescriptorBytes);
    std::vector<u8> out(size);
    if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), out.data(), (DWORD)out.size(), &ret,
                         nullptr))
        return {};
    out.resize(std::min<size_t>(ret, out.size()));
    return out;
}

u64 diskSize(HANDLE disk) {
    DISK_GEOMETRY_EX geometry{};
    DWORD ret = 0;
    return DeviceIoControl(disk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geometry, sizeof(geometry), &ret,
                           nullptr)
               ? (u64)geometry.DiskSize.QuadPart
               : 0;
}

// Spun down to save power. Asking for the contents of such a drive would wake it.
bool asleep(HANDLE disk) {
    BOOL on = TRUE;
    return GetDevicePowerState(disk, &on) && !on;
}

// ---------------------------------------------------------------- things Windows hands out and wants back
struct WlanMemoryFree {
    void operator()(void* p) const { WlanFreeMemory(p); }
};
struct DeviceListFree {
    void operator()(HDEVINFO list) const { SetupDiDestroyDeviceInfoList(list); }
};

std::wstring addressText(const SOCKADDR* sa) {
    IpAddr a;
    a.v6 = sa->sa_family == AF_INET6;
    if (a.v6)
        memcpy(a.bytes.data(), &reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr, 16);
    else
        memcpy(a.bytes.data(), &reinterpret_cast<const sockaddr_in*>(sa)->sin_addr, 4);
    return ipText(a);
}

}   // namespace

// ================================================================ the two sides
struct SlowLane::State {
    mutable std::mutex mu;
    std::condition_variable wakeCv;   // to the lane: there is something to do
    std::condition_variable doneCv;   // from the lane: something is finished
    bool running = false;             // there is a thread, and it has not ended
    bool stop = false;
    bool wake = false;
    bool everything = false;   // the next cycle gathers everything, due or not
    bool discovered = false;
    u64 begun = 0, finished = 0;   // cycles
    SlowResults results;

    std::atomic<bool> counters{true};
    std::atomic<bool> wifiAdapter{false}, battery{false};
    std::atomic<bool> network{false};

    bool stopping() const {
        std::lock_guard lk(mu);
        return stop;
    }
};

// Lives on the lane's thread, from its start to its end. Nothing in here is visible to anybody else.
class SlowLane::Work {
public:
    explicit Work(State& s) : s_(s) {}
    ~Work() { closeWlan(); }
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;

    // Until the lane is told to stop. After an exception it can be called again and goes on from there.
    void loop() {
        discover();
        for (;;) {
            heartbeat();
            bool everything = false;
            {
                std::unique_lock lk(s_.mu);
                s_.wakeCv.wait(lk, [&] { return s_.wake || s_.stop; });
                if (s_.stop) return;
                s_.wake = false;
                everything = std::exchange(s_.everything, false);
                ++s_.begun;
            }
            cycle(everything);
            {
                std::lock_guard lk(s_.mu);
                s_.finished = s_.begun;
            }
            s_.doneCv.notify_all();
        }
    }

private:
    // Head start, before anybody has asked: bind the optional libraries the hot path calls into, so it
    // never has to load a DLL itself, then find the drives and adapter addresses so the first sample
    // has them.
    void discover() {
        if (discovered_) return;
        s_.network.store(bindDll(L"iphlpapi.dll"));
        bindDll(L"dwmapi.dll");
        const double now = monotonicSeconds();
        if (drives_.due(now, true)) findDrives(now);
        if (addresses_.due(now, true)) readAddresses();
        discovered_ = true;
        {
            std::lock_guard lk(s_.mu);
            s_.discovered = true;
        }
        s_.doneCv.notify_all();
    }

    void cycle(bool everything) {
        const double now = monotonicSeconds();
        // First what only takes kernel drivers, so that a component that is stuck cannot hold up the
        // discovery of a newly attached drive in this round.
        if (drives_.due(now, everything)) findDrives(now);
        if (addresses_.due(now, everything)) readAddresses();
        if (s_.stopping()) return;

        // Then the components: each of these can block if its service is unwell. Without the hardware
        // for it (or when the computer is short of memory) the library is never even loaded.
        const bool spare = budget() > Budget::Lean;
        if (spare && s_.battery.load() && battery_.due(now, everything)) readBattery();
        if (!s_.wifiAdapter.load())
            noWifi();
        else if (spare && wifi_.due(now, everything))
            readWifi();
        if (s_.stopping()) return;
        readGpuAndClock(now);
    }

    // Hands out a new list in place of the old one, which is freed after the lock has been let go of.
    template <class T>
    void publish(std::shared_ptr<const T> SlowResults::* part, std::shared_ptr<const T> next) {
        std::lock_guard lk(s_.mu);
        (s_.results.*part).swap(next);
    }

    // ================================================================ drives and volumes
    struct KnownDrive {
        std::shared_ptr<const DiskDevice> device;
        DiskStats facts;   // without volumes
        bool removableMedia = false;
    };
    struct KnownVolume {
        u64 device = 0;   // DiskDevice::id
        bool asked = false;
        double namesAgain = 0;   // when label and file system are read again
        VolumeInfo info;
    };

    // A drive is opened and described once, when it appears. After that it is only asked whether it is
    // still there.
    void findDrives(double now) {
        // A device the sampler still holds is not closed yet: closing it is left to this thread too.
        std::erase_if(retired_, [](const auto& d) { return d.use_count() == 1; });

        auto found = std::make_shared<std::vector<FoundDisk>>();
        int gap = 0;
        u32 index = 0;
        for (; index < kMaxDriveNumber && gap < kMaxGap; ++index) {
            auto it = known_.find(index);
            if (it != known_.end() && !stillThere(*it->second.device, index)) {
                retired_.push_back(it->second.device);
                known_.erase(it);
                it = known_.end();
            }
            if (it == known_.end()) {
                KnownDrive drive;
                if (!openDrive(index, drive)) {
                    ++gap;
                    continue;
                }
                it = known_.emplace(index, std::move(drive)).first;
            }
            gap = 0;
            KnownDrive& drive = it->second;
            // Another card in the reader is another size.
            if (drive.removableMedia && !asleep(drive.device->handle.get()))
                drive.facts.size = diskSize(drive.device->handle.get());
            found->push_back(FoundDisk{drive.device, drive.facts});
        }
        // behind too wide a gap
        for (auto it = known_.lower_bound(index); it != known_.end(); it = known_.erase(it))
            retired_.push_back(it->second.device);
        findVolumes(now, *found);
        publish<std::vector<FoundDisk>>(&SlowResults::disks, std::move(found));
    }

    static bool stillThere(const DiskDevice& device, u32 index) {
        STORAGE_DEVICE_NUMBER number{};
        DWORD ret = 0;
        return DeviceIoControl(device.handle.get(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number,
                               sizeof(number), &ret, nullptr) &&
               number.DeviceNumber == index;
    }

    bool openDrive(u32 index, KnownDrive& out) {
        // No access asked for: enough for descriptors and counters, and no administrator rights needed.
        Handle h(CreateFileW(format(L"\\\\.\\PhysicalDrive%u", index).c_str(), 0, kShareAll, nullptr, OPEN_EXISTING, 0,
                             nullptr));
        if (!h) return false;
        out.facts.index = index;
        describeDrive(h.get(), out);
        auto device = std::make_shared<DiskDevice>();
        // The counters as they are now, so that the first sample after this already yields rates.
        DWORD ret = 0;
        device->haveBaseline = DeviceIoControl(h.get(), IOCTL_DISK_PERFORMANCE, nullptr, 0, &device->baseline,
                                               sizeof(device->baseline), &ret, nullptr) != 0;
        device->id = ++lastDevice_;
        device->handle = std::move(h);
        out.device = std::move(device);
        return true;
    }

    static void describeDrive(HANDLE h, KnownDrive& out) {
        STORAGE_BUS_TYPE bus = BusTypeUnknown;
        const std::vector<u8> block = storageDescriptor(h, StorageDeviceProperty);
        if (block.size() >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
            STORAGE_DEVICE_DESCRIPTOR d;
            memcpy(&d, block.data(), sizeof(d));
            std::wstring model = descriptorText(block.data(), block.size(), d.VendorIdOffset);
            const std::wstring product = descriptorText(block.data(), block.size(), d.ProductIdOffset);
            if (!model.empty() && !product.empty()) model += L" ";
            out.facts.model = model + product;
            out.removableMedia = d.RemovableMedia != 0;
            bus = d.BusType;
        }
        bool seekKnown = false, seekPenalty = true;
        const std::vector<u8> seek = storageDescriptor(h, StorageDeviceSeekPenaltyProperty);
        if (seek.size() >= sizeof(DEVICE_SEEK_PENALTY_DESCRIPTOR)) {
            DEVICE_SEEK_PENALTY_DESCRIPTOR d;
            memcpy(&d, seek.data(), sizeof(d));
            seekKnown = true;
            seekPenalty = d.IncursSeekPenalty != 0;
        }
        out.facts.bus = busName(bus);
        out.facts.type = diskKind(out.removableMedia, bus, seekKnown, seekPenalty);
        out.facts.kind = diskKindName(out.facts.type);
        out.facts.size = diskSize(h);
    }

    // Which drive letters lie on which drive, and how full they are.
    void findVolumes(double now, std::vector<FoundDisk>& found) {
        const std::wstring windows = windowsDir();
        const DWORD mask = GetLogicalDrives();
        for (int l = 0; l < 26; ++l) {
            if (!(mask & (1u << l))) {
                volumes_.erase(l);
                continue;
            }
            const wchar_t letter = wchar_t(L'A' + l);
            const wchar_t root[4] = {letter, L':', L'\\', 0};
            const UINT type = GetDriveTypeW(root);
            // a network drive may take a minute to answer
            if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
            const wchar_t path[7] = {L'\\', L'\\', L'.', L'\\', letter, L':', 0};
            STORAGE_DEVICE_NUMBER number{};
            DWORD ret = 0;
            const Handle volume(CreateFileW(path, 0, kShareAll, nullptr, OPEN_EXISTING, 0, nullptr));
            if (!volume || !DeviceIoControl(volume.get(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number,
                                            sizeof(number), &ret, nullptr))
                continue;
            if (number.DeviceType != FILE_DEVICE_DISK) continue;
            auto disk = std::find_if(found.begin(), found.end(),
                                     [&](const FoundDisk& d) { return d.facts.index == number.DeviceNumber; });
            if (disk == found.end()) continue;

            KnownVolume& known = volumes_[l];
            if (known.device != disk->device->id) {
                known = {};
                known.device = disk->device->id;
                known.info.letter.assign(root, 2);
            }
            // A drive that sleeps is left asleep: what it holds does not change until it wakes.
            if (!known.asked || !asleep(disk->device->handle.get())) askVolume(root, now, known);
            DiskStats& facts = disk->facts;
            if (!facts.letters.empty()) facts.letters += L" ";
            facts.letters += known.info.letter;
            if (!windows.empty() && towupper(windows[0]) == letter) facts.systemDisk = true;
            facts.volumes.push_back(known.info);
        }
    }

    static void askVolume(const wchar_t* root, double now, KnownVolume& v) {
        v.asked = true;
        ULARGE_INTEGER freeBytes{}, totalBytes{};
        // no medium in it, or nothing Windows can read
        if (!GetDiskFreeSpaceExW(root, nullptr, &totalBytes, &freeBytes)) {
            v.info.label.clear();
            v.info.fileSystem.clear();
            v.info.total = v.info.free = 0;
            v.namesAgain = 0;
            return;
        }
        if (now >= v.namesAgain || totalBytes.QuadPart != v.info.total) {
            wchar_t label[MAX_PATH] = L"", fs[64] = L"";
            const bool ok =
                GetVolumeInformationW(root, label, _countof(label), nullptr, nullptr, nullptr, fs, _countof(fs)) != 0;
            v.info.label = ok ? deviceText(label) : std::wstring();
            v.info.fileSystem = ok ? deviceText(fs) : std::wstring();
            v.namesAgain = now + kVolumeNamesEvery;
        }
        v.info.total = totalBytes.QuadPart;
        v.info.free = freeBytes.QuadPart;
    }

    // ================================================================ adapter addresses
    void readAddresses() {
        if (!s_.network.load()) return;
        const ULONG flags =
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME;
        ULONG size = 32 * 1024;
        ULONG rc = ERROR_BUFFER_OVERFLOW;
        std::vector<u8> buf;
        for (int attempt = 0; attempt < 4 && rc == ERROR_BUFFER_OVERFLOW && size <= kMaxAdapterListBytes; ++attempt) {
            buf.resize(size);
            rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()),
                                      &size);
        }
        if (rc != NO_ERROR && rc != ERROR_NO_DATA) return;   // for the moment: what is known stays
        auto map = std::make_shared<AddressMap>();
        for (auto* a = rc == NO_ERROR ? reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()) : nullptr; a; a = a->Next) {
            AdapterAddresses found;
            bool linkLocalOnly = true;
            for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
                const SOCKADDR* sa = u->Address.lpSockaddr;
                if (sa->sa_family == AF_INET) {
                    if (found.v4.empty()) found.v4 = addressText(sa);
                } else if (sa->sa_family == AF_INET6) {
                    // Prefer a global address over link-local when both exist.
                    const bool linkLocal = IN6_IS_ADDR_LINKLOCAL(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr);
                    if (found.v6.empty() || (linkLocalOnly && !linkLocal)) {
                        found.v6 = addressText(sa);
                        linkLocalOnly = linkLocal;
                    }
                }
            }
            (*map)[a->Luid.Value] = std::move(found);
        }
        publish<AddressMap>(&SlowResults::addresses, std::move(map));
    }

    // ================================================================ Wi-Fi
    void readWifi() {
        if (!haveDll(L"wlanapi.dll")) return;
        DWORD version = 0;
        if (!wlan_ && WlanOpenHandle(2, nullptr, &version, &wlan_) != ERROR_SUCCESS) {
            wlan_ = nullptr;
            noWifi();
            return;
        }
        PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
        const DWORD rc = WlanEnumInterfaces(wlan_, nullptr, &interfaces);
        const std::unique_ptr<WLAN_INTERFACE_INFO_LIST, WlanMemoryFree> list(interfaces);
        if (rc != ERROR_SUCCESS || !list) {
            // As a rule the service has been restarted, and this handle will never work again: the
            // next round opens another one.
            closeWlan();
            noWifi();
            return;
        }
        auto links = std::make_shared<std::vector<WifiLink>>();
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            const WLAN_INTERFACE_INFO& adapter = list->InterfaceInfo[i];
            if (adapter.isState != wlan_interface_state_connected) continue;
            DWORD size = 0;
            PVOID data = nullptr;
            const DWORD asked = WlanQueryInterface(wlan_, &adapter.InterfaceGuid, wlan_intf_opcode_current_connection,
                                                   nullptr, &size, &data, nullptr);
            const std::unique_ptr<void, WlanMemoryFree> memory(data);
            if (asked != ERROR_SUCCESS || !data || size < sizeof(WLAN_CONNECTION_ATTRIBUTES)) continue;
            const WLAN_ASSOCIATION_ATTRIBUTES& link =
                static_cast<const WLAN_CONNECTION_ATTRIBUTES*>(data)->wlanAssociationAttributes;
            WifiLink w;
            w.adapter = adapter.InterfaceGuid;
            // The network's name is whatever somebody's access point broadcasts.
            const size_t length = std::min<size_t>(link.dot11Ssid.uSSIDLength, kMaxSsidBytes);
            w.ssid = deviceText(widen(std::string_view(reinterpret_cast<const char*>(link.dot11Ssid.ucSSID), length)));
            w.signalPct = (int)std::min<ULONG>(link.wlanSignalQuality, 100);
            links->push_back(std::move(w));
        }
        haveWifi_ = !links->empty();
        publish<std::vector<WifiLink>>(&SlowResults::wifi, std::move(links));
    }

    void noWifi() {
        if (!haveWifi_) return;
        publish<std::vector<WifiLink>>(&SlowResults::wifi, std::make_shared<const std::vector<WifiLink>>());
        haveWifi_ = false;
    }

    void closeWlan() {
        if (wlan_) WlanCloseHandle(wlan_, nullptr);
        wlan_ = nullptr;
    }

    // ================================================================ battery health
    void readBattery() {
        if (!haveDll(L"setupapi.dll")) return;
        const HDEVINFO devices =
            SetupDiGetClassDevsW(&kBatteryClassGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devices == INVALID_HANDLE_VALUE) return;
        const std::unique_ptr<void, DeviceListFree> owned(devices);
        BatteryHealth sum;
        for (DWORD i = 0; i < kMaxBatteries; ++i) {
            SP_DEVICE_INTERFACE_DATA entry{};
            entry.cbSize = sizeof(entry);
            if (!SetupDiEnumDeviceInterfaces(devices, nullptr, &kBatteryClassGuid, i, &entry)) break;
            DWORD need = 0;
            SetupDiGetDeviceInterfaceDetailW(devices, &entry, nullptr, 0, &need, nullptr);
            if (need < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
            std::vector<u8> buf(need);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(devices, &entry, detail, need, &need, nullptr)) continue;
            addBattery(detail->DevicePath, sum);
        }
        std::lock_guard lk(s_.mu);
        s_.results.battery = sum;
    }

    static void addBattery(const wchar_t* path, BatteryHealth& sum) {
        const Handle h(CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, 0, nullptr));
        if (!h) return;
        ULONG wait = 0, tag = 0;
        DWORD ret = 0;
        if (!DeviceIoControl(h.get(), IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &ret, nullptr) ||
            !tag)
            return;
        BATTERY_QUERY_INFORMATION question{};
        question.BatteryTag = tag;
        question.InformationLevel = BatteryInformation;
        BATTERY_INFORMATION answer{};
        if (!DeviceIoControl(h.get(), IOCTL_BATTERY_QUERY_INFORMATION, &question, sizeof(question), &answer,
                             sizeof(answer), &ret, nullptr))
            return;
        if (!(answer.Capabilities & BATTERY_SYSTEM_BATTERY)) return;   // a mouse or a headset
        sum.designCapacityMwh += answer.DesignedCapacity;
        sum.fullChargeCapacityMwh += answer.FullChargedCapacity;
        sum.cycleCount = std::max<u32>(sum.cycleCount, answer.CycleCount);
    }

    // ================================================================ GPU and clock speed
    // Adapter-level figures (load per engine, memory, temperature) come straight from the graphics
    // kernel. Performance counters are only consulted for the clock speed and for the per-process
    // breakdown, which the kernel interface cannot give us for processes we are not allowed to open.
    void readGpuAndClock(double now) {
        auto figures = std::make_shared<GpuFigures>();
        double clock = -1;
        if (s_.counters.load()) {
            addMissingCounters(now);
            if (counters_.size()) counters_.collect();
            counters_.value(wanted_[Clock].id, clock);
            readAdapters(figures->adapters);
            readProcesses(figures->perProcess);
        }
        std::shared_ptr<const GpuFigures> next = std::move(figures);
        std::lock_guard lk(s_.mu);
        s_.results.gpu.swap(next);
        s_.results.clockPct = clock;
    }

    void addMissingCounters(double now) {
        if (now < counterRetry_) return;
        bool missing = false;
        for (WantedCounter& w : wanted_) {
            if (w.id < 0) w.id = w.everyInstance ? counters_.addAll(w.path) : counters_.add(w.path);
            if (w.id < 0) missing = true;
        }
        counterRetry_ = missing ? now + counterPause_ : std::numeric_limits<double>::infinity();
        counterPause_ = std::min(counterPause_ * 2, kLastCounterRetry);
    }

    void readAdapters(std::vector<GpuStats>& out) {
        const auto& adapters = gpuKernel_.adapters();   // (looks again by itself when one comes or goes)
        out.reserve(adapters.size());
        for (size_t i = 0; i < adapters.size(); ++i) {
            KernelGpuLoad load;
            if (!gpuKernel_.sample(i, load)) continue;
            GpuStats g;
            g.luid = adapters[i].luid;
            g.name = adapters[i].name;
            g.dedicatedTotal = adapters[i].dedicatedTotal;
            g.sharedTotal = adapters[i].sharedTotal;
            g.usage = load.usage;
            g.engine3D = load.engine3D;
            g.engineCopy = load.engineCopy;
            g.engineVideoDecode = load.engineVideoDecode;
            g.engineVideoEncode = load.engineVideoEncode;
            g.engineVideoProcessing = load.engineVideoProcessing;
            g.engineCompute = load.engineCompute;
            g.dedicatedUsed = load.dedicatedUsed;
            g.sharedUsed = load.sharedUsed;
            g.temperatureC = load.temperatureC;
            g.powerPct = load.powerPct;
            g.fanRpm = load.fanRpm;
            out.push_back(std::move(g));
        }
    }

    void readProcesses(std::unordered_map<u32, ProcGpu>& out) {
        GpuInstance instance;
        counters_.values(wanted_[GpuEngine].id, [&](std::wstring_view name, double v) {
            if (v <= 0 || !parseGpuInstance(name, instance) || instance.engine < 0) return;
            ProcGpu& p = out[instance.pid];
            p.usage = std::max(p.usage, (float)std::min(v, 100.0));   // the busiest engine
        });
        counters_.values(wanted_[GpuDedicated].id, [&](std::wstring_view name, double v) {
            if (v > 0 && parseGpuInstance(name, instance)) out[instance.pid].dedicated += (u64)v;
        });
        counters_.values(wanted_[GpuShared].id, [&](std::wstring_view name, double v) {
            if (v > 0 && parseGpuInstance(name, instance)) out[instance.pid].shared += (u64)v;
        });
    }

    State& s_;
    bool discovered_ = false;
    Repeat drives_{kDrivesEvery}, addresses_{kAddressesEvery}, wifi_{kWifiEvery}, battery_{kBatteryEvery};

    std::map<u32, KnownDrive> known_;                          // by PhysicalDrive number
    std::vector<std::shared_ptr<const DiskDevice>> retired_;   // gone, but perhaps still in the sampler's hands
    std::map<int, KnownVolume> volumes_;                       // by drive letter (0 = A)
    u64 lastDevice_ = 0;

    HANDLE wlan_ = nullptr;
    bool haveWifi_ = false;   // the list that was handed out last is not empty

    enum { Clock, GpuEngine, GpuDedicated, GpuShared, WantedCount };
    struct WantedCounter {
        const wchar_t* path;
        bool everyInstance;
        int id = -1;   // CounterSet id; -1 = could not be added (yet)
    };
    std::array<WantedCounter, WantedCount> wanted_{{
        {L"\\Processor Information(_Total)\\% Processor Performance", false},
        {L"\\GPU Engine(*)\\Utilization Percentage", true},
        {L"\\GPU Process Memory(*)\\Dedicated Usage", true},
        {L"\\GPU Process Memory(*)\\Shared Usage", true},
    }};
    double counterRetry_ = 0, counterPause_ = kFirstCounterRetry;
    CounterSet counters_;
    GpuKernel gpuKernel_;
};

void SlowLane::threadMain(std::shared_ptr<State> state) {
    State& s = *state;
    SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" slow lane");
    setThreadRole(ThreadRole::Background);
    // An empty card reader must not make Windows ask for a disk. For this thread, the only one that looks.
    SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, nullptr);
    {
        std::unique_ptr<Work> work;
        for (bool done = false; !done;) {
            try {
                if (!work) work = std::make_unique<Work>(s);
                work->loop();
                done = true;
            } catch (const std::exception&) {
                // Out of memory, as a rule. Everything this lane fetches is a nicety: pause, then go on.
                std::unique_lock lk(s.mu);
                done = s.wakeCv.wait_for(lk, kPauseAfterFailure, [&] { return s.stop; });
            }
        }
    }   // (the components are let go of here, while the lane's owner still waits for it: that can hang as well)
    {
        std::lock_guard lk(s.mu);
        s.running = false;
    }
    s.doneCv.notify_all();
}

SlowLane::SlowLane() : state_(std::make_shared<State>()) {
    state_->running = true;
    try {
        thread_ = std::thread(threadMain, state_);
    } catch (const std::exception&) {
        state_->running = false;   // Windows cannot give us another thread: the results stay empty
    }
}

SlowLane::~SlowLane() {
    if (!thread_.joinable()) return;
    State& s = *state_;
    bool ended = false;
    {
        std::unique_lock lk(s.mu);
        s.stop = true;
        s.wakeCv.notify_all();
        ended = s.doneCv.wait_for(lk, std::chrono::milliseconds(kStopMs), [&] { return !s.running; });
    }
    if (ended)
        thread_.join();
    else
        thread_.detach();
}

SlowResults SlowLane::results() const {
    std::lock_guard lk(state_->mu);
    return state_->results;
}

void SlowLane::kick() {
    {
        std::lock_guard lk(state_->mu);
        state_->wake = true;
    }
    state_->wakeCv.notify_all();
}

void SlowLane::noteHardware(bool wifiAdapter, bool battery) {
    state_->wifiAdapter.store(wifiAdapter);
    state_->battery.store(battery);
}

void SlowLane::enableCounters(bool on) {
    state_->counters.store(on);
}

bool SlowLane::countersEnabled() const {
    return state_->counters.load();
}

bool SlowLane::waitForDiscovery(u32 timeoutMs) {
    State& s = *state_;
    std::unique_lock lk(s.mu);
    s.doneCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return s.discovered || !s.running; });
    return s.discovered;
}

bool SlowLane::collectOnce(u32 timeoutMs) {
    State& s = *state_;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock lk(s.mu);
    // Rates need two collections, so there has to be a cycle before the one that counts.
    if (!s.begun && !s.wake) {
        s.wake = true;
        s.wakeCv.notify_all();
    }
    if (!s.doneCv.wait_until(lk, until, [&] { return s.finished >= 1 || !s.running; }) || !s.running) return false;
    // One that begins after this request, not one that is under way.
    const u64 mine = s.begun + 1;
    s.everything = s.wake = true;
    s.wakeCv.notify_all();
    s.doneCv.wait_until(lk, until, [&] { return s.finished >= mine || !s.running; });
    return s.finished >= mine;
}

}   // namespace tw
