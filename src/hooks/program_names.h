// What the two test programs are called: the file names, as plain text macros, for the resource scripts and
// for the code here. The resource compiler reads #define lines and little else, so there must be nothing
// else in here. (CMakeLists.txt names the files after its targets, taskwarden-test and tw-test.)
#ifndef TW_TEST_PROGRAM_NAMES_H
#define TW_TEST_PROGRAM_NAMES_H

#define TW_TEST_GUI_EXE "taskwarden-test.exe"
#define TW_TEST_CLI_EXE "tw-test.exe"
// In the properties of the files.
#define TW_TEST_MARK "Test program, not for use"

#endif
