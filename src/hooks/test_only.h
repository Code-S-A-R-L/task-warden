// Included first by every source file in this folder, and by nothing else.
//
// This folder has what the tests need inside the programs they drive: a sandbox, a script for the window,
// failures made on purpose, measurements. It is linked into taskwarden-test.exe, tw-test.exe and the
// console tests. taskwarden.exe and tw.exe, the programs that are handed out, are made of the same object
// files without these; the build looks into them for the names of the switches here, and fails when it
// finds one (res/test_switches.cmake).
//
// The files are named after what they reach into: core_ is for all of them, app_ for the windowed
// program, cli_ for the command line tool. The places they plug into are in core/seams.h, ui/seams.h,
// app/seams.h and MoreOptions in cli/cli.h, and there are no others.
#pragma once

#ifndef TW_TEST_HOOKS
#error "src/hooks belongs to the test programs: CMakeLists.txt compiles it for them, with TW_TEST_HOOKS defined."
#endif
