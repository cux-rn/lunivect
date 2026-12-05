# PoC-7 native library: Lunivect Core + GPU (Vulkan) + GameActivity 4.4.2 (prefab, game-activity_static).
# Experimental code only; never referenced or copied by src/ (AGENTS.md §2.8).
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(lunivect_poc7 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(LNV_POC7_ASAN "Build PoC-7 native code with AddressSanitizer" OFF)

# Reuse Lunivect::Core and Lunivect::GPU (Vulkan) from the repository root (one-way: poc/ -> src/).
get_filename_component(LNV_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../.." ABSOLUTE)
set(LNV_ENABLE_GPU ON CACHE BOOL "" FORCE)
set(LNV_ENABLE_PLATFORM OFF CACHE BOOL "" FORCE)
set(LNV_ENABLE_IMAGE OFF CACHE BOOL "" FORCE)
set(LNV_ENABLE_APP OFF CACHE BOOL "" FORCE)
set(LNV_ENABLE_TEXT OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LNV_BUILD_POC OFF CACHE BOOL "" FORCE)
set(LNV_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

add_subdirectory("${LNV_REPO_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lunivect")

find_package(game-activity REQUIRED CONFIG)

add_library(poc7_android SHARED main.cpp)
target_link_libraries(poc7_android PRIVATE
    Lunivect::GPU
    game-activity::game-activity_static
    android
    log)

target_compile_options(poc7_android PRIVATE -Wall -Wextra)
if(LNV_POC7_ASAN)
    target_compile_options(poc7_android PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(poc7_android PRIVATE -fsanitize=address)
endif()

# Keep GameActivity's JNI entry point from being garbage-collected out of libgame-activity_static.a.
target_link_options(poc7_android PRIVATE
    -Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode)
