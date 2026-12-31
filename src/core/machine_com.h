// COM on the calling thread, for a call into a part of Windows that is made of it: a shortcut, an
// administrator question, the Task Scheduler, UI Automation.
#pragma once

#include <objbase.h>

#include "core/common.h"

namespace tw {

// COM on the calling thread, for as long as this object lives, in the kind of apartment asked for:
// COINIT_APARTMENTTHREADED, which the shell wants, or COINIT_MULTITHREADED. A thread that is in an
// apartment of the other kind already is left as it is: entered() is false then, but COM can be used
// on it all the same. When COM cannot be had at all, both are false.
class ComApartment {
public:
    explicit ComApartment(DWORD kind)
        : hr_(haveDll(L"ole32.dll") ? CoInitializeEx(nullptr, kind | COINIT_DISABLE_OLE1DDE) : E_NOTIMPL) {}
    ~ComApartment() {
        if (entered()) CoUninitialize();   // (the failed call of a thread in the other kind must not be balanced)
    }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    // the thread is in the kind asked for
    bool entered() const noexcept { return SUCCEEDED(hr_); }
    bool usable() const noexcept { return entered() || hr_ == RPC_E_CHANGED_MODE; }   // ... or in the other: COM works
    HRESULT result() const noexcept { return hr_; }

private:
    HRESULT hr_;
};

// The one the shell wants. When it cannot be had, ready() is false and the thread is left as it is.
class ShellApartment : public ComApartment {
public:
    ShellApartment() : ComApartment(COINIT_APARTMENTTHREADED) {}
    bool ready() const noexcept { return entered(); }
};

}   // namespace tw
