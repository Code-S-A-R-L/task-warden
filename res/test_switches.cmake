# Looks into a program file that has just been linked for the names of the switches that only a program made
# for tests takes. In one that is handed out there must be none: everything they bring about is in src/hooks,
# which is not linked into it. Called by CMakeLists.txt:
#   cmake -DFILE=<program> -DTABLE=<source file> -DEXPECT=<NONE or ALL> -P test_switches.cmake
#
# The names come from the table that the test program reads its command line by (src/hooks/app_switches.cpp,
# src/hooks/cli_options.cpp), so that this list cannot fall behind it. EXPECT=ALL is for the test program: it
# has to have every one of them, or this script would not find them in the other one either.
file(READ "${TABLE}" source)
# What a row of either table begins with: {L"--name", or {L"name",
string(REGEX MATCHALL "{[ \t\r\n]*L\"[a-z-]+\"" rows "${source}")
set(names "")
foreach(row IN LISTS rows)
    string(REGEX REPLACE "^.*\"([a-z-]+)\"$" "\\1" name "${row}")
    list(APPEND names "${name}")
endforeach()
list(REMOVE_DUPLICATES names)
# (In the table of the windowed program they begin with two dashes, and what else stands behind a brace there -
# a choice of values - does not.)
set(dashed ${names})
list(FILTER dashed INCLUDE REGEX "^--")
if(dashed)
    set(names ${dashed})
endif()
list(LENGTH names count)
if(count EQUAL 0)
    message(FATAL_ERROR "No switches were found in ${TABLE}: this script and that table do not fit together any more.")
endif()

file(READ "${FILE}" bytes HEX)
# Is this in the file, `digits` being its bytes in hexadecimal? (Only where a byte begins.)
function(is_there digits result)
    set(${result} FALSE PARENT_SCOPE)
    set(rest "${bytes}")
    while(TRUE)
        string(FIND "${rest}" "${digits}" at)
        if(at EQUAL -1)
            return()
        endif()
        math(EXPR odd "${at} % 2")
        if(NOT odd)
            set(${result} TRUE PARENT_SCOPE)
            return()
        endif()
        math(EXPR next "${at} + 1")   # (an even number, so that what is left begins with a byte again)
        string(SUBSTRING "${rest}" ${next} -1 rest)
    endwhile()
endfunction()

set(there "")
set(missing "")
foreach(name IN LISTS names)
    # As the program compares with it: the characters, and a zero at the end. In two bytes each, or in one.
    string(HEX "${name}" narrow)
    string(REGEX REPLACE "(..)" "\\100" wide "${narrow}")
    is_there("${wide}0000" found)
    if(NOT found)
        is_there("${narrow}00" found)
    endif()
    if(found)
        list(APPEND there "${name}")
    else()
        list(APPEND missing "${name}")
    endif()
endforeach()

list(JOIN there ", " there_text)
list(JOIN missing ", " missing_text)
if(EXPECT STREQUAL "NONE" AND there)
    # The file goes, or the next build would find it made and say nothing.
    file(REMOVE "${FILE}")
    message(FATAL_ERROR "${FILE} knows switches that are for tests only: ${there_text}. Something of src/hooks,"
        " or a copy of it, has got into the program that is handed out. The program file has been deleted.")
elseif(EXPECT STREQUAL "ALL" AND missing)
    file(REMOVE "${FILE}")
    message(FATAL_ERROR "${FILE} does not have these switches, though ${TABLE} does: ${missing_text}. Then they would"
        " not be found in the program that is handed out either (this script looks for them there)."
        " The program file has been deleted.")
elseif(NOT EXPECT MATCHES "^(NONE|ALL)$")
    message(FATAL_ERROR "EXPECT is '${EXPECT}', and not NONE or ALL.")
endif()
