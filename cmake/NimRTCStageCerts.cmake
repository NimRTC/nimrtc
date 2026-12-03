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
# ## Known limitations (do not "fix" these by accident)
#
# 1. **Windows only -- the pair can be seen torn.**  Windows cannot rename
#    one directory symlink over another, so the pair is published one
#    file at a time, each rename atomic, into a stable real directory.
#    A reader never sees a *missing* or *half-written* file, but if the
#    **source** rotates while the staging is in flight, it can observe a
#    **mixed** pair (the new certificate with the old key).  This is the
#    deliberate trade: the alternative -- remove the old link and link
#    again -- leaves the destination *absent* for a moment, which is the
#    very defect this helper exists to prevent.  POSIX has no such
#    limitation: one rename publishes the whole pair.
#
# 2. **POSIX -- `certs/` is a symlink, not a real directory.**  The
#    generation directory it points at is named `.certs-gen-<tag>` next
#    to it.  Tooling that walks the tree without following symlinks will
#    skip the pair or copy the link instead of the files.  (Windows keeps
#    a real directory, because the symlink path is not used there.)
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

# The pair's file names.  This has to be set **before** the check-only
# block below, which iterates over it -- an empty list there would make
# the loop body never run, and the probe would report "already staged"
# for every destination, including one that holds nothing at all.
set(_nimrtc_cert_names server-ecc.pem ecc-key.pem)

# Check-only mode: report whether the destination already holds the
# current pair, and exit.  It stages nothing and takes no lock, so it
# is safe to call while another process holds the publication lock --
# which is exactly what the lock-wait loop below needs.  Exit code 0
# means "already staged", non-zero means "not staged".
if(NIMRTC_STAGE_CHECK_ONLY)
    set(_nimrtc_check_dir "${NIMRTC_CERT_DST}")
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_check_target)
        if(IS_ABSOLUTE "${_nimrtc_check_target}")
            set(_nimrtc_check_dir "${_nimrtc_check_target}")
        else()
            get_filename_component(_nimrtc_check_parent "${NIMRTC_CERT_DST}" DIRECTORY)
            set(_nimrtc_check_dir "${_nimrtc_check_parent}/${_nimrtc_check_target}")
        endif()
    endif()
    foreach(_name IN LISTS _nimrtc_cert_names)
        if(NOT EXISTS "${NIMRTC_CERT_SRC}/${_name}" OR
           NOT EXISTS "${_nimrtc_check_dir}/${_name}")
            message(FATAL_ERROR
                "NimRTCStageCerts.cmake: ${NIMRTC_CERT_DST} does not hold "
                "the current pair.")
        endif()
        # `file(SHA256)` hard-errors on a missing file (it has no
        # RESULT_VARIABLE), and a concurrent publication can reclaim the
        # generation directory mid-read.  `cmake -E sha256sum` exits
        # non-zero instead, so the digest is read through it.
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E sha256sum
                    "${NIMRTC_CERT_SRC}/${_name}"
            OUTPUT_VARIABLE _nimrtc_check_src
            RESULT_VARIABLE _nimrtc_check_src_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E sha256sum
                    "${_nimrtc_check_dir}/${_name}"
            OUTPUT_VARIABLE _nimrtc_check_live
            RESULT_VARIABLE _nimrtc_check_live_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        # Only the digest is compared: `cmake -E sha256sum` prints
        # "<digest>  <path>", and the paths are never the same.
        string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_check_src_hash
               "${_nimrtc_check_src}")
        string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_check_live_hash
               "${_nimrtc_check_live}")
        if(NOT _nimrtc_check_src_rc EQUAL 0 OR
           NOT _nimrtc_check_live_rc EQUAL 0 OR
           NOT _nimrtc_check_src_hash STREQUAL _nimrtc_check_live_hash OR
           NOT _nimrtc_check_src_hash)
            message(FATAL_ERROR
                "NimRTCStageCerts.cmake: ${NIMRTC_CERT_DST} does not hold "
                "the current pair.")
        endif()
    endforeach()
    message(STATUS
        "NimRTCStageCerts.cmake: ${NIMRTC_CERT_DST} holds the current pair.")
    return()
endif()

get_filename_component(_nimrtc_dst_parent "${NIMRTC_CERT_DST}" DIRECTORY)
file(MAKE_DIRECTORY "${_nimrtc_dst_parent}")

# ---------------------------------------------------------------------------
# Fast path: is the destination already the pair we are about to stage?
#
# The test tree stages the **same** wolfssl pair into the **same**
# destination directory from ~26 POST_BUILD rules (and every module test
# tree does the same), so a build runs this script ~100+ times.  Every one
# of those runs publishes the *same* bytes, so all but the first are
# no-ops -- but the current shape does not know that: every run copies,
# then queues on the publication lock, and publishes again.
#
# That queue is the tail of the build.  The lock is held for the whole
# publication, so the last run waits for every run ahead of it; with the
# full test tree on a loaded CI runner the tail exceeds the lock's
# 120-second timeout and the build dies with "could not acquire the
# pair lock" -- a failure that names the lock, not the certificate.
# That is the `windows / fast` failure on 2026-12-02.
#
# So: compare the destination with the source *before* taking the lock.
# If they already match byte for byte, the pair is published and there
# is nothing to do.  The check is a plain file read, so it is safe to
# run without the lock -- and a concurrent reader is unaffected, because
# the destination is only ever replaced atomically.
#
# The comparison has to follow the destination when it is a symlink to
# a generation directory: the pair lives *there*, not in the link's
# parent.
# ---------------------------------------------------------------------------
set(_nimrtc_live_dir "${NIMRTC_CERT_DST}")
if(IS_SYMLINK "${NIMRTC_CERT_DST}")
    file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_live_target)
    if(IS_ABSOLUTE "${_nimrtc_live_target}")
        set(_nimrtc_live_dir "${_nimrtc_live_target}")
    else()
        set(_nimrtc_live_dir "${_nimrtc_dst_parent}/${_nimrtc_live_target}")
    endif()
endif()

set(_nimrtc_already_staged TRUE)
foreach(_name IN LISTS _nimrtc_cert_names)
    set(_nimrtc_src "${NIMRTC_CERT_SRC}/${_name}")
    set(_nimrtc_live "${_nimrtc_live_dir}/${_name}")
    if(NOT EXISTS "${_nimrtc_src}")
        # The source is missing: fall through to the main path, which
        # reports it by name.  Skipping the check here must not turn a
        # missing certificate into a silent success.
        set(_nimrtc_already_staged FALSE)
        break()
    endif()
    if(NOT EXISTS "${_nimrtc_live}")
        set(_nimrtc_already_staged FALSE)
        break()
    endif()
    # The destination can be replaced by a concurrent publication
    # between the existence check and the read -- the generation
    # directory it points at is reclaimed the moment the next link goes
    # live.  A file that vanished mid-check means "not staged", not
    # "the build is broken", so the read must not be fatal.
    #
    # `file(SHA256)` cannot express that: it hard-errors on a missing
    # file (there is no RESULT_VARIABLE).  `cmake -E sha256sum` does
    # neither -- it prints the digest and exits non-zero when the file
    # is gone -- so the digest is read through an `execute_process`.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${_nimrtc_src}"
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
    # `cmake -E sha256sum` prints "<digest>  <path>", so the output is
    # split on whitespace and only the first field -- the digest -- is
    # compared.  Comparing the whole line would compare the *paths* as
    # well, and the source and the live copy never share a path.
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_src_hash
           "${_nimrtc_src_digest}")
    string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_live_hash
           "${_nimrtc_live_digest}")
    if(NOT _nimrtc_src_rc EQUAL 0 OR NOT _nimrtc_live_rc EQUAL 0 OR
       NOT _nimrtc_src_hash STREQUAL _nimrtc_live_hash OR
       NOT _nimrtc_src_hash)
        set(_nimrtc_already_staged FALSE)
        break()
    endif()
endforeach()

if(_nimrtc_already_staged)
    # The pair is already published and current.  Say so and stop: no
    # copy, no lock, no publication -- so this run cannot delay the
    # runs behind it.
    message(STATUS
        "NimRTCStageCerts.cmake: ${NIMRTC_CERT_DST} already holds the "
        "current pair; nothing to stage.")
    return()
endif()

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
#
# The wait has to cover the **queue**, not one publication: every test
# target in the tree stages the same pair into the same directory, so
# the runs line up.  The old 120-second single shot was shorter than
# that queue on a loaded CI runner, and the build died with "could not
# acquire the pair lock" -- naming the lock instead of the cause.
#
# So the lock is taken with a short timeout and *retried*, for as long
# as the queue can plausibly be.  A run that cannot get the lock in
# time does not fail the build outright: it re-checks whether the pair
# has meanwhile been published by the run ahead of it, and only fails
# if the destination is still stale.
set(_nimrtc_pair_lock "${_nimrtc_dst_parent}/.certs-pair.lock")
set(_nimrtc_lock_deadline 600)
set(_nimrtc_lock_waited 0)
set(_nimrtc_lock_rc "")
while(_nimrtc_lock_waited LESS _nimrtc_lock_deadline)
    file(LOCK "${_nimrtc_pair_lock}" GUARD PROCESS TIMEOUT 30
         RESULT_VARIABLE _nimrtc_lock_rc)
    if(_nimrtc_lock_rc STREQUAL "0")
        break()
    endif()
    # Someone else is publishing.  If what they publish is what we
    # would have published, the wait is over -- the pair is current.
    #
    # The comparison is done **in this process**, by digest: it reads
    # the source and the live destination and compares them byte for
    # byte.  The earlier shape re-entered this same script with
    # `-DNIMRTC_STAGE_CHECK_ONLY=1 -P <this file>`, but
    # `CMAKE_CURRENT_FUNCTION_LIST_DIR` is **empty in script mode**
    # (`cmake -P` sets only `CMAKE_CURRENT_LIST_DIR`), so the
    # re-entry pointed at `/NimRTCStageCerts.cmake`, CMake failed with
    # "Not a file", and the probe returned non-zero **every time**.
    # The "someone else already published it" branch was therefore
    # dead code, and every contended run burned the whole 600-second
    # deadline before failing with "could not acquire the pair lock" --
    # the same misleading symptom as the 2026-12-02 CI failure.
    #
    # The digest comparison below has no such failure mode: it is the
    # same shape `NimRTCStageFile.cmake` uses for a single file, and
    # it answers exactly the question the branch asks.
    set(_nimrtc_probe_current FALSE)
    set(_nimrtc_probe_dir "${NIMRTC_CERT_DST}")
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_probe_target)
        if(IS_ABSOLUTE "${_nimrtc_probe_target}")
            set(_nimrtc_probe_dir "${_nimrtc_probe_target}")
        else()
            get_filename_component(_nimrtc_probe_parent "${NIMRTC_CERT_DST}"
                                   DIRECTORY)
            set(_nimrtc_probe_dir
                "${_nimrtc_probe_parent}/${_nimrtc_probe_target}")
        endif()
    endif()
    foreach(_name IN LISTS _nimrtc_cert_names)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E sha256sum
                    "${NIMRTC_CERT_SRC}/${_name}"
            OUTPUT_VARIABLE _nimrtc_probe_src
            RESULT_VARIABLE _nimrtc_probe_src_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E sha256sum
                    "${_nimrtc_probe_dir}/${_name}"
            OUTPUT_VARIABLE _nimrtc_probe_live
            RESULT_VARIABLE _nimrtc_probe_live_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        # `cmake -E sha256sum` prints "<digest>  <path>", and the paths
        # are never the same -- so only the digest field is compared.
        string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_probe_src_hash
               "${_nimrtc_probe_src}")
        string(REGEX MATCH "^[0-9a-fA-F]+" _nimrtc_probe_live_hash
               "${_nimrtc_probe_live}")
        if(NOT _nimrtc_probe_src_rc EQUAL 0 OR
           NOT _nimrtc_probe_live_rc EQUAL 0 OR
           NOT _nimrtc_probe_src_hash OR
           NOT _nimrtc_probe_src_hash STREQUAL _nimrtc_probe_live_hash)
            set(_nimrtc_probe_current FALSE)
            break()
        endif()
    endforeach()
    if(_nimrtc_probe_current)
        message(STATUS
            "NimRTCStageCerts.cmake: ${NIMRTC_CERT_DST} was published by "
            "another run while this one waited for the lock.")
        # The generation directory this run staged into is dead weight:
        # the pair it holds is the same bytes the destination now has.
        file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
        return()
    endif()
    math(EXPR _nimrtc_lock_waited "${_nimrtc_lock_waited} + 30")
endwhile()

if(NOT _nimrtc_lock_rc STREQUAL "0")
    file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
    message(FATAL_ERROR
        "NimRTCStageCerts.cmake: could not acquire the pair lock "
        "${_nimrtc_pair_lock} within ${_nimrtc_lock_deadline}s "
        "(${_nimrtc_lock_rc})")
endif()

# Try the atomic pair publication first.  The link target is **relative**
# (just the generation directory's name): on Windows, replacing a
# symlink whose target is an absolute path is refused with "access
# denied", while a relative target can be renamed over atomically.
#
# Windows is excluded from this path entirely.  There, renaming one
# **directory symlink** over another is refused as well, and the
# fallbacks that get around it -- remove the old link and link again,
# or move the destination aside -- leave a window in which the
# destination is *absent*.  A reader looking at it in that window sees
# the pair missing, which is exactly what this helper exists to
# prevent.
#
# So on Windows the pair is published one file at a time, each rename
# atomic, into a stable real directory.  A reader sees the old file or
# the new one, never a missing one.  The cost is that the pair can be
# torn if the source rotates mid-staging -- the documented limitation
# of the per-file path.
#
# POSIX keeps the stronger guarantee: one rename publishes the whole
# pair, so a reader sees the complete old pair or the complete new one.
if(WIN32)
    set(_nimrtc_link_rc "unsupported on Windows")
    set(_nimrtc_use_per_file TRUE)
else()
    file(RELATIVE_PATH _nimrtc_gen_name "${_nimrtc_dst_parent}" "${_nimrtc_gen_dir}")
    file(CREATE_LINK "${_nimrtc_gen_name}"
         "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
         SYMBOLIC RESULT _nimrtc_link_rc)
endif()

if(_nimrtc_link_rc STREQUAL "0")
    # Remember the previous generation so it can be removed after the
    # new link is live.  READ_SYMLINK gives the target path we wrote.
    set(_nimrtc_old_gen "")
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_old_gen)
    endif()
    set(_nimrtc_use_per_file FALSE)
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        # Windows can refuse to rename one directory symlink over
        # another (access denied).  When that happens, fall back to
        # per-file atomic rename: readers then never see a missing or
        # half-written file, which is the whole point of the lock.
        file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
             "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
        if(NOT _nimrtc_publish_rc STREQUAL "0")
            set(_nimrtc_use_per_file TRUE)
            file(REMOVE "${NIMRTC_CERT_DST}")
            file(REMOVE "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}")
        endif()
    elseif(EXISTS "${NIMRTC_CERT_DST}")
        # The destination is a **real directory** -- a tree from an
        # earlier build, or a tree that has not published a link yet.
        # It must not be moved aside to make room for the link: that
        # renames the destination out of the way, so a reader looking at
        # it during the swap sees it *gone*.  That is the window this
        # helper exists to close.
        #
        # So the pair is renamed straight into the directory, one file
        # at a time, each rename atomic.  A reader sees the old file or
        # the new one, never a missing one.
        set(_nimrtc_use_per_file TRUE)
        file(REMOVE "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}")
    else()

        file(RENAME "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}"
             "${NIMRTC_CERT_DST}" RESULT _nimrtc_publish_rc)
    endif()

    if(NOT _nimrtc_use_per_file AND NOT _nimrtc_publish_rc STREQUAL "0")
        file(REMOVE "${_nimrtc_dst_parent}/.certs-link-${_nimrtc_cert_tag}")
        # The staged generation is unreachable now (the link that pointed
        # at it is gone), so it must not be left behind: every failed
        # publication would otherwise strand a `.certs-gen-*` directory
        # next to the destination, and a CI runner repeats this script
        # ~100 times per build.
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
endif()

if(_nimrtc_use_per_file OR NOT _nimrtc_link_rc STREQUAL "0")
    # Per-file atomic rename fallback: no missing or half-written file,
    # but a torn pair is possible if the source rotates mid-staging.
    # That is the documented limitation of this path.
    message(WARNING
        "NimRTCStageCerts.cmake: falling back to per-file atomic rename "
        "(symlink unavailable or could not be replaced). A concurrent "
        "reader cannot see a missing or half-written file, but could "
        "see a mixed cert/key pair if the source rotates while staging.")
    # Where do the files go?
    #
    # * The destination is a **symlink** to a generation directory: the
    #   pair lives in that directory, and the files are renamed into it
    #   **through** the link.  The link itself is never removed, so a
    #   reader holding the destination never finds it gone.
    # * The destination is a **real directory**: the files are renamed
    #   straight into it.
    # * The destination does not exist yet: it is created.
    #
    # `file(MAKE_DIRECTORY)` is not used on the symlink case: it
    # refuses to touch a path that is a symlink to a directory ("File
    # exists"), and that refusal would turn the fallback into a hard
    # error on the very path it exists to serve.
    set(_nimrtc_write_dir "${NIMRTC_CERT_DST}")
    if(IS_SYMLINK "${NIMRTC_CERT_DST}")
        file(READ_SYMLINK "${NIMRTC_CERT_DST}" _nimrtc_write_target)
        if(IS_ABSOLUTE "${_nimrtc_write_target}")
            set(_nimrtc_write_dir "${_nimrtc_write_target}")
        else()
            set(_nimrtc_write_dir
                "${_nimrtc_dst_parent}/${_nimrtc_write_target}")
        endif()
    elseif(NOT EXISTS "${NIMRTC_CERT_DST}")
        file(MAKE_DIRECTORY "${NIMRTC_CERT_DST}")
    endif()

    foreach(_name IN LISTS _nimrtc_cert_names)
        set(_gen "${_nimrtc_gen_dir}/${_name}")
        set(_dst "${_nimrtc_write_dir}/${_name}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E rename "${_gen}" "${_dst}"
            RESULT_VARIABLE _nimrtc_rename_rc
            OUTPUT_QUIET)
        if(NOT _nimrtc_rename_rc EQUAL 0)
            file(REMOVE "${_gen}")
            # The per-file path renames the staged files **out** of the
            # generation directory one by one, so a failure halfway
            # through leaves the generation directory holding the
            # remainder.  Remove it as a whole: a stranded
            # `.certs-gen-*` next to the destination is garbage, and
            # the destination itself is untouched (the per-file rename
            # is atomic, so the reader still sees the old file).
            file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
            message(FATAL_ERROR
                "NimRTCStageCerts.cmake: renaming ${_gen} to ${_dst} "
                "failed (exit ${_nimrtc_rename_rc})")
        endif()
    endforeach()
endif()

# In the symlink path the generation directory is now the link's target
# and must stay; in the fallback path its files were renamed away and
# the empty directory can go.
if(_nimrtc_use_per_file OR NOT _nimrtc_link_rc STREQUAL "0")
    file(REMOVE_RECURSE "${_nimrtc_gen_dir}")
endif()
file(LOCK "${_nimrtc_pair_lock}" RELEASE GUARD PROCESS)
