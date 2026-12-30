# Build system for SciLex. Single source of truth for compilation: warning
# policy, the sanitizer/coverage build variants, and the dependency on REAL.
# The root Makefile is a thin orchestrator over these targets.
#
# SciLex is header-only and depends on REAL's headers. By default it looks for
# them in a sibling checkout (the maintainer's local layout uses ../real-regex);
# override with cmake -DSCILEX_REAL_INCLUDE=...
# (e.g. the path printed by `python -c "import real; print(real.get_include())"`).
cmake_minimum_required(VERSION 3.16)

# Single source of truth for the version: pyproject.toml (which `make release`
# bumps and setup.py reads). Deriving it here means the CMake package version can
# never drift from the Python package — the defect that had left this frozen at
# 2026.6.1 while the wheels shipped 2026.6.3.
file(READ "${CMAKE_CURRENT_LIST_DIR}/pyproject.toml" _scilex_pyproject)
if(NOT _scilex_pyproject MATCHES "[\r\n]version = \"([0-9]+\\.[0-9]+\\.[0-9]+)\"")
  message(FATAL_ERROR "SciLex: could not parse the project version from pyproject.toml")
endif()
project(scilex VERSION "${CMAKE_MATCH_1}" LANGUAGES CXX)

# Use ccache as a compiler launcher when available (a no-op otherwise): the
# coverage / sanitizer / dual-compiler gates rebuild from scratch, so caching
# object files makes repeat runs near-instant. Override with -DUSE_CCACHE=OFF.
option(USE_CCACHE "Use ccache as the compiler launcher when found" ON)
if(USE_CCACHE)
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    endif()
endif()

option(SCILEX_SANITIZE "Build the tests with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(SCILEX_COVERAGE "Build the tests with LLVM source-based coverage instrumentation" OFF)

# Dependency resolution (REAL's headers), two modes:
#  * Default (local development): a sibling checkout, used live (uncommitted
#    cross-repo edits are visible). Override with -DSCILEX_REAL_INCLUDE=/path.
#  * CI / reproducible builds: -DSCILEX_FETCH_DEPS=ON fetches REAL with
#    FetchContent from a configurable repository + tag (no on-disk-layout
#    assumption). The repository defaults to the sibling git checkout where there
#    is one, else to GitHub's; pin another tag with -DSCILEX_REAL_TAG=v2026.12.0
option(SCILEX_FETCH_DEPS "Fetch the dependencies with FetchContent" OFF)

set(SCILEX_REAL_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../real-regex/include"
    CACHE PATH "Path to REAL's include directory (maintainer's default; override for your layout)")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../real-regex/.git")
    set(_scilex_real_repo "${CMAKE_CURRENT_SOURCE_DIR}/../real-regex")
else()
    set(_scilex_real_repo "https://github.com/RECHE23/real-regex")
endif()
set(SCILEX_REAL_REPO "${_scilex_real_repo}"
    CACHE STRING "REAL git repository (path or URL) when fetching")
# Default to REAL's released tag so a FetchContent build is reproducible (override
# with -DSCILEX_REAL_TAG=main to track the latest during co-development).
set(SCILEX_REAL_TAG "v2026.12.0" CACHE STRING "REAL git tag when fetching")
if(SCILEX_REAL_TAG MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)$")
    set(SCILEX_REAL_VERSION "${CMAKE_MATCH_1}")
elseif(_scilex_pyproject MATCHES "real-regex>=([0-9]+\\.[0-9]+\\.[0-9]+)")
    set(SCILEX_REAL_VERSION "${CMAKE_MATCH_1}")
else()
    message(FATAL_ERROR "SciLex: could not derive REAL's version from SCILEX_REAL_TAG or pyproject.toml")
endif()

if(SCILEX_FETCH_DEPS)
    include(FetchContent)
    # Source only (header-only): the dependency's own CMake must not join this build. From 3.18 a
    # SOURCE_SUBDIR that does not exist gives MakeAvailable exactly that; FetchContent_Populate, the
    # older spelling, is deprecated from 3.30 (CMP0169) and stays only for the 3.16/3.17 floor.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.18)
        FetchContent_Declare(real GIT_REPOSITORY "${SCILEX_REAL_REPO}" GIT_TAG "${SCILEX_REAL_TAG}"
                             SOURCE_SUBDIR no-cmake-here)
        FetchContent_MakeAvailable(real)
    else()
        FetchContent_Declare(real GIT_REPOSITORY "${SCILEX_REAL_REPO}" GIT_TAG "${SCILEX_REAL_TAG}")
        FetchContent_GetProperties(real)
        if(NOT real_POPULATED)
            FetchContent_Populate(real)
        endif()
    endif()
    set(SCILEX_REAL_INCLUDE "${real_SOURCE_DIR}/include")
endif()

if(NOT EXISTS "${SCILEX_REAL_INCLUDE}/real/real.hpp")
    message(FATAL_ERROR
        "REAL headers not found at SCILEX_REAL_INCLUDE='${SCILEX_REAL_INCLUDE}'. "
        "Use -DSCILEX_FETCH_DEPS=ON, or set -DSCILEX_REAL_INCLUDE=/path/to/real/include.")
endif()

# Header-only library: consumers link scilex::scilex to get both include paths.
add_library(scilex INTERFACE)
add_library(scilex::scilex ALIAS scilex)
target_include_directories(scilex INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
# Build tree: REAL's headers come from the resolved include path above. Install
# tree: a downstream find_package(scilex) instead links real::real, resolved by
# find_dependency(real) in scilexConfig.cmake — so the absolute build-tree path
# never leaks into the exported package.
target_include_directories(scilex SYSTEM INTERFACE $<BUILD_INTERFACE:${SCILEX_REAL_INCLUDE}>)
target_link_libraries(scilex INTERFACE $<INSTALL_INTERFACE:real::real>)
target_compile_features(scilex INTERFACE cxx_std_20)

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

# find_package(scilex CONFIG) support: export the interface target and generate a
# config package. The config calls find_dependency(real), so a downstream
# project gets the whole chain from a single find_package:
#   find_package(scilex CONFIG REQUIRED)
#   target_link_libraries(app PRIVATE scilex::scilex)
install(TARGETS scilex EXPORT scilexTargets)
install(EXPORT scilexTargets
    NAMESPACE scilex::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scilex)
include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/scilexConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/scilexConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scilex)
# Calendar versions: a breaking change waits for a month's first release (YYYY.M.0, RELEASING.md), so a version is
# compatible with an earlier one of the same year and month only; SameMinorVersion says exactly that (norm Q11).
# Header-only: a config written on a 64-bit host serves a 32-bit build as well.
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/scilexConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion
    ARCH_INDEPENDENT)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/scilexConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/scilexConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scilex)

if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    return()
endif()

# compile_commands.json in the build tree, for clangd (.clangd) and clang-tidy.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

enable_testing()

# The test harness (framework.hpp) is owned by SciForge — the ecosystem's shared
# infrastructure repository — and is never carried as a local copy. Resolution
# mirrors how this project finds its other sibling dependencies, two modes:
#  * Default (local development): a sibling checkout, used live. The maintainer's
#    layout uses ../sciforge; override with -DSCIFORGE_INCLUDE_DIR=/path.
#  * CI / reproducible builds: -DSCILEX_FETCH_SCIFORGE=ON fetches SciForge with
#    FetchContent from a configurable repository + tag. SCIFORGE_TAG is the same pin
#    as every workflow's and moves with them (sciforge tools/check-pins.sh reads it).
option(SCILEX_FETCH_SCIFORGE "Fetch SciForge (test harness) with FetchContent" OFF)
set(SCIFORGE_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../sciforge/include"
    CACHE PATH "Path to SciForge's include directory (maintainer's default; override for your layout)")
set(SCIFORGE_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../sciforge"
    CACHE STRING "SciForge git repository (path or URL) when fetching")
set(SCIFORGE_TAG "v2026.12.1" CACHE STRING "SciForge git tag when fetching")

if(SCILEX_FETCH_SCIFORGE)
    include(FetchContent)
    # Source only (header-only): the dependency's own CMake must not join this build. From 3.18 a
    # SOURCE_SUBDIR that does not exist gives MakeAvailable exactly that; FetchContent_Populate, the
    # older spelling, is deprecated from 3.30 (CMP0169) and stays only for the 3.16/3.17 floor.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.18)
        FetchContent_Declare(sciforge GIT_REPOSITORY "${SCIFORGE_REPO}" GIT_TAG "${SCIFORGE_TAG}"
                             SOURCE_SUBDIR no-cmake-here)
        FetchContent_MakeAvailable(sciforge)
    else()
        FetchContent_Declare(sciforge GIT_REPOSITORY "${SCIFORGE_REPO}" GIT_TAG "${SCIFORGE_TAG}")
        FetchContent_GetProperties(sciforge)
        if(NOT sciforge_POPULATED)
            FetchContent_Populate(sciforge)
        endif()
    endif()
    set(SCIFORGE_INCLUDE_DIR "${sciforge_SOURCE_DIR}/include")
endif()

if(NOT EXISTS "${SCIFORGE_INCLUDE_DIR}/sciforge/test/framework.hpp")
    message(FATAL_ERROR
        "SciForge test harness not found at SCIFORGE_INCLUDE_DIR='${SCIFORGE_INCLUDE_DIR}'. "
        "Use -DSCILEX_FETCH_SCIFORGE=ON, or set -DSCIFORGE_INCLUDE_DIR=/path/to/sciforge/include.")
endif()

file(GLOB SCILEX_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
add_executable(scilex_tests_bin ${SCILEX_TEST_SOURCES})
target_link_libraries(scilex_tests_bin PRIVATE scilex::scilex)
# The harness include path comes from SciForge, not from a local tests/ copy.
target_include_directories(scilex_tests_bin PRIVATE "${SCIFORGE_INCLUDE_DIR}")
# tests/test_spec.cpp pins the spec.dox examples against the independent oracle in fuzz/reference.hpp
# (it is not under include/, so it stays out of the coverage report).
target_include_directories(scilex_tests_bin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fuzz")
# tests/test_stream.cpp runs the example grammars, included by name as the fuzz and tsan targets do: a
# `../examples/` path would put them under tests/ for clang-tidy's header filter.
target_include_directories(scilex_tests_bin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/examples")
set_target_properties(scilex_tests_bin PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

# Warnings-as-errors everywhere. AppleClang accepts the Clang flag set.
if(MSVC)
    target_compile_options(scilex_tests_bin PRIVATE /W4 /WX /Zc:__cplusplus /EHsc /utf-8)
else()
    # -Wshadow is MSVC /W4's C4456/C4457/C4459 (a name hiding a local, a parameter or a global), and
    # -Wconversion -Wfloat-conversion -Wsign-conversion its C4244/C4267/C4245 (a conversion that may lose data or
    # its sign), which a POSIX-only local gate would otherwise first see in CI. GCC's -Wconversion leaves the sign out.
    target_compile_options(scilex_tests_bin PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wfloat-conversion -Wsign-conversion -Werror)
endif()

if(SCILEX_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "SCILEX_SANITIZE requires a GCC/Clang-family compiler")
    endif()
    # -fno-sanitize-recover: undefined behaviour stops the run; recovering, UBSan prints a line and the test passes.
    target_compile_options(scilex_tests_bin PRIVATE
        -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g -O1)
    target_link_options(scilex_tests_bin PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined)
    # GCC's bounds analysis reads the sanitizers' own checks as accesses: 14.3 reports a vector's one-element initializer
    # (its manual warns of such false positives). The other builds keep the warning, and this one runs the real check.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(scilex_tests_bin PRIVATE -Wno-array-bounds -Wno-stringop-overflow)
    endif()
endif()

if(SCILEX_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "SCILEX_COVERAGE requires a Clang-family compiler")
    endif()
    target_compile_options(scilex_tests_bin PRIVATE
        -fprofile-instr-generate -fcoverage-mapping -O0 -g)
    target_link_options(scilex_tests_bin PRIVATE -fprofile-instr-generate)
endif()

add_test(NAME run_tests COMMAND $<TARGET_FILE:scilex_tests_bin>)
