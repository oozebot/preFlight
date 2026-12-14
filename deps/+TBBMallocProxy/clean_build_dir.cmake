#/|/ Copyright (c) preFlight 2025+ oozeBot, LLC
#/|/
#/|/ Released under AGPLv3 or higher
#/|/

# Empties the package's build directory so that the configure and build steps that follow start from nothing and
# compile every object again. The recipe runs it as a step between patch and configure, so it runs whenever the
# source tree changed (download, update or patch ran again), when the recipe or this script changed, and never when
# nothing changed. A build step that ran in a directory holding an earlier build would relink the allocator from the
# earlier build's objects.
#
#   cmake -DBINARY_DIR=<build dir> -DSOURCE_DIR=<source dir> -P clean_build_dir.cmake
#
# Refuses, deleting nothing, when either path is missing or relative, when the source directory or this script's
# directory is the build directory or lies inside it, or when the build directory is a file. Deletes nothing outside
# the build directory. A build directory that cannot be emptied stops the step.

foreach (_var BINARY_DIR SOURCE_DIR)
    if (NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
        message(FATAL_ERROR "clean_build_dir.cmake: ${_var} is not set; nothing was deleted")
    endif ()
    if (NOT IS_ABSOLUTE "${${_var}}")
        message(FATAL_ERROR "clean_build_dir.cmake: ${_var} is not an absolute path: ${${_var}}; nothing was deleted")
    endif ()
endforeach ()

# Forward slashes, no trailing slash, lower case: for comparison only.
function (_comparable out path)
    file(TO_CMAKE_PATH "${path}" _p)
    string(REGEX REPLACE "/+$" "" _p "${_p}")
    string(TOLOWER "${_p}" _p)
    set(${out} "${_p}" PARENT_SCOPE)
endfunction ()

_comparable(_bin "${BINARY_DIR}")
_comparable(_src "${SOURCE_DIR}")
_comparable(_own "${CMAKE_CURRENT_LIST_DIR}")
foreach (_inner IN ITEMS "${_src}" "${_own}")
    string(FIND "${_inner}/" "${_bin}/" _at)
    if (_at EQUAL 0)
        message(FATAL_ERROR "clean_build_dir.cmake: ${BINARY_DIR} is or contains ${_inner}; nothing was deleted")
    endif ()
endforeach ()

if (NOT EXISTS "${BINARY_DIR}")
    file(MAKE_DIRECTORY "${BINARY_DIR}")
    message(STATUS "TBBMallocProxy: build directory created: ${BINARY_DIR}")
    return ()
endif ()
if (NOT IS_DIRECTORY "${BINARY_DIR}")
    message(FATAL_ERROR "clean_build_dir.cmake: ${BINARY_DIR} is not a directory; nothing was deleted")
endif ()

file(REMOVE_RECURSE "${BINARY_DIR}")
if (EXISTS "${BINARY_DIR}")
    message(FATAL_ERROR "clean_build_dir.cmake: the build directory ${BINARY_DIR} could not be emptied: a process "
                        "holds a file in it. Close it and run build_deps.bat again.")
endif ()
file(MAKE_DIRECTORY "${BINARY_DIR}")
message(STATUS "TBBMallocProxy: build directory emptied: ${BINARY_DIR}")
