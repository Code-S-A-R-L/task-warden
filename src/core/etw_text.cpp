// How the events of the live trace read: names, results and details, as the Events page and
// `tw trace` show them. Nothing here has anything to do with tracing itself (core/etw.cpp).
#include "core/etw.h"

namespace tw {

const wchar_t* EventTracer::className(EvClass c) {
    static const wchar_t* names[] = {L"Process", L"Image", L"File", L"Registry", L"Network", L"Disk"};
    static_assert(_countof(names) == (size_t)EvClass::Count, "class name table out of sync");
    return (int)c < (int)EvClass::Count ? names[(int)c] : L"";
}

const wchar_t* EventTracer::opName(EvOp op) {
    static const wchar_t* names[] = {L"",
                                     L"Process Start",
                                     L"Process Exit",
                                     L"Load Image",
                                     L"Unload Image",
                                     L"CreateFile",
                                     L"ReadFile",
                                     L"WriteFile",
                                     L"CloseFile",
                                     L"Cleanup",
                                     L"FlushBuffers",
                                     L"SetInformation",
                                     L"Delete",
                                     L"Rename",
                                     L"QueryInformation",
                                     L"FileSystemControl",
                                     L"QueryDirectory",
                                     L"NotifyChangeDirectory",
                                     L"RegCreateKey",
                                     L"RegOpenKey",
                                     L"RegDeleteKey",
                                     L"RegQueryKey",
                                     L"RegSetValue",
                                     L"RegDeleteValue",
                                     L"RegQueryValue",
                                     L"RegEnumKey",
                                     L"RegEnumValue",
                                     L"RegQueryMultipleValue",
                                     L"RegSetInfoKey",
                                     L"RegFlushKey",
                                     L"RegCloseKey",
                                     L"TCP Connect",
                                     L"TCP Accept",
                                     L"TCP Send",
                                     L"TCP Receive",
                                     L"TCP Disconnect",
                                     L"TCP Retransmit",
                                     L"TCP Reconnect",
                                     L"UDP Send",
                                     L"UDP Receive",
                                     L"Disk Read",
                                     L"Disk Write"};
    static_assert(_countof(names) == (size_t)EvOp::Count, "operation name table out of sync");
    return (int)op < (int)EvOp::Count ? names[(int)op] : L"";
}

// The few words a column has room for, as people who read such lists know them. (Windows' own text
// for a status, see ntStatusMessage, is a sentence or two, and looking it up loads a module's
// messages: nothing to do for every row that is drawn.) In numerical order.
std::wstring EventTracer::statusText(u32 status) {
    switch (status) {
        case kStatusUnknown: return L"";
        case 0x00000000: return L"SUCCESS";
        case 0x00000103: return L"PENDING";
        case 0x00000104: return L"REPARSE";
        case 0x0000010B: return L"NOTIFY CLEANUP";
        case 0x0000010C: return L"NOTIFY ENUM DIR";
        case 0x80000005: return L"BUFFER OVERFLOW";
        case 0x80000006: return L"NO MORE FILES";
        case 0x8000001A: return L"NO MORE ENTRIES";
        case 0xC000000D: return L"INVALID PARAMETER";
        case 0xC000000F: return L"NO SUCH FILE";
        case 0xC0000010: return L"INVALID DEVICE REQUEST";
        case 0xC0000011: return L"END OF FILE";
        case 0xC0000022: return L"ACCESS DENIED";
        case 0xC0000023: return L"BUFFER TOO SMALL";
        case 0xC0000033: return L"NAME INVALID";
        case 0xC0000034: return L"NAME NOT FOUND";
        case 0xC0000035: return L"NAME COLLISION";
        case 0xC000003A: return L"PATH NOT FOUND";
        case 0xC0000043: return L"SHARING VIOLATION";
        case 0xC0000054: return L"FILE LOCK CONFLICT";
        case 0xC0000055: return L"LOCK NOT GRANTED";
        case 0xC0000056: return L"DELETE PENDING";
        case 0xC0000061: return L"PRIVILEGE NOT HELD";
        case 0xC000007F: return L"DISK FULL";
        case 0xC00000BA: return L"IS DIRECTORY";
        case 0xC00000BB: return L"NOT SUPPORTED";
        case 0xC0000101: return L"DIRECTORY NOT EMPTY";
        case 0xC0000103: return L"NOT A DIRECTORY";
        case 0xC0000120: return L"CANCELLED";
        case 0xC0000121: return L"CANNOT DELETE";
        case 0xC000017C: return L"KEY DELETED";
        case 0xC0000185: return L"IO DEVICE ERROR";
        case 0xC0000279: return L"IO REPARSE TAG NOT HANDLED";
        default: return format(L"0x%08X", status);
    }
}

std::wstring EventTracer::detail(const TraceEvent& e) {
    switch (e.op) {
        case EvOp::ProcessStart: return format(L"Parent PID: %llu", e.a);
        case EvOp::ProcessExit: return format(L"Exit code: %d (0x%08X)", (int)(u32)e.a, (u32)e.a);
        case EvOp::ImageLoad:
        case EvOp::ImageUnload: return format(L"Base: 0x%llX, Size: %s", e.a, fmtBytes(e.b).c_str());
        case EvOp::FileCreate: {
            static const wchar_t* disp[] = {L"Supersede", L"Open", L"Create", L"OpenIf", L"Overwrite", L"OverwriteIf"};
            u32 options = (u32)e.a, d = options >> 24;
            u32 attrs = (u32)e.b, share = (u32)(e.b >> 32);
            std::wstring s =
                format(L"Disposition: %s, Options: 0x%X", d < _countof(disp) ? disp[d] : L"?", options & 0x00FFFFFF);
            if (attrs) s += format(L", Attributes: 0x%X", attrs);
            std::wstring sh;
            if (share & FILE_SHARE_READ) sh += L"Read ";
            if (share & FILE_SHARE_WRITE) sh += L"Write ";
            if (share & FILE_SHARE_DELETE) sh += L"Delete ";
            s += L", ShareMode: " + (sh.empty() ? std::wstring(L"None") : trim(sh));
            return s;
        }
        case EvOp::FileRead:
        case EvOp::FileWrite:
        case EvOp::DiskRead:
        case EvOp::DiskWrite: return format(L"Offset: %s, Length: %s", fmtCount(e.a).c_str(), fmtCount(e.b).c_str());
        case EvOp::FileSetInfo:
        case EvOp::FileQueryInfo:
        case EvOp::FileDelete:
        case EvOp::FileRename: return format(L"Information class: %llu", e.a);
        case EvOp::FileFsControl: return format(L"Control code: 0x%llX", e.a);
        case EvOp::RegEnumKey:
        case EvOp::RegEnumValue: return format(L"Index: %llu", e.a);
        case EvOp::TcpSend:
        case EvOp::TcpReceive:
        case EvOp::UdpSend:
        case EvOp::UdpReceive:
        case EvOp::TcpRetransmit: return format(L"Length: %s", fmtCount(e.a).c_str());
        default: return {};
    }
}

}   // namespace tw
