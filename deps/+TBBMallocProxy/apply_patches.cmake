#/|/ Copyright (c) preFlight 2025+ oozeBot, LLC
#/|/
#/|/ Released under AGPLv3 or higher
#/|/

# Applies every *.patch in PATCH_DIR to the working directory in name order and records each
# patch it applies or finds applied in a stamp, .applied_patches in the working directory, one
# line "<sha256>  <name>" per patch. A source tree patched by an earlier deps build then takes
# only the patches it has not taken yet.
#
# Per patch, in name order:
#   1. git apply --numstat must name at least one file under the working directory.
#   2. A stamp line for the name with the same hash skips the patch. A different hash stops the
#      step: the patch changed after it was applied, and the tree has to be unpacked again.
#   3. With no line, on a tree that had no stamp when this script started (a tree patched before
#      the stamp existed), the reverse check decides between "already applied" and applying.
#   4. Otherwise the patch is applied.
# A stamp line whose patch file is gone also stops the step, before any patch is looked at.
# A patch recorded in the stamp is never checked against the tree again, so a later patch may
# edit lines that an earlier one added.
#
# Run from the package source dir (ExternalProject runs PATCH_COMMAND there):
#   cmake -DGIT_EXECUTABLE=<git> -DPATCH_DIR=<dir> [-DPATCH_SET=<hash>] -P apply_patches.cmake
# PATCH_SET is not read here. The recipe passes the hash of the patch set in it so that a
# changed patch or script changes the command, and ExternalProject runs this step again.

if (NOT GIT_EXECUTABLE)
    message(FATAL_ERROR "apply_patches.cmake: GIT_EXECUTABLE is not set")
endif ()
if (NOT PATCH_DIR)
    message(FATAL_ERROR "apply_patches.cmake: PATCH_DIR is not set")
endif ()

file(GLOB _patches LIST_DIRECTORIES false "${PATCH_DIR}/*.patch")
list(SORT _patches)
if (NOT _patches)
    message(FATAL_ERROR "apply_patches.cmake: no *.patch file in ${PATCH_DIR}")
endif ()
set(_patch_names "")
foreach (_patch IN LISTS _patches)
    get_filename_component(_name "${_patch}" NAME)
    list(APPEND _patch_names "${_name}")
endforeach ()

set(_stamp "${CMAKE_CURRENT_SOURCE_DIR}/.applied_patches")

# ExternalProject unpacks the archive into <prefix>/src/<name>, with <prefix> named <name>-prefix.
# Deleting <prefix> makes the next deps build unpack the archive again and apply every patch.
get_filename_component(_src_name "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
get_filename_component(_prefix_dir "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(_prefix_name "${_prefix_dir}" NAME)
if (_prefix_name STREQUAL "${_src_name}-prefix")
    set(_recovery "delete ${_prefix_dir}")
else ()
    set(_recovery "delete the package's dep_<name>-prefix folder in the deps build directory")
endif ()

set(_stamp_names "")
set(_stamp_hashes "")
if (EXISTS "${_stamp}")
    set(_stamp_existed TRUE)
    file(STRINGS "${_stamp}" _stamp_lines)
    foreach (_line IN LISTS _stamp_lines)
        if (NOT _line MATCHES "^([0-9a-f]+)  (.+)$")
            message(FATAL_ERROR "apply_patches.cmake: ${_stamp} holds a line that is not "
                                "\"<sha256>  <name>\": \"${_line}\". To recover, ${_recovery}: "
                                "the next deps build unpacks the archive again and applies every patch.")
        endif ()
        set(_stamped_hash "${CMAKE_MATCH_1}")
        set(_stamped_name "${CMAKE_MATCH_2}")
        list(FIND _patch_names "${_stamped_name}" _at)
        if (_at EQUAL -1)
            message(FATAL_ERROR "apply_patches.cmake: ${_stamped_name} is recorded as applied in "
                                "${_stamp}, and ${PATCH_DIR} no longer holds it. A patch that was "
                                "applied cannot be taken back here. To recover, ${_recovery}: the next "
                                "deps build unpacks the archive again and applies every patch.")
        endif ()
        list(APPEND _stamp_names "${_stamped_name}")
        list(APPEND _stamp_hashes "${_stamped_hash}")
    endforeach ()
else ()
    set(_stamp_existed FALSE)
endif ()

foreach (_patch IN LISTS _patches)
    get_filename_component(_name "${_patch}" NAME)
    file(SHA256 "${_patch}" _hash)

    # git apply skips a file whose path it resolves outside the working directory and still
    # exits 0, which the reverse check below would report as already applied. An empty file
    # list means nothing in the patch would be touched here.
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --numstat "${_patch}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _files
        ERROR_VARIABLE _err
    )
    string(STRIP "${_files}" _files)
    if (NOT _rc EQUAL 0 OR _files STREQUAL "")
        message(FATAL_ERROR "apply_patches.cmake: ${_name} touches no file under ${CMAKE_CURRENT_SOURCE_DIR} "
                            "(git apply --numstat exit ${_rc}). A \"diff --git\" header resolves paths "
                            "against the enclosing checkout; use plain ---/+++ headers.\n${_err}")
    endif ()

    list(FIND _stamp_names "${_name}" _at)
    if (NOT _at EQUAL -1)
        list(GET _stamp_hashes ${_at} _stamped_hash)
        if (_stamped_hash STREQUAL _hash)
            message(STATUS "${_name}: applied before (recorded in .applied_patches), skipped")
            continue()
        endif ()
        message(FATAL_ERROR "apply_patches.cmake: ${_name} changed after it was applied to this tree "
                            "(recorded SHA-256 ${_stamped_hash}, file SHA-256 ${_hash}), so it cannot be "
                            "applied again. To recover, ${_recovery}: the next deps build unpacks the "
                            "archive again and applies every patch.")
    endif ()

    # A tree patched before the stamp existed: the reverse of an applied patch applies cleanly.
    if (NOT _stamp_existed)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" apply --reverse --check --ignore-space-change "${_patch}"
            RESULT_VARIABLE _rc
            OUTPUT_QUIET
            ERROR_QUIET
        )
        if (_rc EQUAL 0)
            message(STATUS "${_name}: already applied, skipped")
            file(APPEND "${_stamp}" "${_hash}  ${_name}\n")
            continue()
        endif ()
    endif ()

    message(STATUS "${_name}: applying")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --verbose --ignore-space-change --whitespace=fix "${_patch}"
        RESULT_VARIABLE _rc
    )
    if (NOT _rc EQUAL 0)
        message(FATAL_ERROR "apply_patches.cmake: ${_name} does not apply (git apply exit ${_rc})")
    endif ()
    file(APPEND "${_stamp}" "${_hash}  ${_name}\n")
endforeach ()
