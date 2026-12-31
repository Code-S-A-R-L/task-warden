// Not a test program but a check made by the linker: this and core/rescue_console.cpp are linked with
// ntdll and kernel32 and nothing else (see CMakeLists.txt). A call from the rescue console into another
// library, or into the rest of the program, does not get past that.
#include "core/rescue_console.h"

int main() {
    return tw::rescueEnd(0, false, true, nullptr, 0);
}   // (a dry run: it ends nothing)
