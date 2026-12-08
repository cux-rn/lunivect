# Standalone minimal configuration build: Embed UI (04-modules §3, T2-APP-02).
# Builds Lunivect with Platform and App disabled to prove zero dependency creep.
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)
project(LunivectConfigEmbedUi LANGUAGES C CXX)

set(LNV_ENABLE_PLATFORM OFF CACHE BOOL "" FORCE)
set(LNV_ENABLE_APP OFF CACHE BOOL "" FORCE)
set(LNV_ENABLE_GPU ON CACHE BOOL "" FORCE)
set(LNV_ENABLE_RENDER2D ON CACHE BOOL "" FORCE)
set(LNV_ENABLE_TEXT ON CACHE BOOL "" FORCE)
set(LNV_ENABLE_ANIMATION ON CACHE BOOL "" FORCE)
set(LNV_ENABLE_UI ON CACHE BOOL "" FORCE)
set(LNV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)

add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../.." "${CMAKE_CURRENT_BINARY_DIR}/lunivect")

add_executable(config_embed_ui main.c)
target_link_libraries(config_embed_ui PRIVATE Lunivect::UI)
if(NOT WIN32)
    target_link_libraries(config_embed_ui PRIVATE m)
endif()
