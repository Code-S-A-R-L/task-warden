// Version numbers for the resource scripts, <major>.<minor>.<patch>.<build number>: the first three
// from CMakeLists.txt (as definitions), the last from the header build.ps1 writes.
#include "build_info.h"

#define TW_RC_STR_(x) #x
#define TW_RC_STR(x) TW_RC_STR_(x)
#define TW_RC_NUMBERS TW_RC_STR(TW_VERSION_MAJOR) "." TW_RC_STR(TW_VERSION_MINOR) "." TW_RC_STR(TW_VERSION_PATCH)
#define TW_RC_VERSION TW_VERSION_MAJOR,TW_VERSION_MINOR,TW_VERSION_PATCH,TW_BUILD_NUMBER
#define TW_RC_VERSION_TEXT TW_RC_NUMBERS "." TW_RC_STR(TW_BUILD_NUMBER)

// What a file's properties say of the kind of build it is: a debug build; one of sources that have no
// number of their own (TW_BUILD_LOCAL, see build.ps1); one without any number. buildOfFile in
// src/core/buildinfo.cpp reads the two flags, and "BuildSources" in versioninfo.rc.
#ifdef TW_DEBUG_BUILD
#define TW_RC_DEBUG_FLAG VS_FF_DEBUG
#define TW_RC_NUMBERED_TEXT TW_RC_NUMBERS " build " TW_RC_STR(TW_BUILD_NUMBER) ", debug (" TW_BUILD_TIME ")"
#define TW_RC_LOCAL_TEXT TW_RC_NUMBERS " build " TW_RC_STR(TW_BUILD_NUMBER) " + local changes (" TW_BUILD_SOURCES "), debug (" TW_BUILD_TIME ")"
#define TW_RC_UNNUMBERED_TEXT TW_RC_NUMBERS ", unnumbered build, debug"
#else
#define TW_RC_DEBUG_FLAG 0x0L
#define TW_RC_NUMBERED_TEXT TW_RC_NUMBERS " build " TW_RC_STR(TW_BUILD_NUMBER) " (" TW_BUILD_TIME ")"
#define TW_RC_LOCAL_TEXT TW_RC_NUMBERS " build " TW_RC_STR(TW_BUILD_NUMBER) " + local changes (" TW_BUILD_SOURCES "), " TW_BUILD_TIME
#define TW_RC_UNNUMBERED_TEXT TW_RC_NUMBERS ", unnumbered build"
#endif
#if TW_BUILD_NUMBER == 0
#define TW_RC_PRIVATE_FLAG VS_FF_PRIVATEBUILD
#define TW_RC_PRIVATE_TEXT "Without a build number"
#define TW_RC_PRODUCT_TEXT TW_RC_UNNUMBERED_TEXT
#elif TW_BUILD_LOCAL
#define TW_RC_PRIVATE_FLAG VS_FF_PRIVATEBUILD
#define TW_RC_PRIVATE_TEXT "With local changes"
#define TW_RC_PRODUCT_TEXT TW_RC_LOCAL_TEXT
#else
#define TW_RC_PRIVATE_FLAG 0x0L
#define TW_RC_PRODUCT_TEXT TW_RC_NUMBERED_TEXT
#endif
