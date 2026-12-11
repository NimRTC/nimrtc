# Runs upstream build/make/rtcd.pl and captures stdout into the output file.
# Required variables: PERL_EXE, RTCD_SCRIPT, RTCD_DEFS, RTCD_CONFIG, RTCD_SYM, RTCD_OUT, RTCD_STRIP_SCRIPT
# rtcd.pl parses "KEY=yes" lines and compares verbatim; CR from CRLF makes every check miss.
# CMake file(WRITE) on Windows re-emits CRLF, so strip CR with perl itself.
set(_rtcd_config_clean "${RTCD_CONFIG}.lf")
execute_process(
    COMMAND "${PERL_EXE}" "${RTCD_STRIP_SCRIPT}"
    INPUT_FILE "${RTCD_CONFIG}"
    OUTPUT_FILE "${_rtcd_config_clean}"
    RESULT_VARIABLE _res2
    ERROR_VARIABLE _err2)
if(NOT _res2 EQUAL 0)
    message(FATAL_ERROR "StripCR failed: ${_err2}")
endif()
set(RTCD_CONFIG "${_rtcd_config_clean}")
# MSYS2/Git perl does not accept "D:/..." paths; convert to "/d/..." when needed.
foreach(_v RTCD_SCRIPT RTCD_DEFS RTCD_CONFIG RTCD_STRIP_SCRIPT)
    if(WIN32 AND ${${_v}} MATCHES "^([A-Za-z]):/(.*)$")
        string(TOLOWER "${CMAKE_MATCH_1}" _drive)
        set(${_v} "/${_drive}/${CMAKE_MATCH_2}")
    endif()
endforeach()
execute_process(
    COMMAND "${PERL_EXE}" "${RTCD_SCRIPT}"
            --arch=unoptimized
            --sym=${RTCD_SYM}
            --config=${RTCD_CONFIG}
            "${RTCD_DEFS}"
    OUTPUT_FILE "${RTCD_OUT}"
    RESULT_VARIABLE _res
    ERROR_VARIABLE _err)
if(NOT _res EQUAL 0)
    message(FATAL_ERROR "rtcd.pl failed for ${RTCD_SYM}: ${_err} (script=${RTCD_SCRIPT} defs=${RTCD_DEFS} config=${RTCD_CONFIG})")
endif()
