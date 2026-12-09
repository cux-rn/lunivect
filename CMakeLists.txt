# Lunivect - Cross-platform Native Graphics & Multimedia Framework
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.25)

project(Lunivect
    VERSION 0.1.0
    DESCRIPTION "Cross-platform native graphics & multimedia framework"
    HOMEPAGE_URL "https://github.com/cux-rn/lunivect"
    LANGUAGES C CXX)

# Objective-C is used only on Apple platforms (ADR-0012: src/gpu/metal/ and Apple Metal tests).
if(APPLE)
    enable_language(OBJC)
endif()

if(PROJECT_IS_TOP_LEVEL)
    set(_lnv_dev ON)
else()
    set(_lnv_dev OFF)
endif()

# The module libraries (Lunivect::Core, Lunivect::GPU) are always static. LNV_BUILD_SHARED also
# builds one shared library with every enabled module, Lunivect::Lunivect (TECH_DEBT TD-006).
option(LNV_BUILD_SHARED "Also build liblunivect, one shared library with every enabled module" OFF)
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
option(LNV_ENABLE_RENDER2D "Render2D module (2D primitives, batching, atlases; needs GPU)" ON)
option(LNV_ENABLE_PLATFORM "Platform module (windows, events; SDL3 and host backends)" ON)
option(LNV_ENABLE_IMAGE "Image module (PNG and JPEG decoding with Wuffs)" ON)
option(LNV_ENABLE_APP "App module (Standalone main loop; needs GPU and Platform)" ON)
# The Text module itself is Phase 2 work (T2-TEXT-01); so far this builds its third-party stack.
option(LNV_ENABLE_TEXT "Text (FreeType, HarfBuzz, SheenBidi, libunibreak; module in progress)" ON)
option(LNV_ENABLE_ANIMATION "Animation module (easing, springs, keyframes, multi-clock driver)" ON)
option(LNV_ENABLE_UI "UI core module (node tree, properties, animation layer, widget registry)" ON)
option(LNV_ENABLE_AUDIO "Audio module (miniaudio, SpeexDSP, Signalsmith Stretch, KISS FFT)" ON)
option(LNV_AUDIO_STRETCH "Enable Signalsmith Stretch time-stretch/pitch-shift in Audio (ADR-0014)" ${LNV_ENABLE_AUDIO})
option(LNV_ENABLE_MEDIA "Media module (dr_libs, Ogg/Opus/Vorbis, platform audio codecs)" ${LNV_ENABLE_AUDIO})
option(LNV_MEDIA_CODEC_OPUS "Enable vendored Ogg Opus decoder in Media (ADR-0014, ADR-0015)" ON)
option(LNV_MEDIA_CODEC_VORBIS "Enable vendored Ogg Vorbis decoder in Media (ADR-0014, ADR-0015)" ON)
option(LNV_MEDIA_PLATFORM "Enable platform native audio decoders in Media (ADR-0015)" ON)
option(LNV_BUILD_EXAMPLES "Build the examples in examples/" ${_lnv_dev})
option(LNV_BUILD_BENCHMARKS "Build the benchmark programs in benchmarks/" ${_lnv_dev})
if(LNV_AUDIO_STRETCH AND NOT LNV_ENABLE_AUDIO)
    message(FATAL_ERROR "LNV_AUDIO_STRETCH=ON requires LNV_ENABLE_AUDIO=ON.")
endif()
if(LNV_ENABLE_MEDIA AND NOT LNV_ENABLE_AUDIO)
    message(FATAL_ERROR "LNV_ENABLE_MEDIA=ON requires LNV_ENABLE_AUDIO=ON (tools/checks/modules.json).")
endif()
if(LNV_ENABLE_RENDER2D AND NOT LNV_ENABLE_GPU)
    message(STATUS "Lunivect: Render2D is off because it needs GPU")
    set(LNV_ENABLE_RENDER2D OFF)
endif()
if(LNV_ENABLE_UI AND NOT (LNV_ENABLE_RENDER2D AND LNV_ENABLE_TEXT AND LNV_ENABLE_ANIMATION))
    message(STATUS "Lunivect: UI is off because it needs Render2D, Text, and Animation")
    set(LNV_ENABLE_UI OFF)
endif()
if(LNV_ENABLE_APP AND NOT (LNV_ENABLE_UI AND LNV_ENABLE_PLATFORM))
    message(STATUS "Lunivect: App is off because it needs both UI and Platform")
    set(LNV_ENABLE_APP OFF)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(LunivectCompilerOptions)
include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

if(ANDROID)
    include(LunivectAndroid)
endif()
if(LNV_BUILD_SHARED)
    # The static third-party and module code is linked into the shared library.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

add_subdirectory(third_party)
add_subdirectory(src/core)
add_subdirectory(src/layout/syntax)
if(LNV_ENABLE_GPU)
    add_subdirectory(src/gpu)
endif()
if(LNV_ENABLE_IMAGE)
    add_subdirectory(src/image)
endif()
if(LNV_ENABLE_TEXT)
    add_subdirectory(src/text)
endif()
if(LNV_ENABLE_RENDER2D)
    add_subdirectory(src/render2d)
endif()
if(LNV_ENABLE_PLATFORM)
    add_subdirectory(src/platform)
endif()
if(LNV_ENABLE_ANIMATION)
    add_subdirectory(src/animation)
endif()
if(LNV_ENABLE_AUDIO)
    add_subdirectory(src/audio)
endif()
if(LNV_ENABLE_UI)
    add_subdirectory(src/ui)
endif()
if(LNV_ENABLE_APP)
    add_subdirectory(src/app)
endif()

# ---- One shared library with every enabled module (LNV_BUILD_SHARED) --------------------
# Built from the same sources as the module libraries, with LNV_API exporting the public API and
# everything else hidden. A single library needs only the one export macro LNV_API (TD-006).
if(LNV_BUILD_SHARED)
    add_library(lunivect SHARED ${LNV_CORE_SOURCES} ${LNV_GPU_SOURCES} ${LNV_RENDER2D_SOURCES}
                                ${LNV_PLATFORM_SOURCES} ${LNV_IMAGE_SOURCES} ${LNV_APP_SOURCES}
                                ${LNV_TEXT_SOURCES} ${LNV_ANIMATION_SOURCES} ${LNV_AUDIO_SOURCES}
                                ${LNV_UI_SOURCES})
    add_library(Lunivect::Lunivect ALIAS lunivect)
    set_target_properties(lunivect PROPERTIES EXPORT_NAME Lunivect OUTPUT_NAME lunivect)
    target_compile_definitions(lunivect PUBLIC LNV_SHARED PRIVATE LNV_BUILDING_LIBRARY)
    if(NOT WIN32 AND NOT APPLE)
        # Static archives linked in (volk, VMA, and the C++ runtime on Android, c++_static) keep
        # their default visibility; without this the library would export all of libc++.
        target_link_options(lunivect PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
    lnv_core_setup(lunivect)
    if(LNV_ENABLE_GPU)
        lnv_gpu_setup(lunivect)
    endif()
    if(LNV_ENABLE_RENDER2D)
        lnv_render2d_setup(lunivect)
    endif()
    if(LNV_ENABLE_PLATFORM)
        lnv_platform_setup(lunivect SDL3::SDL3-static)
    endif()
    if(LNV_ENABLE_IMAGE)
        lnv_image_setup(lunivect)
    endif()
    if(LNV_ENABLE_APP)
        lnv_app_setup(lunivect)
    endif()
    if(LNV_ENABLE_TEXT)
        lnv_text_setup(lunivect)
    endif()
    if(LNV_ENABLE_ANIMATION)
        lnv_animation_setup(lunivect)
    endif()
    if(LNV_ENABLE_AUDIO)
        lnv_audio_setup(lunivect)
    endif()
    if(LNV_ENABLE_UI)
        lnv_ui_setup(lunivect)
    endif()
    lnv_apply_defaults(lunivect)
    install(TARGETS lunivect EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(LNV_BUILD_TESTS)
    enable_testing()
endif()
option(LNV_BUILD_APPS "Build Lunivect reference apps in apps/" ON)
if(LNV_BUILD_APPS)
    add_subdirectory(apps)
endif()
if(LNV_BUILD_TESTS)
    add_subdirectory(tests)
endif()
if(LNV_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
if(LNV_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
option(LNV_BUILD_POC "Build experimental PoC programs in poc/" OFF)
if(LNV_BUILD_POC)
    add_subdirectory(poc/3-platform)
    add_subdirectory(poc/t1-text)
    add_subdirectory(poc/t2-emoji)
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
