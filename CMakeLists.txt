# Lunivect - Cross-platform Native Graphics & Multimedia Framework
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(Lunivect
    VERSION 0.1.0
    DESCRIPTION "Cross-platform native graphics & multimedia framework"
    HOMEPAGE_URL "https://github.com/cux-rn/lunivect"
    LANGUAGES C CXX)

if(PROJECT_IS_TOP_LEVEL)
    set(_lnv_dev ON)
else()
    set(_lnv_dev OFF)
endif()

option(LNV_BUILD_SHARED "Build Lunivect as shared libraries" OFF)
option(LNV_BUILD_TESTS "Build unit tests" ${_lnv_dev})
option(LNV_FUZZ "Build libFuzzer targets (Clang only)" OFF)
option(LNV_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
set(LNV_SANITIZE "" CACHE STRING "Sanitizers: e.g. 'address;undefined' or 'thread'")

# Modules (docs/architecture/04-modules.md). Only Core and the GPU common layer exist so far.
option(LNV_ENABLE_CORE "Core module (required)" ON)
if(NOT LNV_ENABLE_CORE)
    message(FATAL_ERROR "LNV_ENABLE_CORE cannot be disabled: every module depends on Core.")
endif()
option(LNV_ENABLE_GPU "GPU module (RHI)" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(LunivectCompilerOptions)
include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_subdirectory(third_party)
add_subdirectory(src/core)
if(LNV_ENABLE_GPU)
    add_subdirectory(src/gpu)
endif()

if(LNV_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---- Install / package ----------------------------------------------------------
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT LunivectTargets NAMESPACE Lunivect:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Lunivect)
include(CMakePackageConfigHelpers)
configure_package_config_file(cmake/LunivectConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/LunivectConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Lunivect)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LunivectConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LunivectConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/LunivectConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Lunivect)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/lunivect)
