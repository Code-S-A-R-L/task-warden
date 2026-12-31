// What the capture from boot (core/bootcapture.h) has to do with besides the registry: where its trace
// files go, and the sessions themselves.
#pragma once

#include "core/common.h"

namespace tw {

struct TraceFileSession;   // core/tracefile.h

// (See Machine::bootSessions for whose they are.)
class BootSessions {
public:
    // Why this process may not touch the capture; empty: it may.
    virtual std::wstring refusal() const = 0;
    // Of the trace files. Empty: it cannot be told.
    virtual std::wstring folder() const = 0;
    virtual std::wstring start(const TraceFileSession& s) = 0;           // an error message, or nothing
    virtual u32 stop(const std::wstring& name) = 0;                      // a Win32 error code
    virtual std::optional<bool> running(const std::wstring& name) = 0;   // nothing: it cannot be told

protected:
    ~BootSessions() = default;
};

}   // namespace tw
