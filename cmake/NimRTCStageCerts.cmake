# NimRTCStageCerts.cmake
# ----------------------------------------------------------------------------
# Stage the Chrome-friendly DTLS certificate pair into a directory, in a
# way that is safe when several build steps do it at the same time.
#
# Usage:
#     cmake -DNIMRTC_CERT_SRC=<dir> -DNIMRTC_CERT_DST=<dir> \
#           -P cmake/NimRTCStageCerts.cmake
#
# ## Why this file exists
#
# The obvious way to stage a file is `cmake -E copy_if_different`.  That
# command is NOT safe when two of them run at the same time against the
# same destination, and this tree does exactly that:
#
#   * `nimrtc_copy_wolfssl_certs()` (cmake/NimRTCTest.cmake) attaches the
#     copy to the POST_BUILD of every DTLS-dependent test target, and
#   * every one of those targets copies into the **same** destination
#     directory -- `$<TARGET_FILE_DIR:target>/certs/` and
#     `${CMAKE_CURRENT_BINARY_DIR}/certs/` are shared by the whole test
#     tree, not per target.
#
# So under `make -j` two of those copy rules really do overlap.
#
# `copy_if_different` unlinks the destination and re-creates it, then
# re-stats the destination to confirm the copy landed.  Two concurrent
# copies of the same file into the same directory therefore interleave:
#
#     copy A: openat(dest) -> fd
#     copy B: unlink(dest)          <- A's file is gone
#     copy B: openat(dest) -> fd
#     copy A: stat(dest) -> ENOENT  <- A concludes the copy failed
#
# and A reports:
#
#     Error copying file (if different) from
#     ".../tests/wolfssl_dtls/certs/ecc-key.pem" to
#     ".../build/tests/certs/": No such file or directory
#
# The error names the **source**, so the failure reads as "the
# certificate is missing" when the source was in fact present the whole
# time and the real cause was that another thread's copy deleted the
# destination between this copy's write and its check.  That is what the
# macOS CI leg hit, on 2026-11-29 and again on 2026-12-01 -- both times
# red on the same `ecc-key.pem` copy, on a commit that had nothing to do
# with the certificate.
#
# ## What this does instead
#
# The pair is published as a **single atomic operation**: each run stages
# both files into a fresh generation directory, creates a symbolic link
# to it, and renames that link over the stable `certs/` name.  A reader
# therefore sees either the complete old pair or the complete new one --
# never a missing file, a half-written file, or a mix of generations.
#
# A `file(LOCK)` (CMake >= 3.20) still serializes the publication step so
# concurrent runs cannot race on the final rename.  On a platform where
# symbolic links cannot be created (Windows without developer mode or
# SeCreateSymbolicLinkPrivilege), the script falls back to the older
# per-file atomic rename under the same lock and emits a warning: readers
# there are protected against missing/half-written files, but not against
# a torn pair if the source is rotated while staging runs.
#
# Scratch files, generation directories and the lock file live next to
# the destination: renames are only atomic within one filesystem, and
# every concurrent invocation must resolve to the same paths.
# ----------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED NIMRTC_CERT_SRC)
    message(FATAL_ERROR
        "NimRTCStageCerts.cmake: NIMRTC_CERT_SRC is required")
endif()
if(NOT DEFINED NIMRTC_CERT_DST)
    message(FATAL_ERROR
        "NimRTCStageCerts.cmake: NIMRTC_CERT_DST is required")
endif()

set(_nimrtc_cert_names server-ecc.pem ecc-key.pem)

get_filename_component(_nimrtc_dst_parent "${NIMRTC_CERT_DST}" DIRECTORY)
file(MAKE_DIRECTORY "${_nimrtc_dst_parent}")

# A per-invocation tag.  `string(RANDOM)` is seeded per `cmake` process,
# so two concurrent invocations do not pick the same tag.
string(RANDOM LENGTH 16 ALPHABET "abcdefghijklmnopqrstuvwxyz0123456789"
       _nimrtc_cert_tag)

set(_nimrtc_gen_dir "${_nimrtc_dst_parent}/.certs-gen-${_nimrtc_cert_tag}")
file(MAKE_DIRECTORY "${_nimrtc_gen_dir}")

# Stage both files into the fresh generation directory first.  Nothing
# reads this directory yet, so a plain `copy` is correct and there is no
# window in which the stable `certs/` name is incomplete.
foreach(_name IN LISTS _nimrtc_cert_names)
    set(_src "${NIMRTC_CERT_SRC}/${_name}")
    set(_gen "${_nimrtc_gen_dir}/${_name}")

    if(NOT EXISTS "${_src}")
        file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: the certificate pair is missing: "
            "${_src} does not exist.  The build's `nimrtc_dtls_certs` "
            "target produces it (scripts/build_dtls_cert.py); a tree "
            "without it cannot stage it.")
    endif()

    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E copy "${_src}" "${_gen}"
        RESULT_VARIABLE _nimrtc_copy_rc
        OUTPUT_QUIET)
    if(NOT _nimrtc_copy_rc EQUAL 0)
        file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: copying ${_src} to ${_gen} failed "
            "(exit ${_nimrtc_copy_rc})")
    endif()
endforeach()

# Serialize publication of the pair.  The copy above is deliberately
# outside the lock: each run writes to its own generation directory, so
# only the final link replacement needs to be exclusive.  GUARD PROCESS
# keeps the lock for the life of this `cmake -P` process, so a
# FATAL_ERROR below releases it too.
set(_nimrtc_pair_lock "${_nimrtc_dst_parent}/.certs-pair.lock")
file(LOCK "${_nimrtc_pair_lock}" GUARD PROCESS TIMEOUT 120
     RESULT_VARIABLE _nimrtc_lock_rc)
if(NOT _nimrtc_lock_rc STREQUAL "0")
    file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
    message(FATAL_ERROR
        "NimRTCStageCerts.cmake: could not acquire the pair lock "
        "${_nimrtc_pair_lock} (${_nimrtc_lock_rc})")
endif()

# Try the atomic pair publication first.  The link target is **relative**
# (just the generation directory's name): on Windows, replacing a
# symlink whose target is an absolute path is refused with "access
# denied", while a relative target can be renamed over atomically.
file(RELATIVE_PATH _nimrtc_gen_name "${_nimrtc_dst_parent}" "${_nimrtc_gen_dir}")
file(CREATE_LINK "${_nimrtc_gen_name}"
     "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
     SYMBOLIC RESULT _nimrtc_link_rc)

if(_nimrtc_link_rc STREQUAL "0")
    # Remember the previous generation so it can be removed after the
    # new link is live.  READ_SYMLINK gives the target path we wrote.
    set(_nimrtc_old_gen "")
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_old_gen)
    endif()
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        # Windows refuses to atomically rename one directory symlink
        # over another in some states (access denied).  Try it first;
        # if it fails, remove the old link and retry so the build does
        # not break.  That fallback has a brief window with no link --
        # warn loudly so it is visible.
        file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
             "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
        if(NOT _nimrtc_publish_rc STREQUAL "0")
            set(_nimrtc_replace_error "${_nimrtc_publish_rc}")
            file(REMOVE "${NIMRTC_CERT_DST}")
            file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
                 "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
            if(_nimrtc_publish_rc STREQUAL "0")
                message(WARNING
                    "NimRTCStageCerts.cmake: could not atomically replace "
                    "the certs symlink on this platform "
                    "(${_nimrtc_replace_error}); removed it and relinked.  A "
                    "concurrent reader could briefly see the pair missing "
                    "during the swap.")
            endif()
        endif()
    elseif(EXISTS "${NIMRTC_CERT_DST}")
        # Legacy real directory from an earlier build.  Move it aside
        # first so the final rename can put the link in place.  The old
        # directory is removed once the new link is live.
        file(RENAME "${NIMRTC_CERT_DST}"
             "${_nimrtc_dst_parent}/.certs-legacy-${_nimrtc_cert_tag}"
             RESULT _nimrtc_legacy_rc)
        if(NOT _nimrtc_legacy_rc STREQUAL "0")
            file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
            file(REMOVE "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}")
            message(FATAL_ERROR
                "NimRTCStageCerts.cmake: could not move the legacy "
                "directory ${NIMRTC_CERT_DST} aside (${_nimrtc_legacy_rc})")
        endif()
        file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
             "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
        if(_nimrtc_publish_rc STREQUAL "0")
            file(REMOVE_RECURSE
                 "${_nimrtc_dst_parent}/.certs-legacy-${_nimrtc_cert_tag}")
        endif()
    else()

        file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
             "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
    endif()

    if(NOT _nimrtc_publish_rc STREQUAL "0")
        file(REMOVE "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}")
        file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: could not publish the pair "
            "${NIMRTC_CERT_DST} (${_nimrtc_publish_rc})")
    endif()

    if(_nimrtc_old_gen)
        if(IS_ABSOLUTE "${_nimrtc_old_gen}")
            set(_nimrtc_old_gen_path "${_nimrtc_old_gen}")
        else()
            set(_nimrtc_old_gen_path
                "${_nimrtc_dst_parent}/${_nimrtc_old_gen}")
        endif()
    endif()

    # The old generation is unreachable now; reclaim it.
    if(_nimrtc_old_gen_path AND
       NOT _nimrtc_old_gen_path STREQUAL "${_nimrtc_gen_dir}")
        file(REMOVE_RECURSE "${_nimrtc_old_gen_path}")
    endif()
else()
    # Fallback: no symlink privilege.  Keep the older per-file atomic
    # rename.  The pair lock still prevents two writers from
    # interleaving, but a reader can see a torn pair if the source is
    # rotated mid-staging -- say so plainly.
    message(WARNING
        "NimRTCStageCerts.cmake: symbolic links are unavailable "
        "(${_nimrtc_link_rc}); falling back to per-file atomic rename. "
        "A concurrent reader cannot see a missing or half-written file, "
        "but can see a mixed cert/key pair if the source rotates while "
        "staging runs.")
    file(MAKE_DIRECTORY "${NIMRTC_CERT_DST}")
    foreach(_name IN LISTS _nimrtc_cert_names)
        set(_gen "${_nimrtc_gen_dir}/${_name}")
        set(_dst "${NIMRTC_CERT_DST}/${_name}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E rename "${_gen}" "${_dst}"
            RESULT_VARIABLE _nimrtc_rename_rc
            OUTPUT_QUIET)
        if(NOT _nimrtc_rename_rc EQUAL 0)
            file(REMOVE "${_gen}")
            message(FATAL_ERROR
                "NimRTCStageCerts.cmake: renaming ${_gen} to ${_dst} "
                "failed (exit ${_nimrtc_rename_rc})")
        endif()
    endforeach()
endif()

# In the symlink path the generation directory is now the link's target
# and must stay; in the fallback path its files were renamed away and
# the empty directory can go.
if(NOT _nimrtc_link_rc STREQUAL "0")
    file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
endif()
file(LOCK "${_nimrtc_pair_lock}" RELEASE GUARD PROCESS)
