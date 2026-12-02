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

# ---------------------------------------------------------------------------
# Fast path: is the destination already the file we are about to stage?
#
# The same shape as NimRTCStageCerts.cmake's fast path, and for the same
# reason: many targets stage the *same* msquic.dll, and every one of
# those runs used to queue on the publication lock and publish again.
# The run at the back of the queue waited for every run ahead of it,
# and a single 120-second shot at the lock was shorter than that queue
# on a loaded CI runner -- so the build died with "could not acquire
# the lock", naming the lock instead of the cause.
#
# So: if the destination already holds this exact file, there is nothing
# to stage.  The check is a content comparison done before the lock, so
# it is safe to run without it; the destination is only ever replaced
# atomically, so a concurrent reader is unaffected.
#
# `cmake -E sha256sum` prints "<digest>  <path>", so only the digest --
# the first field -- is compared.  The paths are never the same.
# ---------------------------------------------------------------------------
set(_nimrtc_live "${NIMRTC_STAGE_DST}")
if(IS_SYMLINK "${NIMRTC_STAGE_DST}")
    file(READ_SYMLINK "${NIMRTC_STAGE_DST}" _nimrtc_live_target)
    if(IS_ABSOLUTE "${_nimrtc_live_target}")
        set(_nimrtc_live "${_nimrtc_live_target}")
    else()
        get_filename_component(_nimrtc_live_parent "${NIMRTC_STAGE_DST}" DIRECTORY)
        set(_nimrtc_live "${_nimrtc_live_parent}/${_nimrtc_live_target}")
    endif()
endif()

if(EXISTS "${_nimrtc_live}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${NIMRTC_STAGE_SRC}"
        OUTPUT_VARIABLE _nimrtc_src_digest
        RESULT_VARIABLE _nimrtc_src_rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${_nimrtc_live}"
        OUTPUT_VARIABLE _nimrtc_live_digest
        RESULT_VARIABLE _nimrtc_live_rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_src_hash "${_nimrtc_src_digest}")
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_live_hash "${_nimrtc_live_digest}")
    if(_nimrtc_src_rc EQUAL 0 AND _nimrtc_live_rc EQUAL 0 AND
       _nimrtc_src_hash AND _nimrtc_src_hash STREQUAL _nimrtc_live_hash)
        message(STATUS
            "NimRTCStageFile.cmake: ${NIMRTC_STAGE_DST} already holds the "
            "current file; nothing to stage.")
        return()
    endif()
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
# The wait has to cover the **queue**, not one publication: many
# targets stage the same file, so the runs line up behind the lock.
# The old single 120-second shot was shorter than that queue on a
# loaded CI runner, and the build died with "could not acquire the
# lock" -- naming the lock instead of the cause.  So the lock is
# retried for as long as the queue can plausibly be.
set(_nimrtc_lock_deadline 600)
set(_nimrtc_lock_waited 0)
set(_nimrtc_lock_rc "")
while(_nimrtc_lock_waited LESS _nimrtc_lock_deadline)
    file(LOCK "${_nimrtc_lock}" GUARD PROCESS TIMEOUT 30
         RESULT_VARIABLE _nimrtc_lock_rc)
    if(_nimrtc_lock_rc STREQUAL "0")
        break()
    endif()
    # Someone else is publishing.  If what they published is what we
    # would have published, the wait is over.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${NIMRTC_STAGE_SRC}"
        OUTPUT_VARIABLE _nimrtc_probe_src
        RESULT_VARIABLE _nimrtc_probe_src_rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${NIMRTC_STAGE_DST}"
        OUTPUT_VARIABLE _nimrtc_probe_live
        RESULT_VARIABLE _nimrtc_probe_live_rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_probe_src_hash
           "${_nimrtc_probe_src}")
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_probe_live_hash
           "${_nimrtc_probe_live}")
    if(_nimrtc_probe_src_rc EQUAL 0 AND _nimrtc_probe_live_rc EQUAL 0 AND
       _nimrtc_probe_src_hash AND
       _nimrtc_probe_src_hash STREQUAL _nimrtc_probe_live_hash)
        message(STATUS
            "NimRTCStageFile.cmake: ${NIMRTC_STAGE_DST} was published by "
            "another run while this one waited for the lock.")
        file(REMOVE "${_nimrtc_scratch}")
        return()
    endif()
    math(EXPR _nimrtc_lock_waited "${_nimrtc_lock_waited} + 30")
endwhile()

if(NOT _nimrtc_lock_rc STREQUAL "0")
    file(REMOVE "${_nimrtc_scratch}")
    message(FATAL_ERROR
        "NimRTCStageFile.cmake: could not acquire ${_nimrtc_lock} within "
        "${_nimrtc_lock_deadline}s (${_nimrtc_lock_rc})")
endif()

get_filename_component(_nimrtc_scratch_name "${_nimrtc_scratch}" NAME)
set(_nimrtc_link
    "${_nimrtc_dst_parent}/.stage-link-${_nimrtc_file_name}-${_nimrtc_stage_tag}")

# The symlink path is a POSIX-only refinement here.  On Windows a
# symlink over an existing file cannot be replaced atomically: the
# rename is refused, and the workaround -- remove the old link, then
# link again -- leaves a window in which the destination does not
# exist.  A reader that opens the file in that window sees it missing.
#
# The single-file fallback below already publishes with one atomic
# rename, which is exactly the guarantee a single file needs.  So
# Windows goes straight there.
if(WIN32)
    set(_nimrtc_link_rc "unsupported on Windows")
else()
    file(CREATE_LINK "${_nimrtc_scratch_name}" "${_nimrtc_link}"
         SYMBOLIC RESULT _nimrtc_link_rc)
endif()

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
    if(WIN32)
        message(STATUS
            "NimRTCStageFile.cmake: publishing with a single atomic "
            "rename (this platform cannot replace a symlink "
            "atomically).")
    else()
        message(WARNING
            "NimRTCStageFile.cmake: symbolic links are unavailable "
            "(${_nimrtc_link_rc}); falling back to a single atomic "
            "rename.")
    endif()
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
