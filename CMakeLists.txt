cmake_minimum_required(VERSION 3.24)
# The version is written here and nowhere else: the code gets it as TASKWARDEN_VERSION, the resource
# scripts as numbers (res/version.rc.h), and the manifests are filled in with it below.
project(TaskWarden VERSION 1.0.0 LANGUAGES CXX)

# 64-bit Intel and AMD processors only. The kernel structures in the code, the registry views it asks
# for and the manifests all say so.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM")
    message(FATAL_ERROR "Task Warden is built for x64. This compiler makes programs for ${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}.")
endif()
get_property(TW_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT TW_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Release or Debug" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# At most four programs are linked at a time. A link takes several hundred megabytes, and Ninja would
# otherwise start one for every processor: the console tests alone are more than thirty programs.
set_property(GLOBAL PROPERTY JOB_POOLS tw_link=4)
set(CMAKE_JOB_POOL_LINK tw_link)

# Builds that look for defects. What they make is not for use, and none of them is made by build.ps1: each
# belongs in a build folder of its own. What they are for is in .github/workflows/build.yml, which runs
# all three on every push.
#   -DTW_ANALYZE=ON   the compiler's static analysis reads src/core and src/ui, and what it objects to is an
#                     error:  cmake --build <folder> --target twcore twui
#   -DTW_ASAN=ON      the libraries and the console tests check every access to memory while they run
#                     (AddressSanitizer). For ctest, together with -DTW_BUILD_TESTS=ON
#   -DTW_FUZZ=ON      the targets in tests/fuzz with libFuzzer, which looks for inputs that break the readers
#                     of what other people have written (with AddressSanitizer, too)
option(TW_ANALYZE "Have the compiler's static analysis read src/core and src/ui, its warnings as errors" OFF)
option(TW_ASAN "Build the libraries and the console tests with AddressSanitizer" OFF)
option(TW_FUZZ "Build the fuzz targets in tests/fuzz with libFuzzer and AddressSanitizer" OFF)
option(TW_BUILD_TESTS "Build the console tests" OFF)
if(TW_FUZZ AND TW_BUILD_TESTS)
    message(FATAL_ERROR "TW_FUZZ and TW_BUILD_TESTS need a build folder each: everything in a build with TW_FUZZ is made for libFuzzer.")
endif()
if(TW_ANALYZE AND (TW_ASAN OR TW_FUZZ))
    message(FATAL_ERROR "TW_ANALYZE needs a build folder of its own.")
endif()
if(TW_ASAN OR TW_FUZZ)
    set(TW_SANITIZED ON)
    # What AddressSanitizer cannot be combined with, and CMake gives a Debug build unasked: the run-time
    # checks of the compiler's own, and linking in parts.
    string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REGEX REPLACE "/INCREMENTAL(:YES)?( |$)" "/INCREMENTAL:NO\\2" CMAKE_EXE_LINKER_FLAGS_DEBUG "${CMAKE_EXE_LINKER_FLAGS_DEBUG}")
else()
    set(TW_SANITIZED OFF)
endif()

# Static CRT: the exe has no redistributable dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# CMake links user32, shell32, comdlg32 and others into every program unasked. Without them a function
# of a library that is not named below is a link error, and not one more DLL the program needs to start.
set(CMAKE_CXX_STANDARD_LIBRARIES "")

# The oldest Windows this runs on is Windows 10 version 1809 (build 17763), which is what this
# NTDDI_VERSION stands for. What came later is not declared then, so it cannot be used by mistake: it
# has to be fetched by name while the program runs, with an answer for when it is not there.
add_compile_definitions(
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006
    TASKWARDEN_VERSION="${PROJECT_VERSION}"
    TW_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} TW_VERSION_MINOR=${PROJECT_VERSION_MINOR} TW_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    $<$<CONFIG:Debug>:TW_DEBUG_BUILD>
)
add_compile_options(/W4 /permissive- /utf-8 /MP /Zc:__cplusplus /EHsc
    /wd4201   # nameless struct/union (NT headers)
    /wd4324   # structure padded due to alignment
)
# A warning ends the build: nobody reads the ones that do not. A newer compiler may know warnings this
# code has never seen; -DTW_WARNINGS_AS_ERRORS=OFF gets past them.
option(TW_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
set(CMAKE_COMPILE_WARNING_AS_ERROR ${TW_WARNINGS_AS_ERRORS})
# Exploit mitigations, in every configuration:
#   /sdl            the compiler's extra security checks (and its warnings about unsafe calls, as errors)
#   /guard:cf       control-flow guard: an indirect call can only land on a real function
#   /guard:ehcont   exception handling can only continue at a real continuation point
#   /GS             stack-buffer overrun checks (the default; stated so that it stays)
add_compile_options(/sdl /GS)
#   /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT   address randomisation and no-execute memory (the defaults; stated)
#   /CETCOMPAT      hardware shadow stacks: a return can only go back to its caller
#   /DEPENDENTLOADFLAG:0x800   DLLs named in the import table are looked for in System32 only
#                   (LOAD_LIBRARY_SEARCH_SYSTEM32), never beside the program or in the current folder
# Release is what is handed out: optimised across all files, with symbols beside it (a .pdb file), so
# that the address in a crash note can be turned into a line of code. (Debug has CMake's own switches.)
#   /PDBALTPATH     the program names its symbol file without the folder it was built in
#   /Brepro         no time of day in the file: the same sources and compiler give the same bytes
if(TW_SANITIZED)
    # None of the mitigations here: they protect a program in use, and the libraries that come with the
    # compiler for this are not made for all of them. One would stop the program from starting: the
    # sanitizer is a DLL (also with the static C runtime), and it lies beside the compiler, not in
    # System32, where /DEPENDENTLOADFLAG has Windows look. It is found on the PATH: a developer prompt
    # has it there, and ctest puts it there (see tw_add_test below).
    add_compile_options(/fsanitize=address /Zi)   # (/Zi: so that a report can name the places in the code)
    add_link_options(/DEBUG /INCREMENTAL:NO)
    if(TW_FUZZ)
        add_compile_options(/fsanitize=fuzzer)    # (everywhere: libFuzzer goes by which code an input reaches)
    endif()
elseif(TW_ANALYZE)
    add_compile_options("$<$<CONFIG:Release>:/O2>")
else()
    add_compile_options(/guard:cf /guard:ehcont)
    add_link_options(/guard:cf /guard:ehcont /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT /DEPENDENTLOADFLAG:0x800)
    add_compile_options("$<$<CONFIG:Release>:/O2;/GL;/Gw;/Gy;/Zi>")
    add_link_options("$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF;/DEBUG;/PDBALTPATH:%_PDB%;/Brepro>")
endif()

# ---------------------------------------------------------------- generated files
# The build number: build.ps1 writes generated/build_info.h before every build. A build made
# without it (cmake run by hand) calls itself an unnumbered build.
set(TW_GENERATED ${CMAKE_BINARY_DIR}/generated)
if(NOT EXISTS ${TW_GENERATED}/build_info.h)
    file(WRITE ${TW_GENERATED}/build_info.h
        "// Placeholder: this build was not made by build.ps1.\n#define TW_BUILD_NUMBER 0\n#define TW_BUILD_LOCAL 0\n#define TW_BUILD_TIME \"\"\n#define TW_BUILD_SOURCES \"\"\n#define TW_BUILD_TOOLS \"\"\n")
endif()
# The manifests, with the version filled in.
foreach(name taskwarden tw)
    configure_file(res/${name}.manifest ${TW_GENERATED}/${name}.embedded.manifest @ONLY)
endforeach()
# What a resource script pulls in with anything but #include is invisible to the build otherwise. (Each
# windowed program carries the fingerprint of the command line tool made with it, which is made below, once
# there is one.)
foreach(suffix "" "-test")
    set_source_files_properties(res/taskwarden${suffix}.rc PROPERTIES OBJECT_DEPENDS
        "${TW_GENERATED}/taskwarden.embedded.manifest;${CMAKE_SOURCE_DIR}/res/controls.manifest;${CMAKE_SOURCE_DIR}/res/taskwarden.ico;${TW_GENERATED}/tw${suffix}_sha256.txt")
    set_source_files_properties(res/tw${suffix}.rc PROPERTIES OBJECT_DEPENDS
        "${TW_GENERATED}/tw.embedded.manifest;${CMAKE_SOURCE_DIR}/res/taskwarden.ico")
endforeach()
set_source_files_properties(tests/harness.rc PROPERTIES OBJECT_DEPENDS "${TW_GENERATED}/tw.embedded.manifest")

# ---------------------------------------------------------------- who may use whom
# src/core knows nothing of the rest, the widget toolkit in src/ui only core, the command line tool
# only core. src/views stands below src/app: the interfaces a page needs are in src/views, and src/app
# implements them. src/hooks, which has what the tests need inside the programs, may use all of them, and
# none of them knows of it. Every folder is on the include path of the others' compilers, so this is what
# says no.
function(tw_check_layer folder)   # tw_check_layer(ui app views cli): no file in src/ui includes one of those
    file(GLOB files src/${folder}/*.cpp src/${folder}/*.h)
    list(JOIN ARGN "|" others)
    foreach(file ${files})
        file(STRINGS ${file} wrong REGEX "^[ \t]*#[ \t]*include[ \t]+\"(${others})/")
        if(wrong)
            message(FATAL_ERROR "${file} must not include this: ${wrong}\n(src/${folder} stands below ${ARGN})")
        endif()
    endforeach()
endfunction()
tw_check_layer(core ui views app cli hooks)
tw_check_layer(ui views app cli hooks)
tw_check_layer(cli ui views app hooks)
tw_check_layer(views app cli hooks)
tw_check_layer(app cli hooks)

# The places where src/hooks puts something of its own in the place of the real thing are listed in two
# headers. Beside it only the files that go by one of them include these: what nobody else can name, nobody
# else can change. Nor does any other file go by the definition that tells the compiler of src/hooks that it
# works for a test program: the programs differ by which files are linked, and by nothing inside one.
file(GLOB_RECURSE TW_ALL_SOURCES ${CMAKE_SOURCE_DIR}/src/*.cpp ${CMAKE_SOURCE_DIR}/src/*.h)
list(FILTER TW_ALL_SOURCES EXCLUDE REGEX "/src/hooks/")
set(TW_SEAM_core_seams machine.cpp common_paths.cpp common_dllpolicy.cpp resilience_budget.cpp)
set(TW_SEAM_app_seams main.cpp instance.cpp mainwindow.cpp)
foreach(file ${TW_ALL_SOURCES})
    get_filename_component(name ${file} NAME)
    foreach(folder core app)
        file(STRINGS ${file} uses REGEX "^[ \t]*#[ \t]*include[ \t]+\"${folder}/seams\\.h\"")
        if(uses AND NOT name IN_LIST TW_SEAM_${folder}_seams)
            message(FATAL_ERROR "${file} must not include ${folder}/seams.h: see the comment above this check in CMakeLists.txt.")
        endif()
    endforeach()
    file(STRINGS ${file} uses REGEX "TW_TEST_HOOKS")
    if(uses)
        message(FATAL_ERROR "${file} goes by TW_TEST_HOOKS, which is for src/hooks alone.")
    endif()
endforeach()

# ---------------------------------------------------------------- core (no UI)
file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp src/core/*.h)
add_library(twcore STATIC ${CORE_SOURCES})
target_include_directories(twcore PUBLIC src ${TW_GENERATED})
# Conversions that can change a value, which /W4 leaves out (it has C4244 and C4267). This is the code that
# takes lengths out of files and counts from Windows: where a number is made smaller or loses its sign, that
# has to be written down (static_cast), after a check where the number can really be out of range.
# (/w4<number>: that warning, at level 4. At a lower level the headers of the C++ library would be told off.)
target_compile_options(twcore PRIVATE
    /w44242     # to a smaller type
    /w44254     # to a smaller bit field
    /w44365     # between signed and unsigned (in src/core this finds little that is not worth a look)
)
# Hard dependencies: ntdll and kernel32 only. The process starts, and the rescue console works,
# with nothing else. user32, gdi32 and advapi32 are what the windowed program is built on, but they
# are delay-loaded as well: when one of them cannot be loaded (a damaged system, or a session whose
# window manager is out of memory, where any program importing user32 fails to start at all) the
# program notices and falls back to the rescue console instead of never appearing.
target_link_libraries(twcore PUBLIC ntdll kernel32 user32 gdi32 advapi32)
set(TW_FOUNDATION_DLLS user32 gdi32 advapi32)
# Everything else belongs to an optional feature. These DLLs are delay-loaded: none of them is
# touched (or even mapped) until the feature that needs it is first used, and never on the UI thread's
# startup path. A feature whose DLL is missing is skipped (see tw::haveDll) instead of failing the app.
set(TW_OPTIONAL_DLLS
    pdh          # performance counters: Counters page, per-process GPU figures
    iphlpapi     # network interface counters and the connection table
    ws2_32       # reverse name lookups on the Network page
    dnsapi       # reverse DNS
    shell32      # tray icon, "open file location", "run", properties
    shlwapi      # indirect resource strings (service descriptions, packaged-app logos)
    ole32 oleaut32   # COM: Task Scheduler entries on the Startup page, the system "Save as" dialog
    wintrust crypt32 # digital signature checks
    bcrypt       # SHA-256 of a file
    setupapi     # battery health (only on machines with a battery)
    wlanapi      # Wi-Fi network name and signal (only with a Wi-Fi adapter)
    rstrtmgr     # "what is locking this file"
    dbghelp      # process dumps
    dwmapi       # dark title bar, cloaked-window detection
    tdh          # reading the boot-time process trace
    uiautomationcore # telling screen readers and tests what is in the window
    version)     # file version resources
target_link_libraries(twcore PUBLIC ${TW_OPTIONAL_DLLS} taskschd uuid delayimp)
function(tw_delay_load target)
    foreach(dll ${TW_OPTIONAL_DLLS} ${TW_FOUNDATION_DLLS})
        target_link_options(${target} PRIVATE "/DELAYLOAD:${dll}.dll")
    endforeach()
endfunction()

# ---------------------------------------------------------------- GUI
# The widget toolkit is a library of its own that builds on core and on nothing above it.
file(GLOB UI_SOURCES CONFIGURE_DEPENDS src/ui/*.cpp src/ui/*.h)
add_library(twui STATIC ${UI_SOURCES})
target_link_libraries(twui PUBLIC twcore)
file(GLOB APP_SOURCES CONFIGURE_DEPENDS src/views/*.cpp src/views/*.h src/app/*.cpp src/app/*.h)
list(FILTER APP_SOURCES EXCLUDE REGEX "/src/app/main\\.cpp$")
# Everything of it but the entry point, compiled once: the program that is handed out and the one for the
# tests are linked from the same object files.
add_library(twgui OBJECT ${APP_SOURCES})
target_link_libraries(twgui PUBLIC twui)
target_include_directories(twgui PRIVATE res)
# /STACK: every thread starts with 64 KB of its stack committed (of 1 MB reserved, as usual), also the ones
# Windows makes for its own callbacks. A stack grows a page at a time, and a page that Windows has no
# memory for when it is needed ends the whole program on the spot; what a thread uses in ordinary work
# is taken while the memory is there. (The window's and the sampler's threads take more: setThreadRole.)
function(tw_gui_program target)   # tw_gui_program(<target> <resource script and other sources>)
    add_executable(${target} WIN32 src/app/main.cpp ${ARGN})   # (the manifest is embedded by the resource script)
    target_link_libraries(${target} PRIVATE twgui)
    target_include_directories(${target} PRIVATE res)
    target_link_options(${target} PRIVATE /MANIFEST:NO /STACK:1048576,65536)
    tw_delay_load(${target})
endfunction()

# ---------------------------------------------------------------- CLI
file(GLOB CLI_SOURCES CONFIGURE_DEPENDS src/cli/*.cpp src/cli/*.h)
list(FILTER CLI_SOURCES EXCLUDE REGEX "/src/cli/main\\.cpp$")
add_library(twtool OBJECT ${CLI_SOURCES})
target_link_libraries(twtool PUBLIC twcore)
target_include_directories(twtool PRIVATE res)
function(tw_cli_program target)   # tw_cli_program(<target> <resource script and other sources>)
    add_executable(${target} src/cli/main.cpp ${ARGN})
    target_link_libraries(${target} PRIVATE twtool)
    target_include_directories(${target} PRIVATE res)
    target_link_options(${target} PRIVATE /MANIFEST:NO)
    tw_delay_load(${target})
endfunction()

# ---------------------------------------------------------------- the programs
# taskwarden and tw are what is handed out. taskwarden-test and tw-test are the same programs - the same
# object files, libraries, options and manifests - with one thing more: src/hooks, which has a sandbox, a
# script for the window, failures made on purpose and measurements (see src/hooks/test_only.h). The test
# suites drive those. They are not handed out, and say what they are: in their names, in the properties of
# the files, in the title of the window; and they install nothing outside a sandbox.
file(GLOB HOOK_CORE_SOURCES CONFIGURE_DEPENDS src/hooks/core_*.cpp src/hooks/core_*.h)
file(GLOB HOOK_APP_SOURCES CONFIGURE_DEPENDS src/hooks/app_*.cpp src/hooks/app_*.h)
file(GLOB HOOK_CLI_SOURCES CONFIGURE_DEPENDS src/hooks/cli_*.cpp src/hooks/cli_*.h)
set_source_files_properties(${HOOK_CORE_SOURCES} ${HOOK_APP_SOURCES} ${HOOK_CLI_SOURCES} PROPERTIES COMPILE_DEFINITIONS TW_TEST_HOOKS)
file(GLOB found CONFIGURE_DEPENDS src/hooks/*.cpp)
list(REMOVE_ITEM found ${HOOK_CORE_SOURCES} ${HOOK_APP_SOURCES} ${HOOK_CLI_SOURCES})
if(found)
    message(FATAL_ERROR "The name of a source file in src/hooks begins with core_, app_ or cli_, which says what it is linked into: ${found}")
endif()

tw_gui_program(taskwarden res/taskwarden.rc)
tw_cli_program(tw res/tw.rc)
tw_gui_program(taskwarden-test res/taskwarden-test.rc ${HOOK_CORE_SOURCES} ${HOOK_APP_SOURCES})
tw_cli_program(tw-test res/tw-test.rc ${HOOK_CORE_SOURCES} ${HOOK_CLI_SOURCES})

# A windowed program carries the SHA-256 of the command line tool made with it. When it installs itself it
# installs that one, and no other that happens to lie beside it (see ownBuild in core/install.cpp).
foreach(suffix "" "-test")
    set(fingerprint ${TW_GENERATED}/tw${suffix}_sha256.txt)
    add_custom_command(OUTPUT ${fingerprint}
        COMMAND ${CMAKE_COMMAND} -DFILE=$<TARGET_FILE:tw${suffix}> -DOUT=${fingerprint} -P ${CMAKE_SOURCE_DIR}/res/fingerprint.cmake
        DEPENDS tw${suffix} ${CMAKE_SOURCE_DIR}/res/fingerprint.cmake VERBATIM)
    target_sources(taskwarden${suffix} PRIVATE ${fingerprint})
endforeach()

# That nothing of src/hooks is in what is handed out is not left to the lists above: each program is
# searched for the names of the switches by which it is asked for, right after it was linked
# (res/test_switches.cmake). The test programs have to have them all, or the search would prove nothing.
function(tw_check_test_switches target table expect)   # tw_check_test_switches(tw cli_options.cpp NONE)
    set(table ${CMAKE_SOURCE_DIR}/src/hooks/${table})
    set(script ${CMAKE_SOURCE_DIR}/res/test_switches.cmake)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DFILE=$<TARGET_FILE:${target}> -DTABLE=${table} -DEXPECT=${expect} -P ${script} VERBATIM)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${table} ${script})   # (so that a new switch is looked for as well)
endfunction()
tw_check_test_switches(taskwarden app_switches.cpp NONE)
tw_check_test_switches(tw cli_options.cpp NONE)
tw_check_test_switches(taskwarden-test app_switches.cpp ALL)
tw_check_test_switches(tw-test cli_options.cpp ALL)

# ---------------------------------------------------------------- memory taken before the first instruction
# Windows charges the writable parts of a program file (its global and static variables) to the
# memory the system has promised in full, whether they are ever touched or not, and to every copy that
# runs: the window, the watcher beside it, the rescue screen, each `tw`. An array of a few megabytes
# there costs all of them, and a system that has no memory left refuses to start a program that asks
# for much. So there is a limit, a little above what the programs need: almost all of it is the tables
# of the rescue console, which have to be there when nothing more can be had. A build that goes over it
# fails (res/static_memory.cmake). Raise a limit only for memory that must not have to be asked for.
function(tw_limit_static_memory target kilobytes)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DFILE=$<TARGET_FILE:${target}> -DLIMIT_KB=${kilobytes} -DCONFIG=$<CONFIG> -P ${CMAKE_SOURCE_DIR}/res/static_memory.cmake VERBATIM)
endfunction()
# (As they stand: 780 KB and 428 KB. The room above that is for a table to grow by a little, not for a new one.)
tw_limit_static_memory(taskwarden 900)
tw_limit_static_memory(tw 520)

# ---------------------------------------------------------------- the static analysis
# Nothing is switched off for all of the code. What it objects to and is right all the same is let off
# where it stands, with the reason beside it: #pragma warning(suppress : <number>).
if(TW_ANALYZE)
    foreach(target twcore twui)
        target_compile_options(${target} PRIVATE
            /analyze                    # (its warnings are errors, like all others: see TW_WARNINGS_AS_ERRORS)
            /analyze:autolog-           # no file with the findings beside each object file
            # The headers of Windows and of the compiler are not ours to correct: whatever is included
            # with <> is neither analysed nor warned about.
            /external:anglebrackets /external:W0 /analyze:external-)
    endforeach()
endif()
# A build that looks for defects does not make the programs, unless they are asked for by name.
if(TW_ANALYZE OR TW_SANITIZED)
    set_target_properties(taskwarden tw taskwarden-test tw-test twgui twtool PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

# ---------------------------------------------------------------- tests (optional)
# tests/<name>_test.cpp, each a console program of its own (see tests/harness.h). Build them with
# -DTW_BUILD_TESTS=ON and run them with ctest, or with tools\tests\core-tests.ps1, which does both.
if(TW_BUILD_TESTS)
    enable_testing()
endif()
# How every program under tests is made: as the programs that are handed out, with DLLs loaded when first
# used and the same manifest. Every one can work in a sandbox, or on a Windows that lacks something
# (twhooks). (4199: a DLL on the list that this one has no use for.)
function(tw_test_program target)   # tw_test_program(<target> <libraries>)
    target_link_libraries(${target} PRIVATE ${ARGN} twhooks twcore)
    target_link_options(${target} PRIVATE /MANIFEST:NO /IGNORE:4199)
    tw_delay_load(${target})
endfunction()
function(tw_add_test name label)   # tw_add_test(<name> <label> <program and its arguments>)
    add_test(NAME ${name} COMMAND ${ARGN})
    set_tests_properties(${name} PROPERTIES LABELS ${label} SKIP_RETURN_CODE 4 TIMEOUT 1800)
    if(TW_SANITIZED)
        # The sanitizer's DLL lies beside the compiler.
        get_filename_component(compiler_folder ${CMAKE_CXX_COMPILER} DIRECTORY)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${compiler_folder}")
    endif()
endfunction()
if(TW_BUILD_TESTS OR TW_FUZZ)
    # The windowed program and tw without their entry points, for the tests of what is in them: as libraries,
    # from which a test takes only what it uses.
    add_library(twapp STATIC EXCLUDE_FROM_ALL $<TARGET_OBJECTS:twgui>)
    target_link_libraries(twapp PUBLIC twui)
    add_library(twcli STATIC EXCLUDE_FROM_ALL $<TARGET_OBJECTS:twtool>)
    target_link_libraries(twcli PUBLIC twcore)
    # And src/hooks in the same way.
    add_library(twhooks STATIC EXCLUDE_FROM_ALL ${HOOK_CORE_SOURCES})
    target_link_libraries(twhooks PUBLIC twcore)
    add_library(twapphooks STATIC EXCLUDE_FROM_ALL ${HOOK_APP_SOURCES})
    target_link_libraries(twapphooks PUBLIC twapp twhooks)
    add_library(twclihooks STATIC EXCLUDE_FROM_ALL ${HOOK_CLI_SOURCES})
    target_link_libraries(twclihooks PUBLIC twcli twhooks)
    set_target_properties(twapp twcli PROPERTIES LINKER_LANGUAGE CXX)   # (no source file of theirs says so)

    # ---- the fuzz targets, tests/fuzz/fuzz_<name>.cpp: one for each reader of what others have written.
    # With TW_FUZZ, libFuzzer looks for new inputs. With the tests, the inputs in tests/fuzz/corpus/<name>
    # and simple changes of them are tried again, which needs nothing special and takes seconds.
    set(TW_FUZZ_TARGETS png icon version manifest history etw shortcut settings)
    set(TW_FUZZ_USES_settings twapp)   # what a target needs besides the core
    foreach(name ${TW_FUZZ_TARGETS})
        add_executable(fuzz_${name} tests/fuzz/fuzz_${name}.cpp tests/fuzz/driver.cpp tests/fuzz/fuzz.h tests/samples.h tests/harness.h tests/harness.rc)
        tw_test_program(fuzz_${name} ${TW_FUZZ_USES_${name}})
        if(TW_FUZZ)
            target_compile_definitions(fuzz_${name} PRIVATE TW_FUZZ_ENGINE)
            target_link_libraries(fuzz_${name} PRIVATE psapi)   # (libFuzzer watches how much memory it takes)
        else()
            tw_add_test(fuzz_${name} hermetic fuzz_${name} ${CMAKE_SOURCE_DIR}/tests/fuzz/corpus/${name})
        endif()
    endforeach()
    file(GLOB found CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR}/tests/fuzz tests/fuzz/fuzz_*.cpp)
    foreach(file ${found})
        string(REGEX REPLACE "^fuzz_(.*)\\.cpp$" "\\1" name ${file})
        if(NOT name IN_LIST TW_FUZZ_TARGETS)
            message(FATAL_ERROR "tests/fuzz/${file} is not in TW_FUZZ_TARGETS (CMakeLists.txt)")
        endif()
    endforeach()
endif()
if(TW_BUILD_TESTS)
    # Hermetic: made-up data, and folders and registry keys of the test's own.
    # Live: they also read what is on the machine they run on. They change nothing on it either.
    set(TW_HERMETIC_TESTS app bootcapture buildinfo canvas cli common etwparse events history install machine ping png programs resources
        sampler sources tracefile views widgets)
    set(TW_LIVE_TESTS access counters degraded fileinfo instance netconn procdetail process resilience services startup sysinfo taskbar)
    # Not part of a build with AddressSanitizer: programs_test looks into the files of the programs as they
    # are handed out, and access_test starts the windowed one for tests; that build makes none of them.
    set(TW_LEFT_OUT_TESTS)
    if(TW_SANITIZED)
        set(TW_LEFT_OUT_TESTS programs access)
    endif()
    # What a test needs besides the core.
    set(TW_USED_BY_app twapphooks)
    set(TW_USED_BY_canvas twui)
    set(TW_USED_BY_cli twcli)
    set(TW_USED_BY_instance twapphooks)
    set(TW_USED_BY_programs twapphooks twclihooks)   # (the names of the switches it looks for)
    set(TW_USED_BY_views twapp)
    set(TW_USED_BY_widgets twui)
    foreach(label HERMETIC LIVE)
        string(TOLOWER ${label} lower)
        foreach(name ${TW_${label}_TESTS})
            if(name IN_LIST TW_LEFT_OUT_TESTS)
                continue()
            endif()
            add_executable(${name}_test tests/${name}_test.cpp tests/harness.h tests/harness.rc)
            tw_test_program(${name}_test ${TW_USED_BY_${name}})
            tw_add_test(${name} ${lower} ${name}_test)
        endforeach()
    endforeach()
    # A test file that is in neither list would never run.
    file(GLOB found CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR}/tests tests/*_test.cpp)
    foreach(file ${found})
        string(REGEX REPLACE "_test\\.cpp$" "" name ${file})
        if(NOT name IN_LIST TW_HERMETIC_TESTS AND NOT name IN_LIST TW_LIVE_TESTS)
            message(FATAL_ERROR "tests/${file} is not in TW_HERMETIC_TESTS or TW_LIVE_TESTS (CMakeLists.txt)")
        endif()
    endforeach()
    if(TARGET programs_test)
        # It looks into the program files, so they are made first: the two that are handed out, and the two
        # for tests, to compare with.
        target_compile_definitions(programs_test PRIVATE
            TW_TEST_GUI_PROGRAM="$<TARGET_FILE:taskwarden>" TW_TEST_CLI_PROGRAM="$<TARGET_FILE:tw>"
            TW_TEST_GUI_TEST_PROGRAM="$<TARGET_FILE:taskwarden-test>" TW_TEST_CLI_TEST_PROGRAM="$<TARGET_FILE:tw-test>")
        add_dependencies(programs_test taskwarden tw taskwarden-test tw-test)
    endif()
    if(TARGET access_test)
        # It starts a windowed program in a sandbox and reads its window as a screen reader would.
        target_compile_definitions(access_test PRIVATE TW_TEST_GUI_PROGRAM="$<TARGET_FILE:taskwarden-test>")
        add_dependencies(access_test taskwarden-test)
    endif()

    # The rescue console has to work when nothing else does. That it uses nothing but ntdll, kernel32
    # and its own code is checked by linking it with nothing else. (Not to be run: there is no need. Nor
    # with AddressSanitizer, which would be something else.)
    if(NOT TW_SANITIZED)
        add_executable(rescue_alone tests/rescue_alone.cpp src/core/rescue_console.cpp)
        target_include_directories(rescue_alone PRIVATE src ${TW_GENERATED})
        target_link_libraries(rescue_alone PRIVATE ntdll kernel32)
    endif()

    # Not a test: prints what the core modules find out about a file or a process, to look at.
    add_executable(coreprobe tools/dev/coreprobe.cpp tests/harness.rc)
    tw_test_program(coreprobe)

    # The programs the test suites in tools\tests work with: one that misbehaves on request, and a DLL that
    # says who has loaded it. They stand alone and share no code with the product. Not made unless they are
    # asked for by name (Build-Helper in tools\dev\msvc-env.ps1).
    add_executable(victim EXCLUDE_FROM_ALL tools/tests/helpers/victim.cpp)
    target_link_libraries(victim PRIVATE kernel32 user32 gdi32 advapi32 d3d11 dxgi)
    add_library(planted MODULE EXCLUDE_FROM_ALL tools/tests/helpers/planted.cpp)
    target_link_libraries(planted PRIVATE kernel32)
    foreach(name victim planted)
        target_link_options(${name} PRIVATE /MANIFEST:NO)
    endforeach()
endif()
