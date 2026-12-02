# NimRTCStageFile.cmake
# ----------------------------------------------------------------------------
# Atomically stage a single file (currently msquic.dll) next to a target.
#
# Usage:
#     cmake -DNIMRTC_STAGE_SRC=<file> -DNIMRTC_STAGE_DST=<file> \
#           -P cmake/NimRTCStageFile.cmake
#
# `cmake -E copy_if_different` unlinks and re-creates the destination, so a
# reader starting the executable while a concurrent build re-stages the DLL
# can observe a missing or partially written image.  This script follows
# NimRTCStageCerts.cmake's publication path: copy into a fresh scratch
# file, create a relative symlink whose target is just that scratch name,
# and rename the link over the stable destination name under a lock.
# Readers see either the old file or the complete new one.  Windows
# without symlink privilege falls back to a single atomic rename, which
# is still safe for a single file.
# ----------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED NIMRTC_STAGE_SRC)
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: NIMRTC_STAGE_SRC is required")
endif()
if(NOT DEFINED NIMRTC_STAGE_DST)
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: NIMRTC_STAGE_DST is required")
endif()

get_filename_component(_nimrtc_file_name "${NIMRTC_STAGE_DST}" NAME)
get_filename_component(_nimrtc_dst_parent "${NIMRTC_STAGE_DST}" DIRECTORY)
file(MAKE_DIRECTORY "${_nimrtc_dst_parent}")

string(RANDOM LENGTH 16 ALPHABET "abcdefghijklmnopqrstuvwxyz0123456789"
       _nimrtc_stage_tag)
set(_nimrtc_scratch
    "${_nimrtc_dst_parent}/.stage-gen-${_nimrtc_file_name}-${_nimrtc_stage_tag}")

if(NOT EXISTS "${NIMRTC_STAGE_SRC}")
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: source ${NIMRTC_STAGE_SRC} does not exist")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy "${NIMRTC_STAGE_SRC}" "${_nimrtc_scratch}"
    RESULT_VARIABLE _nimrtc_copy_rc
    OUTPUT_QUIET)
if(NOT _nimrtc_copy_rc EQUAL 0)
    file(REMOVE "${_nimrtc_scratch}")
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: copying ${NIMRTC_STAGE_SRC} to "
        "${_nimrtc_scratch} failed (exit ${_nimrtc_copy_rc})")
endif()

set(_nimrtc_lock "${_nimrtc_dst_parent}/.stage-${_nimrtc_file_name}.lock")
file(LOCK "${_nimrtc_lock}" GUARD PROCESS TIMEOUT 120
     RESULT_VARIABLE _nimrtc_lock_rc)
if(NOT _nimrtc_lock_rc STREQUAL "0")
    file(REMOVE "${_nimrtc_scratch}")
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: could not acquire ${_nimrtc_lock} "
        "(${_nimrtc_lock_rc})")
endif()

get_filename_component(_nimrtc_scratch_name "${_nimrtc_scratch}" NAME)
set(_nimrtc_link
    "${_nimrtc_dst_parent}/.stage-link-${_nimrtc_file_name}-${_nimrtc_stage_tag}")
file(CREATE_LINK "${_nimrtc_scratch_name}" "${_nimrtc_link}"
     SYMBOLIC RESULT _nimrtc_link_rc)

if(_nimrtc_link_rc STREQUAL "0")
    set(_nimrtc_old_scratch "")
    if(IS_SYMLINK "${NIMRTC_STAGE_DST}")
        file(READ_SYMLINK "${NIMRTC_STAGE_DST}" _nimrtc_old_scratch)
        file(RENAME "${_nimrtc_link}" "${NIMRTC_STAGE_DST}"
             RESULT _nimrtc_publish_rc)
        if(NOT _nimrtc_publish_rc STREQUAL "0")
            file(REMOVE "${NIMRTC_STAGE_DST}")
            file(RENAME "${_nimrtc_link}" "${NIMRTC_STAGE_DST}"
                 RESULT _nimrtc_publish_rc)
            if(_nimrtc_publish_rc STREQUAL "0")
                message(WARNING
                    "NimRTCStageFile.cmake: could not atomically replace "
                    "the ${_nimrtc_file_name} symlink; removed and relinked.")
            endif()
        endif()
    elseif(EXISTS "${NIMRTC_STAGE_DST}")
        file(RENAME "${NIMRTC_STAGE_DST}"
             "${_nimrtc_dst_parent}/.stage-legacy-${_nimrtc_file_name}-${_nimrtc_stage_tag}"
             RESULT _nimrtc_legacy_rc)
        if(NOT _nimrtc_legacy_rc STREQUAL "0")
            file(REMOVE "${_nimrtc_scratch}")
            file(REMOVE "${_nimrtc_link}")
            message(FATAL_ERROR
                "NimRTCStageFile.cmake: could not move the legacy "
                "${NIMRTC_STAGE_DST} aside (${_nimrtc_legacy_rc})")
        endif()
        file(RENAME "${_nimrtc_link}" "${NIMRTC_STAGE_DST}"
             RESULT _nimrtc_publish_rc)
        if(_nimrtc_publish_rc STREQUAL "0")
            file(REMOVE
                 "${_nimrtc_dst_parent}/.stage-legacy-${_nimrtc_file_name}-${_nimrtc_stage_tag}")
        endif()
    else()
        file(RENAME "${_nimrtc_link}" "${NIMRTC_STAGE_DST}"
             RESULT _nimrtc_publish_rc)
    endif()

    if(NOT _nimrtc_publish_rc STREQUAL "0")
        file(REMOVE "${_nimrtc_link}")
        file(REMOVE "${_nimrtc_scratch}")
        message(FATAL_ERROR
            "NimRTCStageFile.cmake: could not publish ${NIMRTC_STAGE_DST} "
            "(${_nimrtc_publish_rc})")
    endif()

    if(_nimrtc_old_scratch AND
       NOT _nimrtc_old_scratch STREQUAL _nimrtc_scratch_name)
        file(REMOVE "${_nimrtc_dst_parent}/${_nimrtc_old_scratch}")
    endif()
else()
    # Single-file case: one atomic rename is sufficient.  Readers are
    # never exposed to a torn or partial file here.
    message(WARNING
        "NimRTCStageFile.cmake: symbolic links are unavailable "
        "(${_nimrtc_link_rc}); falling back to a single atomic rename.")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E rename "${_nimrtc_scratch}" "${NIMRTC_STAGE_DST}"
        RESULT_VARIABLE _nimrtc_rename_rc
        OUTPUT_QUIET)
    if(NOT _nimrtc_rename_rc EQUAL 0)
        file(REMOVE "${_nimrtc_scratch}")
        message(FATAL_ERROR
            "NimRTCStageFile.cmake: renaming ${_nimrtc_scratch} to "
            "${NIMRTC_STAGE_DST} failed (exit ${_nimrtc_rename_rc})")
    endif()
endif()

file(LOCK "${_nimrtc_lock}" RELEASE GUARD PROCESS)
