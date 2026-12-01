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
# Copy to a name nothing else uses (a random tag), then rename it into
# place.  `rename()` replaces the destination atomically, so a concurrent
# reader sees either the old file or the new one -- never a missing one,
# and never a half-written one.  The random tag is what keeps the two
# copies' scratch files apart.
#
# The scratch file lives in the destination directory on purpose: a
# rename is only atomic within one filesystem, and the destination is
# where the result has to land.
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

# The pair this tree stages.  `ecc-key.pem` is the one that raced, but
# both are copied the same way -- the failure is a property of the copy
# rule, not of the file.
set(_nimrtc_cert_names server-ecc.pem ecc-key.pem)

file(MAKE_DIRECTORY "${NIMRTC_CERT_DST}")

# A per-invocation tag.  `string(RANDOM)` is seeded per `cmake` process,
# so two concurrent invocations do not pick the same tag.
string(RANDOM LENGTH 16 ALPHABET "abcdefghijklmnopqrstuvwxyz0123456789"
       _nimrtc_cert_tag)

foreach(_name IN LISTS _nimrtc_cert_names)
    set(_src "${NIMRTC_CERT_SRC}/${_name}")
    set(_tmp "${NIMRTC_CERT_DST}/.${_name}.${_nimrtc_cert_tag}.tmp")
    set(_dst "${NIMRTC_CERT_DST}/${_name}")

    if(NOT EXISTS "${_src}")
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: the certificate pair is missing: "
            "${_src} does not exist.  The build's `nimrtc_dtls_certs` "
            "target produces it (scripts/build_dtls_cert.py); a tree "
            "without it cannot stage it.")
    endif()

    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_src}" "${_tmp}"
        RESULT_VARIABLE _nimrtc_copy_rc
        OUTPUT_QUIET)
    if(NOT _nimrtc_copy_rc EQUAL 0)
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: copying ${_src} to ${_tmp} failed "
            "(exit ${_nimrtc_copy_rc})")
    endif()

    # `rename` replaces the destination atomically.  It is the step that
    # makes concurrent staging safe -- the previous step writes a file
    # nobody else looks at, so a concurrent reader sees either the old
    # file or the new one, never a missing one.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E rename "${_tmp}" "${_dst}"
        RESULT_VARIABLE _nimrtc_rename_rc
        OUTPUT_QUIET)
    if(NOT _nimrtc_rename_rc EQUAL 0)
        file(REMOVE "${_tmp}")
        message(FATAL_ERROR
            "NimRTCStageCerts.cmake: renaming ${_tmp} to ${_dst} failed "
            "(exit ${_nimrtc_rename_rc})")
    endif()
endforeach()
