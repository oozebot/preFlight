#/|/ Copyright (c) preFlight 2025+ oozeBot, LLC
#/|/ Copyright (c) Prusa Research 2017 - 2023 Tomáš Mészáros @tamasmeszaros, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Filip Sykala @Jony01, Oleksandra Iushchenko @YuSanka, Lukáš Hejl @hejllukas, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Vojtěch Král @vojtechkral
#/|/ Copyright (c) 2023 Ben Greiner
#/|/ Copyright (c) 2021 D-mo @dimitry-ishenko
#/|/ Copyright (c) 2020 Pascal de Bruijn @pmjdebruijn
#/|/ Copyright (c) 2019 Sam Segers
#/|/ Copyright (c) 2019 Colin Gilgenbach @hexane360
#/|/ Copyright (c) 2018 Dan Kortschak
#/|/
#/|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
#/|/
cmake_minimum_required(VERSION 3.13)

# CMake 4.x removed support for cmake_minimum_required < 3.5
# Some bundled deps and find modules use older versions
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

# CMake 3.30+: use legacy FindBoost instead of BoostConfig.cmake
if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()
# CMake 3.31+: allow add_custom_command() with OUTPUT in subdirectories
if(POLICY CMP0175)
  cmake_policy(SET CMP0175 OLD)
endif()

project(preFlight)

# The deps prefix can hold both Debug and Release variants of a package. Without a mapping CMake
# resolves a RelWithDebInfo or MinSizeRel link to whichever variant the package config lists
# first, which can be a debug-CRT library inside a release-CRT process. The trailing empty entry
# keeps packages that ship a single variant resolvable.
set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO "RelWithDebInfo;Release;")
set(CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL "MinSizeRel;Release;")

include("version.inc")
include(GNUInstallDirs)

set(PREFLIGHT_RESOURCES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resources")
file(TO_NATIVE_PATH "${PREFLIGHT_RESOURCES_DIR}" PREFLIGHT_RESOURCES_DIR_WIN)

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "No build type selected, default to Release")
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type (default Release)" FORCE)
endif()

if(DEFINED ENV{PREFLIGHT_STATIC})
        set(PREFLIGHT_STATIC_INITIAL $ENV{PREFLIGHT_STATIC})
else()
        if (MSVC OR MINGW OR APPLE)
                set(PREFLIGHT_STATIC_INITIAL 1)
        else()
                set(PREFLIGHT_STATIC_INITIAL 0)
        endif()
endif()

option(PREFLIGHT_STATIC 			"Compile preFlight with static libraries (Boost, TBB, glew)" ${PREFLIGHT_STATIC_INITIAL})
option(PREFLIGHT_GUI    			"Compile preFlight with GUI components (OpenGL, wxWidgets)" 1)
option(PREFLIGHT_FHS               "Assume preFlight is to be installed in a FHS directory structure" 0)
option(PREFLIGHT_PCH               "Use precompiled headers" 1)
option(PREFLIGHT_MSVC_COMPILE_PARALLEL "Compile on Visual Studio in parallel" 1)
option(PREFLIGHT_ASAN              "Enable ASan on Clang and GCC" 0)
option(PREFLIGHT_UBSAN             "Enable UBSan on Clang and GCC" 0)
option(PREFLIGHT_ENABLE_FORMAT_STEP "Enable compilation of STEP file support" ON)
option(PREFLIGHT_LOG_TO_FILE       "Enable logging into file")
option(PREFLIGHT_BUILD_TESTS       "Build the in-process unit test suite (tests/unit, Catch2)" OFF)
option(PREFLIGHT_TEST_HOOKS        "Compile the environment-driven test hooks (build.sh -debug)" OFF)
# The crash report has a platform backend on Windows x64 and ARM64, Linux and macOS; elsewhere its entry points are
# inline no-ops. The Windows backend walks the x64 or the ARM64 registers, so on Windows the knob starts ON for those
# two targets only. The target is the one the compiler builds for (its architecture ID, detected by project() above:
# x64, ARM64, ARM64EC, X86), never CMAKE_SYSTEM_PROCESSOR, which names the host as the cmake process sees it: AMD64
# for an x64 cmake under emulation on an ARM64 machine, and the host's for a cross-compile without a toolchain file.
set(_crash_report_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
if (_crash_report_arch STREQUAL "")
    set(_crash_report_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif ()
string(TOLOWER "${_crash_report_arch}" _crash_report_arch_lower)
if (_crash_report_arch_lower MATCHES "^(x64|amd64|x86_64|arm64|aarch64)$")
    set(_crash_report_supported TRUE)
else ()
    set(_crash_report_supported FALSE)
endif ()
if ((WIN32 AND _crash_report_supported) OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(PREFLIGHT_CRASH_REPORT_INITIAL ON)
else ()
    set(PREFLIGHT_CRASH_REPORT_INITIAL OFF)
endif ()
option(PREFLIGHT_CRASH_REPORT      "Compile the crash report (its core and the platform backend)" ${PREFLIGHT_CRASH_REPORT_INITIAL})
# A value from the cache or the command line is kept by option(): a Windows target the backend does not support with
# the knob ON stops here rather than deep in the backend's compile.
if (WIN32 AND PREFLIGHT_CRASH_REPORT AND NOT _crash_report_supported)
    message(FATAL_ERROR "PREFLIGHT_CRASH_REPORT is ON for a Windows ${_crash_report_arch} target, but the Windows "
        "crash report backend supports x64 and ARM64 only. Configure with -DPREFLIGHT_CRASH_REPORT=OFF, or delete this "
        "build directory's CMakeCache.txt (build.bat -clean) so the knob takes its initial value, OFF for this target.")
endif ()
message(STATUS "PREFLIGHT_CRASH_REPORT: ${PREFLIGHT_CRASH_REPORT} (initial value ${PREFLIGHT_CRASH_REPORT_INITIAL} "
    "for target ${CMAKE_SYSTEM_NAME} ${_crash_report_arch})")
option(PREFLIGHT_REPO_URL          "Preset repo URL")
# Legacy Clipper 6.4.2 support has been removed

# Desktop integration: when ON, the app can prompt the user to create .desktop files and icons at runtime.
# The upstream logic forced this OFF for FHS builds, but preFlight needs it ON for Flatpak.
option(PREFLIGHT_DESKTOP_INTEGRATION "Allow performing desktop integration during runtime" ON)
option(PREFLIGHT_PYTHON_PREPROCESSOR "Enable Python pre-processor scripting via embedded interpreter" ON)
# Replaces the process-wide malloc/free with TBB's scalable allocator at start-up.
# Uses the deps-built shared tbbmalloc.dll + tbbmalloc_proxy.dll (deps/+TBBMallocProxy),
# deployed next to the executables; a process that cannot load them keeps the C runtime
# allocator. Windows-only; measured 10-17% faster slicing.
# oneTBB does not build tbbmalloc_proxy for Windows ARM64, so that target keeps the CRT allocator.
if (WIN32 AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
    set(_tbbmalloc_proxy_default ON)
else ()
    set(_tbbmalloc_proxy_default OFF)
endif ()
option(PREFLIGHT_TBBMALLOC_PROXY "Route the process allocator through tbbmalloc_proxy (Windows only)" ${_tbbmalloc_proxy_default})

set(PREFLIGHT_GTK "2" CACHE STRING "GTK version to use with wxWidgets on Linux")

set(IS_CROSS_COMPILE FALSE)

if (PREFLIGHT_STATIC)
    # Prefer config scripts over find modules. This is helpful when building with
    # the static dependencies. Many libraries have their own export scripts
    # while having a Find<PkgName> module in standard cmake installation.
    # (e.g. CURL)
    set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)
endif ()

# Dependency build management
option(${PROJECT_NAME}_BUILD_DEPS "Build dependencies before the project" OFF)
option(${PROJECT_NAME}_DEPS_OUTPUT_QUIET "Don't print build output for dependencies" OFF)
set(${PROJECT_NAME}_DEPS_PRESET "default" CACHE STRING "Preset of the dependencies when ${PROJECT_NAME}_BUILD_DEPS is ON")
set(${PROJECT_NAME}_DEPS_BUILD_DIR "" CACHE PATH "Binary dir of the dependencies build when ${PROJECT_NAME}_BUILD_DEPS is ON")
if (${PROJECT_NAME}_BUILD_DEPS)
    include(deps/autobuild.cmake)
endif ()

if (APPLE)
    set(CMAKE_FIND_FRAMEWORK LAST)
    set(CMAKE_FIND_APPBUNDLE LAST)
    list(FIND CMAKE_OSX_ARCHITECTURES ${CMAKE_SYSTEM_PROCESSOR} _arch_idx)
    if (CMAKE_OSX_ARCHITECTURES AND _arch_idx LESS 0)
        set(IS_CROSS_COMPILE TRUE)
    endif ()
endif ()

# preFlight does not build or use the test suite or sandboxes

# Print out the PREFLIGHT_* cache options
get_cmake_property(_cache_vars CACHE_VARIABLES)
list (SORT _cache_vars)
foreach (_cache_var ${_cache_vars})
    if("${_cache_var}" MATCHES "^PREFLIGHT_")
        message(STATUS "${_cache_var}: ${${_cache_var}}")
    endif ()
endforeach()

if (PREFLIGHT_LOG_TO_FILE)
    add_definitions(-DPREFLIGHT_LOG_TO_FILE)
endif ()
if (PREFLIGHT_REPO_URL)
    add_definitions(-DPREFLIGHT_REPO_URL="${PREFLIGHT_REPO_URL}")
endif()
if (PREFLIGHT_GUI)
    add_definitions(-DPREFLIGHT_GUI)
endif ()

if(PREFLIGHT_DESKTOP_INTEGRATION)
    add_definitions(-DPREFLIGHT_DESKTOP_INTEGRATION)
endif ()

# The test hooks (GUI automation, the dialog auto-answer, setting overrides from the environment) are
# compiled into debug builds only; a release build carries none of them
if (PREFLIGHT_TEST_HOOKS)
    add_definitions(-DPREFLIGHT_TEST_HOOKS)
endif ()

# The crash report's core and platform backend; without it every crash report entry point is an inline no-op
if (PREFLIGHT_CRASH_REPORT)
    add_definitions(-DPREFLIGHT_CRASH_REPORT)
endif ()

if (MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL Clang)
    set(IS_CLANG_CL TRUE)

    # clang-cl can interpret SYSTEM header paths if -imsvc is used
    set(CMAKE_INCLUDE_SYSTEM_FLAG_CXX "-imsvc")

    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall \
        -Wno-old-style-cast -Wno-reserved-id-macro -Wno-c++98-compat-pedantic")
else ()
    set(IS_CLANG_CL FALSE)
endif ()

if (MSVC)
    # /MP is left off: Ninja already runs the compiles in parallel, and both together
    # spawn N*M compiler processes that exhaust heap memory.
    # /bigobj (Increase Number of Sections in .Obj file)
    # error C3859: virtual memory range for PCH exceeded; please recompile with a command line option of '-Zm90' or greater
    # Generate symbols at every build target, even for the release.
    add_compile_options(-bigobj -Zm520 /Zi)
    # Disable STL4007: Many result_type typedefs and all argument_type, first_argument_type, and second_argument_type typedefs are deprecated in C++17.
    #FIXME Remove this line after eigen library adapts to the new C++17 adaptor rules.
    add_compile_options(-D_SILENCE_CXX17_ADAPTOR_TYPEDEFS_DEPRECATION_WARNING)
    # Disable warnings on conversion from unsigned to signed (possible loss of data)
    # C4244: 'conversion' conversion from 'type1' to 'type2', possible loss of data. An integer type is converted to a smaller integer type.
    # C4267: The compiler detected a conversion from size_t to a smaller type.
    add_compile_options(/wd4244 /wd4267)
    # Enforce strict C++ conformance, so our code that compiles on MSVC also compiles on GCC and clang.
    add_compile_options(/permissive-)
endif ()

if (MINGW)
    add_compile_options(-Wa,-mbig-obj)
endif ()

if (NOT MSVC)
    # ARMs (Raspberry PI) use an unsigned char by default. Let's make it consistent on all platforms.
    add_compile_options(-fsigned-char)
endif ()

# Display and check CMAKE_PREFIX_PATH
message(STATUS "PREFLIGHT_STATIC: ${PREFLIGHT_STATIC}")
if (NOT "${CMAKE_PREFIX_PATH}" STREQUAL "")
    message(STATUS "CMAKE_PREFIX_PATH: ${CMAKE_PREFIX_PATH} (from cache or command line)")
    set(PREFIX_PATH_CHECK ${CMAKE_PREFIX_PATH})
elseif (NOT "$ENV{CMAKE_PREFIX_PATH}" STREQUAL "")
    message(STATUS "CMAKE_PREFIX_PATH: $ENV{CMAKE_PREFIX_PATH} (from environment)")
    set(PREFIX_PATH_CHECK $ENV{CMAKE_PREFIX_PATH})
else ()
    message(STATUS "CMAKE_PREFIX_PATH: (default)")
endif ()

foreach (DIR ${PREFIX_PATH_CHECK})
    if (NOT EXISTS "${DIR}")
        message(WARNING "CMAKE_PREFIX_PATH element doesn't exist: ${DIR}")
    endif ()
endforeach ()

# Add our own cmake module path.
list(APPEND CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR}/cmake/modules/)

enable_testing ()

# Enable C++20 language standard (C++23 causes CGAL::Lazy_exact_nt bool conversion errors)
# Eigen 5.0.0 supports C++20, giving us concepts and other modern features
# TODO: Upgrade to C++23 when CGAL is updated for compatibility
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    # Add DEBUG flags to debug builds.
    add_compile_options("$<$<CONFIG:DEBUG>:-DDEBUG>")
endif()

# WIN10SDK_PATH is used to point CMake to the WIN10 SDK installation directory.
# We pick it from environment if it is not defined in another way
if(WIN32)
    if(NOT DEFINED WIN10SDK_PATH)
        if(DEFINED ENV{WIN10SDK_PATH})
                set(WIN10SDK_PATH "$ENV{WIN10SDK_PATH}")
        endif()
    endif()
    if(DEFINED WIN10SDK_PATH)
        if (EXISTS "${WIN10SDK_PATH}/include/winrt/windows.graphics.printing3d.h")
            set(WIN10SDK_INCLUDE_PATH "${WIN10SDK_PATH}/Include")
        else()
            message("WIN10SDK_PATH is invalid: ${WIN10SDK_PATH}")
            message("${WIN10SDK_PATH}/include/winrt/windows.graphics.printing3d.h was not found")
            message("STL fixing by WinSDK will not be compiled")
            unset(WIN10SDK_PATH)
        endif()
    else()
        # Try to use the default Windows 10 SDK path.
        set(WIN10SDK_INCLUDE_PATH "$ENV{WindowsSdkDir}/Include/$ENV{WindowsSDKVersion}")
        if (NOT EXISTS "${WIN10SDK_INCLUDE_PATH}/winrt/windows.graphics.printing3d.h")
            message("${WIN10SDK_INCLUDE_PATH}/winrt/windows.graphics.printing3d.h was not found")
            message("STL fixing by WinSDK will not be compiled")
            unset(WIN10SDK_INCLUDE_PATH)
        endif()
    endif()
    if(WIN10SDK_INCLUDE_PATH)
        message("Building with Win10 STL fixing service support")
        add_definitions(-DHAS_WIN10SDK)
        include_directories("${WIN10SDK_INCLUDE_PATH}")
    else()
        message("Building without Win10 STL fixing service support")
    endif()
endif()

if (APPLE)
    message("OS X SDK Path: ${CMAKE_OSX_SYSROOT}")
    if (CMAKE_OSX_DEPLOYMENT_TARGET)
        message("OS X Deployment Target: ${CMAKE_OSX_DEPLOYMENT_TARGET}")
    else ()
        message("OS X Deployment Target: (default)")
    endif ()
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)

    if (CMAKE_VERSION VERSION_LESS "3.1")
        # Workaround for an old CMake, which does not understand CMAKE_CXX_STANDARD.
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11")
    endif()

    # Boost on Raspberry-Pi does not link to pthreads.
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)

    find_package(DBus1 REQUIRED)
endif()

if (CMAKE_COMPILER_IS_GNUCC OR CMAKE_COMPILER_IS_GNUXX)
    # Adding -fext-numeric-literals to enable GCC extensions on definitions of quad float literals, which are required by Boost.
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fext-numeric-literals" )
endif()

if (NOT MSVC AND ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU" OR "${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang"))
    if (NOT MINGW)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall" )
    endif ()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-reorder" )

    # On GCC and Clang, no return from a non-void function is a warning only. Here, we make it an error.
    add_compile_options(-Werror=return-type)

    # removes LOTS of extraneous Eigen warnings (GCC only supports it since 6.1)
    # https://eigen.tuxfamily.org/bz/show_bug.cgi?id=1221
    if("${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_GREATER 6.0)
        add_compile_options(-Wno-ignored-attributes) # Tamas: Eigen include dirs are marked as SYSTEM
    endif()

    # Clang reports legacy OpenGL calls as deprecated. Turn off the warning for now
    # to reduce the clutter, we know about this one. It should be reenabled after
    # we finally get rid of the deprecated code.
    if("${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang")
        add_compile_options(-Wno-deprecated-declarations)
    endif()

    # Clang reports misleading indentation for some IF blocks because of mixing tabs with spaces.
    if("${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang")
        add_compile_options(-Wno-misleading-indentation)
    endif()

    #GCC generates loads of -Wunknown-pragmas when compiling igl. The fix is not easy due to a bug in gcc, see
    # https://gcc.gnu.org/bugzilla/show_bug.cgi?id=66943 or
    # https://gcc.gnu.org/bugzilla/show_bug.cgi?id=53431
    # We will turn the warning of for GCC for now:
    if("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
        add_compile_options(-Wno-unknown-pragmas)
    endif()

endif()

if (PREFLIGHT_ASAN)
    # ASAN should be available on MSVC starting with Visual Studio 2019 16.9
    # https://devblogs.microsoft.com/cppblog/address-sanitizer-for-msvc-now-generally-available/
    add_compile_options(-fsanitize=address)

    if (NOT MSVC)
        add_compile_options(-fno-omit-frame-pointer)
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=address")
        set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -fsanitize=address")
    endif ()

    if ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -lasan")
    endif ()
endif ()

if (PREFLIGHT_UBSAN)
    # Stacktrace for every report is enabled by default. It can be disabled by running preFlight with "UBSAN_OPTIONS=print_stacktrace=0".

    # Define macro PREFLIGHT_UBSAN to allow detection in the source code if this sanitizer is enabled.
    add_compile_definitions(PREFLIGHT_UBSAN)

    # Clang supports much more useful checks than GCC, so when Clang is detected, another checks will be enabled.
    # List of what GCC is checking: https://gcc.gnu.org/onlinedocs/gcc/Instrumentation-Options.html
    # List of what Clang is checking: https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html
    if ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "Clang")
        set(_ubsan_flags "-fsanitize=undefined,integer")
    else ()
        set(_ubsan_flags "-fsanitize=undefined")
    endif ()

    add_compile_options(${_ubsan_flags} -fno-omit-frame-pointer)

    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${_ubsan_flags}")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} ${_ubsan_flags}")
    set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} ${_ubsan_flags}")

    if ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -lubsan")
    endif ()
endif ()

if (APPLE)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Werror=partial-availability -Werror=unguarded-availability -Werror=unguarded-availability-new")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Werror=partial-availability -Werror=unguarded-availability -Werror=unguarded-availability-new")
endif ()

# LTO enables cross-module optimization during linking, providing 5-10% performance improvement
# with minimal code changes. Only applied to Release builds to avoid slower debug builds.
# Note: For multi-config generators (MSVC), CMAKE_BUILD_TYPE is empty at configure time,
# so we set *_RELEASE flags which are only used when building in Release mode.
if(MSVC)
    # MSVC: Whole Program Optimization (/GL) + Link-Time Code Generation (/LTCG)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /GL")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} /GL")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /LTCG")
    set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /LTCG")
    set(CMAKE_MODULE_LINKER_FLAGS_RELEASE "${CMAKE_MODULE_LINKER_FLAGS_RELEASE} /LTCG")
    message(STATUS "preFlight: Enabled Link-Time Optimization for Release builds (MSVC /GL + /LTCG)")
elseif(CMAKE_COMPILER_IS_GNUCC OR CMAKE_COMPILER_IS_GNUXX OR "${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang")
    # GCC/Clang: Link-Time Optimization (-flto)
    # Only set if CMAKE_BUILD_TYPE is Release (for single-config generators)
    if(NOT CMAKE_CONFIGURATION_TYPES OR CMAKE_BUILD_TYPE STREQUAL "Release")
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -flto")
        set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -flto")
        set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} -flto")
        set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} -flto")
        set(CMAKE_MODULE_LINKER_FLAGS_RELEASE "${CMAKE_MODULE_LINKER_FLAGS_RELEASE} -flto")

        # macOS: the LTO link compiles the bitcode into one temporary object and deletes it after the link, while
        # dsymutil reads the DWARF from that object through the binary's debug map. The link keeps it, one file per
        # target in the build directory (preFlight-lto.o for the application), so two links never share a path.
        if(APPLE)
            set(_preflight_lto_object "${CMAKE_BINARY_DIR}/$<TARGET_PROPERTY:NAME>-lto.o")
            add_link_options("$<$<CONFIG:Release>:LINKER:-object_path_lto,${_preflight_lto_object}>")
        endif()

        # Enable parallel LTO on supported compilers for faster linking
        if("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 10.0)
            # GCC 10+ supports parallel LTO jobs
            include(ProcessorCount)
            ProcessorCount(N_CORES)
            if(N_CORES GREATER 0)
                set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -flto=${N_CORES}")
                set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -flto=${N_CORES}")
                message(STATUS "preFlight: Enabled Link-Time Optimization for Release builds (GCC -flto=${N_CORES})")
            else()
                message(STATUS "preFlight: Enabled Link-Time Optimization for Release builds (GCC -flto)")
            endif()
        elseif("${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang")
            message(STATUS "preFlight: Enabled Link-Time Optimization for Release builds (Clang -flto)")
        else()
            message(STATUS "preFlight: Enabled Link-Time Optimization for Release builds (GCC -flto)")
        endif()
    endif()
endif()

# Linux Release builds carry debug information for crash reports: -g1 keeps function names, line tables and named
# inlined entries, compressed with zlib. Packaging moves it into a debug file archived by the binary's build ID and
# ships the binary stripped; a crash report is read from that archived debug file. The flags reach the LTO link
# through the language flags.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(PREFLIGHT_LINUX_DEBUG_INFO "-g1 -gz=zlib" CACHE STRING "Debug information flags of Linux Release builds")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} ${PREFLIGHT_LINUX_DEBUG_INFO}")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} ${PREFLIGHT_LINUX_DEBUG_INFO}")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} -Wl,--build-id")
    set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} -Wl,--build-id")
    set(CMAKE_MODULE_LINKER_FLAGS_RELEASE "${CMAKE_MODULE_LINKER_FLAGS_RELEASE} -Wl,--build-id")
    message(STATUS "preFlight: Linux Release debug information: ${PREFLIGHT_LINUX_DEBUG_INFO}, -Wl,--build-id")
endif()

# macOS Release builds carry debug information for crash reports: -g1 keeps function names, line tables and named
# inlined entries; Mach-O takes no -gz. Packaging collects it with dsymutil into a dSYM archived by the binary's
# LC_UUID, which the linker always writes, and ships the binary stripped; a crash report is read from that dSYM.
if(APPLE)
    set(PREFLIGHT_MACOS_DEBUG_INFO "-g1" CACHE STRING "Debug information flags of macOS Release builds")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} ${PREFLIGHT_MACOS_DEBUG_INFO}")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} ${PREFLIGHT_MACOS_DEBUG_INFO}")
    message(STATUS "preFlight: macOS Release debug information: ${PREFLIGHT_MACOS_DEBUG_INFO}")
endif()

set(LIBDIR_BIN ${CMAKE_CURRENT_BINARY_DIR}/src)
# For generated header files
include_directories(${LIBDIR_BIN}/platform)

if(WIN32)
    add_definitions(-D_USE_MATH_DEFINES -D_WIN32 -D_CRT_SECURE_NO_WARNINGS -D_SCL_SECURE_NO_WARNINGS)
    if(MSVC)
        # BOOST_ALL_NO_LIB: Avoid the automatic linking of Boost libraries on Windows. Rather rely on explicit linking.
        add_definitions(-DBOOST_ALL_NO_LIB -DBOOST_USE_WINAPI_VERSION=0x602 -D_WIN32_WINNT=0x0602 -DBOOST_SYSTEM_USE_UTF8 )
        add_compile_options("$<$<C_COMPILER_ID:MSVC>:/utf-8>")
        add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
    endif(MSVC)
endif(WIN32)

add_definitions(-DwxUSE_UNICODE -D_UNICODE -DUNICODE -DWXINTL_NO_GETTEXT_MACRO)

# Disable unsafe implicit wxString to const char* / std::string and vice versa. This implicit conversion breaks the UTF-8 encoding quite often.
add_definitions(-DwxNO_UNSAFE_WXSTRING_CONV)

# Find and configure boost
if(PREFLIGHT_STATIC)
    # Use static boost libraries.
    set(Boost_USE_STATIC_LIBS ON)
    # Use boost libraries linked statically to the C++ runtime.
    # set(Boost_USE_STATIC_RUNTIME ON)
endif()
#set(Boost_DEBUG ON)
# set(Boost_COMPILER "-mgw81")
# boost::process was introduced first in version 1.64.0,
# boost::beast::detail::base64 was introduced first in version 1.66.0
set(MINIMUM_BOOST_VERSION "1.83.0")
set(_boost_components "filesystem;thread;log;log_setup;locale;regex;chrono;atomic;date_time;iostreams;nowide;process")
find_package(Boost ${MINIMUM_BOOST_VERSION} REQUIRED COMPONENTS ${_boost_components})

find_package(Eigen3 3.3.7...<6.0 REQUIRED) # the range accepts Eigen 5.x

add_library(boost_libs INTERFACE)
add_library(boost_headeronly INTERFACE)

if (APPLE)
    # BOOST_ASIO_DISABLE_KQUEUE : prevents a Boost ASIO bug on OS X: https://svn.boost.org/trac/boost/ticket/5339
    target_compile_definitions(boost_headeronly INTERFACE BOOST_ASIO_DISABLE_KQUEUE)
endif()

if(PREFLIGHT_STATIC)
    target_compile_definitions(boost_headeronly INTERFACE BOOST_LOG_STATIC_LINK)
else()
    target_compile_definitions(boost_headeronly INTERFACE BOOST_LOG_DYN_LINK)
endif()

function(preflight_remap_configs targets from_Cfg to_Cfg)
    if(MSVC)
        string(TOUPPER ${from_Cfg} from_CFG)
    
        foreach(tgt ${targets})
            if(TARGET ${tgt})
                set_target_properties(${tgt} PROPERTIES MAP_IMPORTED_CONFIG_${from_CFG} ${to_Cfg})
            endif()
        endforeach()
    endif()
endfunction()

if(TARGET Boost::system)
    message(STATUS "Boost::boost exists")
    target_link_libraries(boost_headeronly INTERFACE Boost::boost)

    # Only from cmake 3.12
    # list(TRANSFORM _boost_components PREPEND Boost:: OUTPUT_VARIABLE _boost_targets)
    set(_boost_targets "")
    foreach(comp ${_boost_components})
        list(APPEND _boost_targets "Boost::${comp}")
    endforeach()

    target_link_libraries(boost_libs INTERFACE
        boost_headeronly # includes the custom compile definitions as well
        ${_boost_targets}
        )
    preflight_remap_configs("${_boost_targets}" RelWithDebInfo Release)
else()
    target_include_directories(boost_headeronly INTERFACE ${Boost_INCLUDE_DIRS})
    target_link_libraries(boost_libs INTERFACE boost_headeronly ${Boost_LIBRARIES})
endif()



# Find and configure intel-tbb
if(PREFLIGHT_STATIC)
    set(TBB_STATIC 1)
endif()
set(TBB_DEBUG 1)
find_package(TBB REQUIRED)
preflight_remap_configs(TBB::tbb RelWithDebInfo Release)
preflight_remap_configs(TBB::tbbmalloc RelWithDebInfo Release)
# include_directories(${TBB_INCLUDE_DIRS})
# add_definitions(${TBB_DEFINITIONS})
# if(MSVC)
#     # Suppress implicit linking of the TBB libraries by the Visual Studio compiler.
#     add_definitions(-D__TBB_NO_IMPLICIT_LINKAGE)
# endif()
# The Intel TBB library will use the std::exception_ptr feature of C++11.
# add_definitions(-DTBB_USE_CAPTURED_EXCEPTION=0)

find_package(CURL REQUIRED)

add_library(libcurl INTERFACE)
target_link_libraries(libcurl INTERFACE CURL::libcurl)

# Fixing curl's cmake config script bugs
if (NOT WIN32)
    # Required by libcurl
    find_package(ZLIB REQUIRED)
    target_link_libraries(libcurl INTERFACE ZLIB::ZLIB)
else()
    target_link_libraries(libcurl INTERFACE crypt32)
endif()

## OPTIONAL packages

# Find expat. We have our overriden FindEXPAT which exports libexpat target
# no matter what.
find_package(EXPAT REQUIRED)

add_library(libexpat INTERFACE)

if (TARGET EXPAT::EXPAT ) # found by a newer Find script
    target_link_libraries(libexpat INTERFACE EXPAT::EXPAT)
elseif(TARGET expat::expat) # found by a config script
    target_link_libraries(libexpat INTERFACE expat::expat)
else() # found by an older Find script
    target_link_libraries(libexpat INTERFACE ${EXPAT_LIBRARIES})
endif ()
# The deps build expat as a static library, and its headers declare every function dllimport on
# Windows unless XML_STATIC is defined; only the CONFIG-mode find carries that definition, so it is
# set here for every consumer and the link no longer depends on which find script succeeded.
if (WIN32)
    target_compile_definitions(libexpat INTERFACE XML_STATIC)
endif ()

find_package(PNG REQUIRED)

# libjpeg, beside libpng because both engine targets now compile a thumbnail encoder and a target
# created inside one subdirectory is not visible to a subdirectory CMake processed before it.
# libjpeg-turbo static builds produce jpeg-static.lib which FindJPEG cannot locate; when building
# against system libjpeg (distro packaging) the config package may not exist, so fall back to
# FindJPEG and create the expected target.
find_package(libjpeg-turbo CONFIG QUIET)
if(TARGET libjpeg-turbo::jpeg-static)
    if(NOT TARGET JPEG::JPEG)
        add_library(JPEG::JPEG ALIAS libjpeg-turbo::jpeg-static)
    endif()
else()
    find_package(JPEG REQUIRED)
endif()

set(OpenGL_GL_PREFERENCE "LEGACY")
find_package(OpenGL REQUIRED)

# GLAD is bundled in src/viewer and exported as PUBLIC, so GLEW is not searched for here.

# NanoSVG, resolved here rather than only inside src/DSKY, because the engine header
# luminary/model/schema/emboss/EmbossShape.hpp includes nanosvg/nanosvg.h and holds an NSVGimage.
# The guard keeps the GUI's own call harmless if this ever runs after it.
if (NOT TARGET NanoSVG::nanosvg)
    find_package(NanoSVG REQUIRED)
endif ()

# nlohmann_json, resolved here rather than inside src/luminary, because
# luminary/macro/custom_parameters/CustomParametersHandling.cpp includes nlohmann/json.hpp and the
# target a find_package creates is visible only in the directory that made the call and below.
# The guard keeps a second call elsewhere harmless.
if (NOT TARGET nlohmann_json::nlohmann_json)
    find_package(nlohmann_json REQUIRED)
endif ()

# Find the Cereal serialization library
find_package(cereal REQUIRED)
add_library(libcereal INTERFACE)
if (NOT TARGET cereal::cereal)
    target_link_libraries(libcereal INTERFACE cereal)
else()
    target_link_libraries(libcereal INTERFACE cereal::cereal)
endif()

# l10n
set(L10N_DIR "${PREFLIGHT_RESOURCES_DIR}/localization")
add_custom_target(gettext_make_pot
    COMMAND xgettext --keyword=L --keyword=_L --keyword=_u8L --keyword=L_CONTEXT:1,2c --keyword=_L_PLURAL:1,2 --keyword=_u8L_PLURAL:1,2 --add-comments=TRN --from-code=UTF-8 --debug --boost
        -f "${L10N_DIR}/list.txt"
        -o "${L10N_DIR}/preFlight.pot"
    COMMAND hintsToPot ${PREFLIGHT_RESOURCES_DIR} ${L10N_DIR}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Generate pot file from strings in the source tree"
)

add_custom_target(gettext_merge_community_po_with_pot
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Merge community po with new generated pot file"
)
file(GLOB L10N_PO_FILES "${L10N_DIR}/*/preFlight*.po")
# Merge every language against the preFlight pot so new strings reach all catalogs.
foreach(po_file ${L10N_PO_FILES})
    add_custom_command(
        TARGET gettext_merge_community_po_with_pot PRE_BUILD
        COMMAND msgmerge -N -o ${po_file} ${po_file} "${L10N_DIR}/preFlight.pot"
        # delete obsolete lines from resulting PO to avoid conflicts after a merging of it with wxWidgets.po
        COMMAND msgattrib --no-obsolete -o ${po_file} ${po_file}
        DEPENDS ${po_file}
    )
endforeach()

add_custom_target(gettext_concat_wx_po_with_po
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Concatenate and merge wxWidgets localization po with preFlight po file"
)
file(GLOB L10N_PO_FILES "${L10N_DIR}/*/preFlight*.po")
foreach(po_file ${L10N_PO_FILES})
    GET_FILENAME_COMPONENT(po_dir "${po_file}" DIRECTORY)
    GET_FILENAME_COMPONENT(po_dir_name "${po_dir}" NAME)
    SET(wx_po_file "${L10N_DIR}/wx_locale/${po_dir_name}.po")
    #SET(po_new_file "${po_dir}/preFlight_.po")
    add_custom_command(
        TARGET gettext_concat_wx_po_with_po PRE_BUILD
        COMMAND msgcat --use-first -o ${po_file} ${po_file} ${wx_po_file}
        # delete obsolete lines from resulting PO
        COMMAND msgattrib --no-obsolete -o ${po_file} ${po_file}
        DEPENDS ${po_file}
    )
endforeach()

add_custom_target(gettext_po_to_mo
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Generate localization mo files (binary) from po files (texts)"
)
file(GLOB L10N_PO_FILES "${L10N_DIR}/*/preFlight*.po")
foreach(po_file ${L10N_PO_FILES})
    GET_FILENAME_COMPONENT(po_dir "${po_file}" DIRECTORY)
    SET(mo_file "${po_dir}/preFlight.mo")
    add_custom_command(
        TARGET gettext_po_to_mo PRE_BUILD
        COMMAND msgfmt ARGS --check -o ${mo_file} ${po_file}
        #COMMAND msgfmt ARGS --check-compatibility -o ${mo_file} ${po_file}
        DEPENDS ${po_file}
    )
endforeach()

find_package(NLopt 1.4 REQUIRED)
preflight_remap_configs(NLopt::nlopt RelWithDebInfo Release)

# Z3, the SMT solver the sequential-print scheduler builds its model over, resolved here rather than
# inside a subdirectory because luminary/arrange/sequential/ compiles against z3++.h and CMake
# processes src/luminary before any directory that used to create the imported target. The guard
# keeps a later call harmless.
if (NOT TARGET z3::libz3)
    find_package(Z3 REQUIRED)
    preflight_remap_configs("z3::libz3" RelWithDebInfo Release)
endif ()

# Python pre-processor: embedded interpreter for G-code pre-processing scripts
if (PREFLIGHT_PYTHON_PREPROCESSOR)
    # CMake 4.3.0 through 4.3.2 misspell the variable that marks an ARM target in FindPython's
    # interpreter check, so on Windows ARM64 every ARM64 interpreter is rejected as the wrong
    # architecture. Defining the misspelled name makes that check see the ARM target.
    if (WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM"
        AND CMAKE_VERSION VERSION_GREATER_EQUAL 4.3 AND CMAKE_VERSION VERSION_LESS 4.4)
        set("_$_PYTHON_PREFIX}_ARCHITECTURE_ID" "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
    endif ()
    find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Embed)
    find_package(pybind11 CONFIG REQUIRED)
    message(STATUS "Python pre-processor: ON (Python ${Python3_VERSION})")

    # Bundled Python runtime for end users (no system Python required at runtime).
    # The runtime is downloaded by deps/+PythonRuntime and extracted to the deps destdir.
    # The bundled version MUST match the build Python's major.minor version (ABI compatibility).
    set(PYTHON_RUNTIME_DIR "${CMAKE_PREFIX_PATH}/python-runtime" CACHE PATH "Bundled Python runtime directory")
    if (EXISTS "${PYTHON_RUNTIME_DIR}")
        set(PYTHON_RUNTIME_AVAILABLE TRUE)
        # Version pinned in deps/+PythonRuntime/PythonRuntime.cmake
        set(PYTHON_RUNTIME_VERSION_MINOR 14)
        if (NOT Python3_VERSION_MAJOR EQUAL 3 OR NOT Python3_VERSION_MINOR EQUAL ${PYTHON_RUNTIME_VERSION_MINOR})
            message(FATAL_ERROR
                "Python version mismatch: build system found Python ${Python3_VERSION} "
                "but the bundled runtime is 3.${PYTHON_RUNTIME_VERSION_MINOR}.x. "
                "Install Python 3.${PYTHON_RUNTIME_VERSION_MINOR} or update the bundled runtime version "
                "in deps/+PythonRuntime/PythonRuntime.cmake.")
        endif ()
        message(STATUS "Python runtime bundle: ${PYTHON_RUNTIME_DIR}")
    else ()
        set(PYTHON_RUNTIME_AVAILABLE FALSE)
        message(STATUS "Python runtime bundle: NOT FOUND (end users will need Python installed)")
    endif ()
else ()
    message(STATUS "Python pre-processor: OFF")
endif ()

set(TOP_LEVEL_PROJECT_DIR ${PROJECT_SOURCE_DIR})
function(preflight_copy_dlls target)
    if ("${CMAKE_SIZEOF_VOID_P}" STREQUAL "8")
        set(_bits 64)
    elseif ("${CMAKE_SIZEOF_VOID_P}" STREQUAL "4")
        set(_bits 32)
    endif ()
    
    get_property(_is_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    get_target_property(_alt_out_dir ${target} RUNTIME_OUTPUT_DIRECTORY)

    if (_alt_out_dir)
        set (_out_dir "${_alt_out_dir}")
    elseif (_is_multi)
        set (_out_dir "$<TARGET_PROPERTY:${target},BINARY_DIR>/$<CONFIG>")
    else ()
        set (_out_dir "$<TARGET_PROPERTY:${target},BINARY_DIR>/${CMAKE_BUILD_TYPE}")
    endif ()

    # Removed: libgmp-10.dll and libmpfr-4.dll copy commands
endfunction()

add_subdirectory(build-utils)
add_subdirectory(bundled_deps)
# The Luminary engine, the preFlight GUI and the preFlight executable.
add_subdirectory(src)
if (PREFLIGHT_BUILD_TESTS)
    add_subdirectory(tests/unit)
endif ()

# Only an image that contains the engine may link luminary. Under the Microsoft toolchain luminary is
# an object library, and a target that links it directly takes a copy of every engine object. Every
# other target that compiles against the engine links luminary_api. The check runs on every platform
# so that an edit made on Linux or macOS cannot break the Windows build unseen.
set(_pf_engine_images preFlight preflight_tests)
function(preflight_check_engine_links _dir)
    get_property(_targets DIRECTORY "${_dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t ${_targets})
        get_target_property(_type ${_t} TYPE)
        if (NOT _type STREQUAL "INTERFACE_LIBRARY" AND NOT _t IN_LIST _pf_engine_images)
            get_target_property(_links ${_t} LINK_LIBRARIES)
            if (_links AND "luminary" IN_LIST _links)
                message(FATAL_ERROR "The target ${_t} links luminary. Under the Microsoft toolchain luminary is an "
                                    "object library, and a target that links it directly takes a copy of every "
                                    "engine object. Link luminary_api instead. If ${_t} is an image that must "
                                    "contain the engine, add it to _pf_engine_images in the root CMakeLists.txt.")
            endif ()
        endif ()
    endforeach()
    get_property(_subdirs DIRECTORY "${_dir}" PROPERTY SUBDIRECTORIES)
    foreach(_s ${_subdirs})
        preflight_check_engine_links("${_s}")
    endforeach()
endfunction()
preflight_check_engine_links("${CMAKE_CURRENT_SOURCE_DIR}")

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT preFlight_app_console)

add_dependencies(gettext_make_pot hintsToPot)

if (WIN32)
    install(DIRECTORY "${PREFLIGHT_RESOURCES_DIR}/" DESTINATION "${CMAKE_INSTALL_PREFIX}/resources")
elseif (PREFLIGHT_FHS)
    # CMAKE_INSTALL_FULL_DATAROOTDIR: read-only architecture-independent data root (share)
    set(PREFLIGHT_FHS_RESOURCES "${CMAKE_INSTALL_FULL_DATAROOTDIR}/preFlight")
    install(DIRECTORY ${PREFLIGHT_RESOURCES_DIR}/ DESTINATION ${PREFLIGHT_FHS_RESOURCES}
        PATTERN "*/udev" EXCLUDE
    )
    install(FILES src/platform/unix/preFlight.desktop DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
    install(FILES src/platform/unix/preFlightGcodeviewer.desktop DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
    install(FILES ${PREFLIGHT_RESOURCES_DIR}/icons/preFlight.svg
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps RENAME preFlight.svg
    )
    install(FILES ${PREFLIGHT_RESOURCES_DIR}/icons/preFlight-gcodeviewer.svg
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps RENAME preFlight-gcodeviewer.svg
    )
    install(DIRECTORY ${PREFLIGHT_RESOURCES_DIR}/udev/ DESTINATION lib/udev/rules.d)
    target_compile_definitions(preFlight PUBLIC PREFLIGHT_FHS PREFLIGHT_FHS_RESOURCES="${PREFLIGHT_FHS_RESOURCES}")
else ()
    install(FILES src/platform/unix/preFlight.desktop DESTINATION ${CMAKE_INSTALL_PREFIX}/resources/applications)
    install(FILES src/platform/unix/preFlightGcodeviewer.desktop DESTINATION ${CMAKE_INSTALL_PREFIX}/resources/applications)
    install(DIRECTORY "${PREFLIGHT_RESOURCES_DIR}/" DESTINATION "${CMAKE_INSTALL_PREFIX}/resources")
endif ()
