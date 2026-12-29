# Standalone out-of-tree consumer smoke test for an installed Lunivect SDK (T4S-SDK-01, ADR-0018, KI-024).
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(LunivectInstallSmoke LANGUAGES C)

set(LNV_SMOKE_MODE "static" CACHE STRING "Consumption mode: static or shared")
set_property(CACHE LNV_SMOKE_MODE PROPERTY STRINGS static shared)
if(LNV_SMOKE_MODE STREQUAL "static")
    # Static module archives include internal C++17 units (HarfBuzz, VMA, volk, Signalsmith Stretch);
    # enabling CXX lets CMake pick the C++ linker via IMPORTED_LINK_INTERFACE_LANGUAGES while
    # smoke_consumer.c stays pure C17. Shared mode stays pure C (no C++ linker needed).
    enable_language(CXX)
endif()

add_executable(lnv_install_smoke smoke_consumer.c)
set_target_properties(lnv_install_smoke PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)

if(LNV_SMOKE_MODE STREQUAL "shared")
    find_package(Lunivect CONFIG REQUIRED COMPONENTS Lunivect)
    target_link_libraries(lnv_install_smoke PRIVATE Lunivect::Lunivect)
    target_compile_definitions(lnv_install_smoke PRIVATE LNV_SMOKE_SHARED=1)
    if(WIN32)
        add_custom_command(TARGET lnv_install_smoke POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_RUNTIME_DLLS:lnv_install_smoke>
                $<TARGET_FILE_DIR:lnv_install_smoke>
            COMMAND_EXPAND_LISTS)
    endif()
elseif(LNV_SMOKE_MODE STREQUAL "static")
    find_package(Lunivect CONFIG REQUIRED COMPONENTS
        Core GPU Image Text Render2D Platform Animation Audio Media UI LayoutSyntax Layout App Game2D)
    target_link_libraries(lnv_install_smoke PRIVATE
        Lunivect::App
        Lunivect::Layout
        Lunivect::Audio
        Lunivect::Media
        Lunivect::Game2D)
else()
    message(FATAL_ERROR "Unsupported LNV_SMOKE_MODE='${LNV_SMOKE_MODE}'; expected 'static' or 'shared'.")
endif()
lnv_add_svg(lnv_install_smoke HEADER smoke_pictures.h PREFIX smoke_ FILES dot.svg)
