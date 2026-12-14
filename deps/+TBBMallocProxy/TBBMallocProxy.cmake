# Shared tbbmalloc + tbbmalloc_proxy for the optional process-allocator replacement
# (PREFLIGHT_TBBMALLOC_PROXY). Built from the same oneTBB source as the static TBB package,
# but malloc-only and shared, and installed into its own prefix subdirectory: a same-prefix
# install would overwrite the static package's lib/tbbmalloc.lib and lib/cmake/TBB configs.
# The proxy patches the release ucrtbase heap only; it is inert in /MDd Debug builds.
# oneTBB skips the proxy on Windows ARM64, so the package is not built there.
#
# Patch 0001 makes the proxy dry-run every replacement a runtime module is about to receive
# (export present, code page writable, trampoline location reachable and executable) and skip
# the module when any step is refused, instead of aborting the process from DllMain. The
# process then keeps the CRT allocator; an unknown prologue already took that path upstream.
# Patch 0002 adds the TBB_malloc_proxy_engage export, which runs the same replacement on
# request and returns whether ucrtbase took it. Upstream's DllMain replaces only on a static
# load. The executables load the proxy with LoadLibrary instead, so that a DLL that cannot be
# loaded leaves them on the CRT allocator rather than stopping them, and then call the export.
# Patch 0003 (0003-read-the-jump-to-a-kept-original-as-signed.patch) reads the displacement of
# an entry that is a single near jump as a signed value when the jump's target is kept as the
# original, and the dry run refuses the module when that target is not in the module's own code
# or when the kept _msize answers differently from the entry.
# Patch 0004 (0004-replace-ucrtbase-only.patch) replaces ucrtbase.dll only. An older runtime
# (msvcr100, msvcr110, msvcr120) keeps its own allocator whole.
# Patch 0005 (0005-keep-every-block-on-the-heap-that-owns-it.patch) replaces the five entries
# tbbmalloc cannot serve, _aligned_offset_malloc, _aligned_offset_realloc, _aligned_recalloc,
# _aligned_offset_recalloc and _recalloc, with routines that return a C runtime heap block in
# the runtime's own layout, so that the kept _aligned_free and _aligned_msize read it as they
# read any block of that heap. realloc and _aligned_realloc keep a C runtime block on its heap.
# Before the first write the dry run proves the helpers it calls (_malloc_base, _realloc_base)
# and the runtime's aligned layout, or skips the module. The proxy exports
# TBB_malloc_proxy_counters, which counts the calls of those routines and the blocks they make.
# A release ships only a pair that was engaged in a child process with every replaced entry,
# public and _o_, checked against the C runtime.
#
# The patches go through apply_patches.cmake, which applies them in name order and records each
# one with its SHA-256 in .applied_patches in the source tree. A patch recorded with the same
# hash is skipped, so a later patch may edit lines an earlier one added. A recorded patch whose
# file changed or is gone stops the step and names the folder to delete so that the next deps
# build unpacks the archive again. A tree patched before the stamp existed is read with the
# reverse check: there 0001 and 0002 report "already applied" and the later patches apply.
# The patch command carries PATCH_SET, one hash of every *.patch and of apply_patches.cmake, so
# that ExternalProject runs the patch step again whenever one of them changes.
# The step cleanbuilddir, between patch and configure, runs clean_build_dir.cmake, which empties
# the package's build directory. It runs whenever the source tree changed, and when this file or
# the script changed, so the build that follows compiles every object again: a build step run in
# a directory holding an earlier build would relink tbbmalloc from the earlier objects under
# incremental link-time code generation, and the relinked allocator is not the one a fresh build
# makes. To build the package from nothing at any time, delete its dep_TBBMallocProxy-prefix
# folder in the deps build directory.
# The patches carry plain ---/+++ headers on purpose: git apply treats a "diff --git" patch as
# relative to the enclosing checkout root and silently skips it when run from a deps source dir.
if (WIN32 AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
file(GLOB _tbbmalloc_proxy_patches LIST_DIRECTORIES false "${CMAKE_CURRENT_LIST_DIR}/*.patch")
list(SORT _tbbmalloc_proxy_patches)
set(_tbbmalloc_proxy_patch_set "")
foreach (_tbbmalloc_proxy_file IN LISTS _tbbmalloc_proxy_patches ITEMS "${CMAKE_CURRENT_LIST_DIR}/apply_patches.cmake")
    file(SHA256 "${_tbbmalloc_proxy_file}" _tbbmalloc_proxy_hash)
    get_filename_component(_tbbmalloc_proxy_name "${_tbbmalloc_proxy_file}" NAME)
    string(APPEND _tbbmalloc_proxy_patch_set "${_tbbmalloc_proxy_hash}  ${_tbbmalloc_proxy_name}\n")
endforeach ()
string(SHA256 _tbbmalloc_proxy_patch_set "${_tbbmalloc_proxy_patch_set}")
add_cmake_project(
    TBBMallocProxy
    URL "https://github.com/oneapi-src/oneTBB/archive/refs/tags/v2022.3.0.zip"
    URL_HASH SHA256=4f47379064f99cc50da8dde85e27651d3609ac6c3e0941b1c728a1b2dd1e4b68
    PATCH_COMMAND ${CMAKE_COMMAND} "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}" "-DPATCH_DIR=${CMAKE_CURRENT_LIST_DIR}"
                  "-DPATCH_SET=${_tbbmalloc_proxy_patch_set}"
                  -P "${CMAKE_CURRENT_LIST_DIR}/apply_patches.cmake"
    CMAKE_ARGS
        -DCMAKE_INSTALL_PREFIX:STRING=${${PROJECT_NAME}_DEP_INSTALL_PREFIX}/tbbmalloc-proxy
        -DBUILD_SHARED_LIBS:BOOL=ON
        -DTBB_BUILD=OFF
        -DTBBMALLOC_BUILD=ON
        -DTBBMALLOC_PROXY_BUILD=ON
        -DTBB_TEST=OFF
        -DTBB_STRICT=OFF
        -DCMAKE_DEBUG_POSTFIX=_debug
)
ExternalProject_Add_Step(dep_TBBMallocProxy cleanbuilddir
    COMMAND ${CMAKE_COMMAND} "-DBINARY_DIR=<BINARY_DIR>" "-DSOURCE_DIR=<SOURCE_DIR>"
            -P ${CMAKE_CURRENT_LIST_DIR}/clean_build_dir.cmake
    COMMENT "Emptying the TBBMallocProxy build directory"
    DEPENDEES patch
    DEPENDERS configure
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/clean_build_dir.cmake ${CMAKE_CURRENT_LIST_FILE}
)
endif ()
