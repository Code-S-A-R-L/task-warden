// The processes Windows cannot do without, by name. One list for the window and for the rescue console,
// which must agree on what may be ended; nothing but names in here, so that the console, which depends on
// no other part of the program, can include it.
//
// The names come second. Windows itself knows which processes stop the computer when they end
// (ProcessBreakOnTermination), and when it answers, its answer is the one that counts - with one exception,
// kVitalUnmarked. The names are for when it will not say.
//
// What speaks for a process then: it runs the file of that name in System32, and it is where and when
// Windows starts that one. The file alone proves nothing: anybody can start System32\lsass.exe, keep it
// suspended and put another program into its memory. What nobody without the rights to change Windows can
// do is to start it in session 0, or before Windows has started its own in that session. So one of
// kVitalInSession0 has to run in session 0, and any other has to be the oldest process of its name in its session.
#pragma once

namespace tw {

inline constexpr const wchar_t* kVitalPrograms[] = {L"csrss.exe",    L"wininit.exe", L"winlogon.exe", L"smss.exe",
                                                    L"services.exe", L"lsass.exe",   L"lsaiso.exe"};
// Of these, the ones there is one of for the whole computer. (csrss.exe and winlogon.exe run in every session.)
inline constexpr const wchar_t* kVitalInSession0[] = {L"wininit.exe", L"smss.exe", L"services.exe", L"lsass.exe",
                                                      L"lsaiso.exe"};
// The one Windows does not mark although much depends on it: without it the session ends, with everything in
// it that has not been saved. It counts by its file also when Windows says "not marked" - as long as it does
// not run as somebody else than Windows itself.
inline constexpr wchar_t kVitalUnmarked[] = L"winlogon.exe";

// Counts when the process has no file at all: the kernel runs these itself, in session 0. A program always
// has a file, so it cannot be one of them, whatever it is called.
// (The compression store has had both names in releases of Windows.)
inline constexpr const wchar_t* kVitalKernelProcesses[] = {L"System", L"Registry", L"Memory Compression",
                                                           L"MemCompression", L"Secure System"};

}   // namespace tw
