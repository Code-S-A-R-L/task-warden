# Looks at the writable parts of a program file that has just been linked, and ends the build when
# they are larger than they may be. Called by CMakeLists.txt, which has the limits and says why there
# are any:
#   cmake -DFILE=<program> -DLIMIT_KB=<the most> -DCONFIG=<configuration> -P static_memory.cmake

# Only what is handed out is measured. (Debug builds have a runtime library with tables of its own.)
if(NOT CONFIG STREQUAL "Release")
    return()
endif()

# The number that `bytes` bytes at this place in the file stand for, the lowest byte first.
function(number_at offset bytes result)
    file(READ "${FILE}" hex OFFSET ${offset} LIMIT ${bytes} HEX)
    string(REGEX MATCHALL ".." digits "${hex}")
    list(LENGTH digits count)
    if(NOT count EQUAL bytes)
        message(FATAL_ERROR "${FILE} ends before byte ${offset}: this is no program.")
    endif()
    list(REVERSE digits)
    list(JOIN digits "" hex)
    math(EXPR value "0x${hex}")
    set(${result} ${value} PARENT_SCOPE)
endfunction()

# The file header says where the list of sections is and how many there are. An entry has 40 bytes:
# the name in 8, then the size in memory; what the section may be used for is in the last 4.
number_at(60 4 header)
number_at(${header} 4 signature)
if(NOT signature EQUAL 17744)   # "PE", and two zeros
    message(FATAL_ERROR "${FILE} has no program header.")
endif()
math(EXPR at "${header} + 6")
number_at(${at} 2 sections)
math(EXPR at "${header} + 20")
number_at(${at} 2 optional)
math(EXPR table "${header} + 24 + ${optional}")

set(total 0)
set(seen "")
if(sections GREATER 0)
    math(EXPR last "${sections} - 1")
    foreach(i RANGE ${last})
        math(EXPR at "${table} + 40 * ${i} + 36")
        number_at(${at} 4 flags)
        math(EXPR writable "(${flags} >> 31) & 1")
        if(NOT writable)
            continue()
        endif()
        math(EXPR at "${table} + 40 * ${i} + 8")
        number_at(${at} 4 size)
        math(EXPR total "${total} + (${size} + 4095) / 4096 * 4")   # in KB: memory is given out in pages of 4 KB
        string(APPEND seen " ${size}")
    endforeach()
endif()
# Every program has some. If none was found, this script reads the file wrongly.
if(total EQUAL 0)
    message(FATAL_ERROR "No writable section was found in ${FILE}.")
endif()
if(total GREATER LIMIT_KB)
    # The file goes, or the next build would find it made and say nothing.
    file(REMOVE "${FILE}")
    message(FATAL_ERROR "${FILE} reserves ${total} KB for its own variables; ${LIMIT_KB} KB is the limit (CMakeLists.txt says why)."
        " Sizes of the writable sections in bytes:${seen}. Look for a large array that is static or global."
        " The program file has been deleted.")
endif()
