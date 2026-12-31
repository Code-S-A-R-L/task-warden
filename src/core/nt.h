// The one place for what this program uses of the native Windows interface (ntdll) beyond the
// documented headers: structures, information classes, prototypes, and the two helpers that ask
// for a system-wide list and walk it safely. (Only the rescue console, which must do without this
// program's other headers, has the few it needs in its own file.)
//
// Deliberately self-contained. <winternl.h> declares some of the same functions with other
// parameter types, so the two cannot meet in one translation unit; the check below says so when it
// was included first (the other way round the compiler reports the functions as redeclared).
//
// Where the layouts come from: <winternl.h> for the parts Microsoft documents (it gives the size of
// SYSTEM_PROCESS_INFORMATION and SYSTEM_THREAD_INFORMATION and the place of most of their fields),
// the public symbols of ntdll and the kernel, and the phnt headers of System Informer for the
// rest. Every structure states its size and the places of its fields below, so that a slip of the
// keyboard or a packing option stops the build instead of misreading kernel data.
#pragma once

#ifdef _WINTERNL_
#error core/nt.h and <winternl.h> cannot be used in the same source file
#endif

#include "core/common.h"

#ifndef _WIN64
#error Task Warden is a 64-bit program: a 32-bit build would receive kernel data in another layout
#endif

namespace tw::nt {

using NTSTATUS = LONG;
constexpr NTSTATUS kStatusInfoLengthMismatch = (NTSTATUS)0xC0000004L;
constexpr NTSTATUS kStatusNoMemory = (NTSTATUS)0xC0000017L;
constexpr NTSTATUS kStatusBufferTooSmall = (NTSTATUS)0xC0000023L;
constexpr NTSTATUS kStatusBufferOverflow = (NTSTATUS)0x80000005L;
inline bool ok(NTSTATUS s) {
    return s >= 0;
}
// The three ways the kernel says "ask again with a larger buffer".
inline bool bufferTooSmall(NTSTATUS s) {
    return s == kStatusInfoLengthMismatch || s == kStatusBufferTooSmall || s == kStatusBufferOverflow;
}

struct UStr {               // UNICODE_STRING
    USHORT Length;          // bytes
    USHORT MaximumLength;   // bytes
    PWSTR Buffer;
    std::wstring_view view() const {
        return Buffer ? std::wstring_view(Buffer, Length / sizeof(wchar_t)) : std::wstring_view();
    }
};
static_assert(sizeof(UStr) == 0x10 && offsetof(UStr, Buffer) == 0x08);

struct ClientId {   // CLIENT_ID
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
};
static_assert(sizeof(ClientId) == 0x10);

struct IoStatusBlock {   // IO_STATUS_BLOCK
    union {
        NTSTATUS Status;
        PVOID Pointer;
    };
    ULONG_PTR Information;
};
static_assert(sizeof(IoStatusBlock) == 0x10);

// ---------------------------------------------------------------- system information classes
enum class SysInfoClass : ULONG {
    SystemProcessInformation = 5,
    SystemProcessorPerformanceInformation = 8,
    SystemInterruptInformation = 23,
    SystemExtendedProcessInformation = 57,
    SystemExtendedHandleInformation = 64,
    SystemMemoryListInformation = 80,
    SystemProcessIdInformation = 88,
};
using enum SysInfoClass;

struct SystemThreadInfo {   // SYSTEM_THREAD_INFORMATION
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG WaitTime;
    PVOID StartAddress;
    ClientId Client;
    LONG Priority;
    LONG BasePriority;
    ULONG ContextSwitches;
    ULONG ThreadState;
    ULONG WaitReason;
};
static_assert(sizeof(SystemThreadInfo) == 0x50 && offsetof(SystemThreadInfo, StartAddress) == 0x20 &&
              offsetof(SystemThreadInfo, Client) == 0x28 && offsetof(SystemThreadInfo, Priority) == 0x38 &&
              offsetof(SystemThreadInfo, ContextSwitches) == 0x40 && offsetof(SystemThreadInfo, WaitReason) == 0x48);

struct SystemExtendedThreadInfo {   // SYSTEM_EXTENDED_THREAD_INFORMATION
    SystemThreadInfo ThreadInfo;
    PVOID StackBase;
    PVOID StackLimit;
    PVOID Win32StartAddress;
    PVOID TebBase;
    ULONG_PTR Reserved2;
    ULONG_PTR Reserved3;
    ULONG_PTR Reserved4;
};
static_assert(sizeof(SystemExtendedThreadInfo) == 0x88 &&
              offsetof(SystemExtendedThreadInfo, Win32StartAddress) == 0x60);

struct SystemProcessInfo {   // SYSTEM_PROCESS_INFORMATION
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UStr ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
    // followed by NumberOfThreads x SystemThreadInfo (class 5) or SystemExtendedThreadInfo (class 57)
};
static_assert(
    sizeof(SystemProcessInfo) == 0x100 && offsetof(SystemProcessInfo, WorkingSetPrivateSize) == 0x08 &&
    offsetof(SystemProcessInfo, HardFaultCount) == 0x10 && offsetof(SystemProcessInfo, CycleTime) == 0x18 &&
    offsetof(SystemProcessInfo, CreateTime) == 0x20 && offsetof(SystemProcessInfo, KernelTime) == 0x30 &&
    offsetof(SystemProcessInfo, ImageName) == 0x38 && offsetof(SystemProcessInfo, BasePriority) == 0x48 &&
    offsetof(SystemProcessInfo, UniqueProcessId) == 0x50 && offsetof(SystemProcessInfo, HandleCount) == 0x60 &&
    offsetof(SystemProcessInfo, PeakVirtualSize) == 0x70 && offsetof(SystemProcessInfo, PageFaultCount) == 0x80 &&
    offsetof(SystemProcessInfo, WorkingSetSize) == 0x90 && offsetof(SystemProcessInfo, QuotaPagedPoolUsage) == 0xA0 &&
    offsetof(SystemProcessInfo, QuotaNonPagedPoolUsage) == 0xB0 && offsetof(SystemProcessInfo, PagefileUsage) == 0xB8 &&
    offsetof(SystemProcessInfo, PrivatePageCount) == 0xC8 && offsetof(SystemProcessInfo, ReadOperationCount) == 0xD0 &&
    offsetof(SystemProcessInfo, OtherTransferCount) == 0xF8);

struct SystemProcessorPerformanceInfo {   // SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;   // includes IdleTime
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
};
static_assert(sizeof(SystemProcessorPerformanceInfo) == 0x30 &&
              offsetof(SystemProcessorPerformanceInfo, InterruptCount) == 0x28);

struct SystemInterruptInfo {   // SYSTEM_INTERRUPT_INFORMATION
    ULONG ContextSwitches;
    ULONG DpcCount;
    ULONG DpcRate;
    ULONG TimeIncrement;
    ULONG DpcBypassCount;
    ULONG ApcBypassCount;
};
static_assert(sizeof(SystemInterruptInfo) == 0x18);

struct SystemHandleEntryEx {   // SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX
    PVOID Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG GrantedAccess;
    USHORT CreatorBackTraceIndex;
    USHORT ObjectTypeIndex;
    ULONG HandleAttributes;
    ULONG Reserved;
};
static_assert(sizeof(SystemHandleEntryEx) == 0x28 && offsetof(SystemHandleEntryEx, GrantedAccess) == 0x18 &&
              offsetof(SystemHandleEntryEx, ObjectTypeIndex) == 0x1E &&
              offsetof(SystemHandleEntryEx, HandleAttributes) == 0x20);

struct SystemHandleInfoEx {   // SYSTEM_HANDLE_INFORMATION_EX
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    SystemHandleEntryEx Handles[1];
};
static_assert(offsetof(SystemHandleInfoEx, Handles) == 0x10);

struct SystemMemoryListInfo {   // SYSTEM_MEMORY_LIST_INFORMATION
    ULONG_PTR ZeroPageCount;
    ULONG_PTR FreePageCount;
    ULONG_PTR ModifiedPageCount;
    ULONG_PTR ModifiedNoWritePageCount;
    ULONG_PTR BadPageCount;
    ULONG_PTR PageCountByPriority[8];
    ULONG_PTR RepurposedPagesByPriority[8];
    ULONG_PTR ModifiedPageCountPageFile;
};
static_assert(sizeof(SystemMemoryListInfo) == 0xB0 && offsetof(SystemMemoryListInfo, PageCountByPriority) == 0x28);

struct SystemProcessIdInfo {   // SYSTEM_PROCESS_ID_INFORMATION
    HANDLE ProcessId;
    UStr ImageName;
};
static_assert(sizeof(SystemProcessIdInfo) == 0x18);

// ---------------------------------------------------------------- process information classes
enum class ProcInfoClass : ULONG {
    ProcessBasicInformation = 0,
    ProcessWow64Information = 26,
    ProcessBreakOnTermination = 29,
    ProcessIoPriority = 33,
    ProcessPagePriority = 39,
    ProcessHandleInformation = 51,
    ProcessCommandLineInformation = 60,
    ProcessProtectionInformation = 61,
};
using enum ProcInfoClass;

struct ProcessBasicInfo {   // PROCESS_BASIC_INFORMATION
    NTSTATUS ExitStatus;
    PVOID PebBaseAddress;
    ULONG_PTR AffinityMask;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
};
static_assert(sizeof(ProcessBasicInfo) == 0x30 && offsetof(ProcessBasicInfo, PebBaseAddress) == 0x08 &&
              offsetof(ProcessBasicInfo, UniqueProcessId) == 0x20);

struct ProcessHandleEntry {   // PROCESS_HANDLE_TABLE_ENTRY_INFO
    HANDLE HandleValue;
    ULONG_PTR HandleCount;
    ULONG_PTR PointerCount;
    ULONG GrantedAccess;
    ULONG ObjectTypeIndex;
    ULONG HandleAttributes;
    ULONG Reserved;
};
static_assert(sizeof(ProcessHandleEntry) == 0x28 && offsetof(ProcessHandleEntry, GrantedAccess) == 0x18 &&
              offsetof(ProcessHandleEntry, HandleAttributes) == 0x20);

struct ProcessHandleSnapshot {   // PROCESS_HANDLE_SNAPSHOT_INFORMATION
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    ProcessHandleEntry Handles[1];
};
static_assert(offsetof(ProcessHandleSnapshot, Handles) == 0x10);

enum class ThreadInfoClass : ULONG {
    ThreadQuerySetWin32StartAddress = 9,
};
using enum ThreadInfoClass;

// ---------------------------------------------------------------- objects behind handles
enum class ObjectInfoClass : ULONG {
    ObjectNameInformation = 1,
    ObjectTypeInformation = 2,
    ObjectTypesInformation = 3,
};
using enum ObjectInfoClass;

// OBJECT_TYPE_INFORMATION; ObjectTypesInformation returns a list of them, each followed by its name
struct ObjectTypeInfo {
    UStr TypeName;
    ULONG TotalNumberOfObjects;
    ULONG TotalNumberOfHandles;
    ULONG TotalPagedPoolUsage;
    ULONG TotalNonPagedPoolUsage;
    ULONG TotalNamePoolUsage;
    ULONG TotalHandleTableUsage;
    ULONG HighWaterNumberOfObjects;
    ULONG HighWaterNumberOfHandles;
    ULONG HighWaterPagedPoolUsage;
    ULONG HighWaterNonPagedPoolUsage;
    ULONG HighWaterNamePoolUsage;
    ULONG HighWaterHandleTableUsage;
    ULONG InvalidAttributes;
    GENERIC_MAPPING GenericMapping;
    ULONG ValidAccessMask;
    BOOLEAN SecurityRequired;
    BOOLEAN MaintainHandleCount;
    UCHAR TypeIndex;
    CHAR ReservedByte;
    ULONG PoolType;
    ULONG DefaultPagedPoolCharge;
    ULONG DefaultNonPagedPoolCharge;
};
static_assert(sizeof(ObjectTypeInfo) == 0x68 && offsetof(ObjectTypeInfo, GenericMapping) == 0x44 &&
              offsetof(ObjectTypeInfo, TypeIndex) == 0x5A);

constexpr ULONG kObjProtectClose = 0x1;   // OBJ_PROTECT_CLOSE, in the HandleAttributes of the handle tables

// ---------------------------------------------------------------- files
enum class FileInfoClass : ULONG {
    FileProcessIdsUsingFileInformation = 47,
};
using enum FileInfoClass;

struct FileProcessIdsUsingFile {   // FILE_PROCESS_IDS_USING_FILE_INFORMATION
    ULONG NumberOfProcessIdsInList;
    ULONG_PTR ProcessIdList[1];
};
static_assert(offsetof(FileProcessIdsUsingFile, ProcessIdList) == 0x08);

// ---------------------------------------------------------------- functions (all from ntdll)
extern "C" {
NTSTATUS NTAPI NtQuerySystemInformation(SysInfoClass cls, PVOID info, ULONG len, PULONG retLen);
NTSTATUS NTAPI NtQueryInformationProcess(HANDLE process, ProcInfoClass cls, PVOID info, ULONG len, PULONG retLen);
NTSTATUS NTAPI NtQueryInformationThread(HANDLE thread, ThreadInfoClass cls, PVOID info, ULONG len, PULONG retLen);
NTSTATUS NTAPI NtQueryObject(HANDLE handle, ObjectInfoClass cls, PVOID info, ULONG len, PULONG retLen);
NTSTATUS NTAPI NtQueryInformationFile(HANDLE file, IoStatusBlock* ioStatus, PVOID info, ULONG len, FileInfoClass cls);
NTSTATUS NTAPI NtSuspendProcess(HANDLE process);
NTSTATUS NTAPI NtResumeProcess(HANDLE process);
NTSTATUS NTAPI NtDuplicateObject(HANDLE srcProcess, HANDLE srcHandle, HANDLE dstProcess, PHANDLE dstHandle,
                                 ACCESS_MASK access, ULONG attributes, ULONG options);
// Power state straight from the kernel (what powrprof's CallNtPowerInformation forwards to).
NTSTATUS NTAPI NtPowerInformation(POWER_INFORMATION_LEVEL level, PVOID in, ULONG inLen, PVOID out, ULONG outLen);
// For one processor group: `in` points to its number (a USHORT).
NTSTATUS NTAPI NtQuerySystemInformationEx(SysInfoClass cls, PVOID in, ULONG inLen, PVOID info, ULONG len,
                                          PULONG retLen);
// Tokens without advapi32: whether this program is elevated must be known before anything is known
// about that library.
NTSTATUS NTAPI NtOpenProcessToken(HANDLE process, ACCESS_MASK access, PHANDLE token);
NTSTATUS NTAPI NtQueryInformationToken(HANDLE token, TOKEN_INFORMATION_CLASS cls, PVOID info, ULONG len, PULONG retLen);
ULONG NTAPI RtlNtStatusToDosError(NTSTATUS status);
// One character in lower case, by the tables of Windows itself: in every session, without any other library.
WCHAR NTAPI RtlDowncaseUnicodeChar(WCHAR character);
NTSTATUS NTAPI RtlGetVersion(RTL_OSVERSIONINFOW* info);   // for its answer see core/nt_version.h
// Address formatting without Winsock. Both write a terminated string and return the address of its end.
PWSTR NTAPI RtlIpv4AddressToStringW(const void* addr, PWSTR out);
PWSTR NTAPI RtlIpv6AddressToStringW(const void* addr, PWSTR out);
}

// Thread states / wait reasons (KTHREAD_STATE / KWAIT_REASON)
constexpr ULONG ThreadStateReady = 1;
constexpr ULONG ThreadStateRunning = 2;
constexpr ULONG ThreadStateStandby = 3;   // chosen as the next one to run on a processor
constexpr ULONG ThreadStateWaiting = 5;
constexpr ULONG ThreadStateDeferredReady = 7;   // ready, but not yet given to a processor
constexpr ULONG WaitReasonSuspended = 5;

const wchar_t* threadStateName(ULONG state);
const wchar_t* waitReasonName(ULONG reason);

// ---------------------------------------------------------------- system-wide lists
// Asks NtQuerySystemInformation for a list, enlarging `buf` until the answer fits, and returns the
// status. `valid` receives how many bytes of the buffer are the answer: what lies behind them is
// left over from earlier calls. The process list contains addresses within the buffer it was
// written to, so `buf` must stay where it is while the list is read.
NTSTATUS querySystemInfo(SysInfoClass cls, std::vector<u8>& buf, size_t* valid = nullptr);

// Walks the process list that classes 5 and 57 return. The list is a chain of offsets and counts;
// each is checked against the number of bytes that are really there before it is used, so a list
// in a layout this program does not know ends the walk instead of running off the buffer.
// Allocates nothing and calls nothing.
//
//     nt::ProcessWalk walk(buf.data(), valid, nt::SystemProcessInformation);
//     while (const nt::SystemProcessInfo* p = walk.next()) ...
class ProcessWalk {
public:
    ProcessWalk(const void* list, size_t bytes, SysInfoClass cls)
        : begin_(static_cast<const u8*>(list)), bytes_(bytes),
          extended_(cls == SysInfoClass::SystemExtendedProcessInformation) {}

    // The next process, or nullptr when there are no more, or no more that make sense: see damaged().
    const SystemProcessInfo* next() {
        current_ = nullptr;
        if (done_) return nullptr;
        const size_t left = bytes_ - at_,
                     threadSize = extended_ ? sizeof(SystemExtendedThreadInfo) : sizeof(SystemThreadInfo);
        const auto* p = reinterpret_cast<const SystemProcessInfo*>(begin_ + at_);
        if (left < sizeof(SystemProcessInfo) || p->NumberOfThreads > (left - sizeof(SystemProcessInfo)) / threadSize) {
            done_ = damaged_ = true;
            return nullptr;
        }
        const size_t step = p->NextEntryOffset;
        if (!step)
            done_ = true;
        else if (step < sizeof(SystemProcessInfo) + p->NumberOfThreads * threadSize || step > left ||
                 step % alignof(SystemProcessInfo))
            done_ = damaged_ = true;
        else
            at_ += step;
        return current_ = p;
    }
    // The walk ended early because an offset or a count did not fit the data.
    bool damaged() const { return damaged_; }

    // About the process that next() returned last. An index past the last thread gives nullptr.
    size_t threadCount() const { return current_ ? current_->NumberOfThreads : 0; }
    const SystemThreadInfo* thread(size_t i) const {
        if (i >= threadCount()) return nullptr;
        if (extended_) return &reinterpret_cast<const SystemExtendedThreadInfo*>(current_ + 1)[i].ThreadInfo;
        return reinterpret_cast<const SystemThreadInfo*>(current_ + 1) + i;
    }
    const SystemExtendedThreadInfo* extendedThread(size_t i) const {   // class 57 only
        return extended_ && i < threadCount() ? reinterpret_cast<const SystemExtendedThreadInfo*>(current_ + 1) + i
                                              : nullptr;
    }
    // Its image name; empty for the idle process, and when it does not lie within the list.
    std::wstring_view imageName() const {
        if (!current_) return {};
        const UStr& name = current_->ImageName;
        const ULONG_PTR text = reinterpret_cast<ULONG_PTR>(name.Buffer), first = reinterpret_cast<ULONG_PTR>(begin_);
        if (text < first || text - first > bytes_ || name.Length > bytes_ - (text - first)) return {};
        return name.view();
    }

private:
    const u8* begin_;
    size_t bytes_;
    bool extended_;
    size_t at_ = 0;   // where the next process starts; never more than bytes_
    const SystemProcessInfo* current_ = nullptr;
    bool done_ = false;
    bool damaged_ = false;
};

}   // namespace tw::nt
