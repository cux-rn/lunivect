# Third-party libraries built from the unmodified sources in third_party/<dir>/ (MANIFEST.json).
# They use the project's language standards and sanitizers but not its warnings:
# lnv_apply_third_party_defaults().
# SPDX-License-Identifier: MIT

# ---- Vulkan: headers, the volk loader and the Vulkan Memory Allocator (T1-GPU-03) --------------
# Not on Apple platforms: macOS/iOS use the Metal backend (MoltenVK is not used, 14-dependencies).
if(LNV_ENABLE_GPU AND NOT APPLE)
    # Public: lunivect/gpu_vulkan.h includes <vulkan/vulkan_core.h>. Installed under
    # include/lunivect/third_party so that it cannot shadow a system or SDK copy by accident.
    add_library(lnv_vulkan_headers INTERFACE)
    target_include_directories(lnv_vulkan_headers SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vulkan-headers/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/lunivect/third_party>)

    # volk_impl.cpp compiles volk.c as C++ inside namespace volk (no global vk* symbols that could
    # collide with a loader the host links) and provides lnv_volk.h; users call Vulkan through
    # volk's per-instance/per-device tables only.
    # Window-system extensions are defined PUBLIC so that volk and its users agree on the layout of
    # those tables. volk forward-declares the platform types, so no system headers are needed.
    add_library(lnv_volk STATIC volk_impl.cpp)
    target_include_directories(lnv_volk SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/volk>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
    target_compile_definitions(lnv_volk PUBLIC VK_NO_PROTOTYPES)
    if(WIN32)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_WIN32_KHR)
    elseif(ANDROID)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
    elseif(UNIX)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_XLIB_KHR VK_USE_PLATFORM_WAYLAND_KHR)
    endif()
    target_link_libraries(lnv_volk PUBLIC lnv_vulkan_headers ${CMAKE_DL_LIBS})
    lnv_apply_third_party_defaults(lnv_volk)

    add_library(lnv_vma STATIC vma_impl.cpp)
    target_include_directories(lnv_vma SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vma/include>)
    target_compile_definitions(lnv_vma PUBLIC VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
    target_link_libraries(lnv_vma PUBLIC lnv_volk)
    lnv_apply_third_party_defaults(lnv_vma)

    # Lunivect::GPU links these; a static Lunivect::GPU needs them in the export set too.
    install(TARGETS lnv_vulkan_headers lnv_volk lnv_vma EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY vulkan-headers/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lunivect/third_party)
endif()

# ---- SDL3: the desktop platform backend (T1-PLAT-01, ADR-0004) ---------------------------------
# A static library with only what the platform layer uses: video (windows, events, keyboard and
# mouse, text input, clipboard, drag and drop) and file dialogs. Audio is miniaudio's (Audio
# module), SDL_GPU and SDL_Render are not used (Lunivect has its own RHI), and gamepads, haptics,
# sensors and cameras are off until a module needs them. Android and iOS get their own backends
# (11-cross-platform §3), so SDL is not built there.
if(WIN32 OR APPLE OR (UNIX AND NOT ANDROID))
    set(_lnv_sdl_default ON)
else()
    set(_lnv_sdl_default OFF)
endif()
option(LNV_PLATFORM_SDL3 "SDL3 platform backend (desktop)" ${_lnv_sdl_default})
if(LNV_PLATFORM_SDL3)
    if(ANDROID OR IOS)
        message(FATAL_ERROR "LNV_PLATFORM_SDL3 is for desktop platforms; Android and iOS have their own backends.")
    endif()
    foreach(_lnv_opt SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL SDL_INSTALL_DOCS SDL_AUDIO SDL_GPU SDL_RENDER
                     SDL_CAMERA SDL_JOYSTICK SDL_HAPTIC SDL_HIDAPI SDL_SENSOR SDL_OPENGL SDL_OPENGLES)
        set(${_lnv_opt} OFF CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    endforeach()
    set(SDL_STATIC ON CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    if(LNV_BUILD_SHARED)
        set(SDL_STATIC_PIC ON CACHE BOOL "set by Lunivect: linked into liblunivect" FORCE)
    endif()
    # Inside Lunivect's repository `git describe` would describe Lunivect, not SDL.
    set(SDL_REVISION "SDL-3.4.22 (vendored by Lunivect)" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    add_subdirectory(SDL3 EXCLUDE_FROM_ALL)
    # SDL keeps its own language level and warnings (it relies on GNU extensions on Linux); only
    # the sanitizers are shared, so that sanitizer builds instrument it too.
    lnv_apply_sanitizers(SDL3-static)
endif()

# ---- Text stack: FreeType, HarfBuzz, SheenBidi, libunibreak (T2-DEP-01, ADR-0005) ---------------
# Static libraries for the Text module (docs/text/01-text-system.md). Until the module links them
# (T2-TEXT-01) they are built and checked by tests/deps/test_text_deps.c only, and not installed.
if(LNV_ENABLE_TEXT)
    find_package(Threads REQUIRED)

    # FreeType: the modules in lnv_ftmodule.h and the options in lnv_ftoption.h, both applied
    # through FreeType's own hooks (FT_CONFIG_MODULES_H, FT_CONFIG_OPTIONS_H), so the upstream
    # tree stays unmodified. PUBLIC, because FreeType's headers read the options too.
    add_library(lnv_freetype STATIC
        freetype/src/base/ftsystem.c
        freetype/src/base/ftinit.c
        freetype/src/base/ftdebug.c
        freetype/src/base/ftbase.c
        freetype/src/base/ftbbox.c
        freetype/src/base/ftbitmap.c
        freetype/src/base/ftglyph.c
        freetype/src/base/ftmm.c
        freetype/src/base/ftstroke.c
        freetype/src/base/ftsynth.c
        freetype/src/autofit/autofit.c
        freetype/src/cff/cff.c
        freetype/src/psaux/psaux.c
        freetype/src/pshinter/pshinter.c
        freetype/src/psnames/psnames.c
        freetype/src/sfnt/sfnt.c
        freetype/src/smooth/smooth.c
        freetype/src/truetype/truetype.c)
    target_include_directories(lnv_freetype SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/freetype/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
    target_compile_definitions(lnv_freetype
        PUBLIC "FT_CONFIG_OPTIONS_H=<lnv_ftoption.h>" "FT_CONFIG_MODULES_H=<lnv_ftmodule.h>"
        PRIVATE FT2_BUILD_LIBRARY)
    lnv_apply_third_party_defaults(lnv_freetype)
    if(NOT MSVC AND "undefined" IN_LIST LNV_SANITIZE)
        # Upstream FreeType 2.13.3 ftgloadr.c:156/159 computes `NULL + 0` on `base.extra_points`
        # (omitting the FT_OFFSET guard used on lines 149-151), triggering Clang UBSan
        # pointer-overflow under fuzz_font. Keep ASan and all other UBSan checks enabled.
        target_compile_options(lnv_freetype PRIVATE -fno-sanitize=pointer-overflow)
    endif()

    # HarfBuzz: the single-file build harfbuzz.cc, with HarfBuzz's own OpenType font functions (no
    # FreeType, ICU or GLib integration). It needs neither exceptions nor RTTI nor the C++ runtime
    # (HarfBuzz checks this upstream), so C programs can link it without libstdc++.
    # Slimming macros follow ADR-0005 decision 6 (PoC-T1 & PoC-T2): keep VAR, MT, METRICS, LEGACY,
    # DRAW (needed for CFF), COLOR/BITMAP (CBDT/sbix PNG lookup), and GDEF ligature carets (no
    # HB_NO_LAYOUT_UNUSED); disable PAINT (COLRv1 is traversed via FreeType) and AAT on non-Apple.
    add_library(lnv_harfbuzz STATIC harfbuzz/src/harfbuzz.cc)
    target_include_directories(lnv_harfbuzz SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/harfbuzz/src>)
    target_compile_definitions(lnv_harfbuzz PRIVATE
        HB_DISABLE_DEPRECATED
        HB_NO_MATH
        HB_NO_META
        HB_NO_STYLE
        HB_NO_VERTICAL
        HB_NO_PAINT
        HB_NO_BUFFER_SERIALIZE
        HB_NO_BUFFER_MESSAGE
        HB_NO_BUFFER_VERIFY
        HB_NO_OT_FONT_GLYPH_NAMES
        HB_NO_NAME
        HB_NO_OPEN
        HB_NO_MMAP
        HB_NO_GETENV
        HB_NO_SETLOCALE
        HB_NO_ERRNO
        HB_NO_ATEXIT
        HB_NO_FACE_COLLECT_UNICODES
        HB_NO_LAYOUT_FEATURE_PARAMS
        HB_NO_LAYOUT_COLLECT_GLYPHS
        HB_NO_LAYOUT_RARELY_USED
        HB_NO_OT_FETCH)
    if(NOT APPLE)
        target_compile_definitions(lnv_harfbuzz PRIVATE HB_NO_AAT)
    endif()
    if(MSVC)
        target_compile_options(lnv_harfbuzz PRIVATE /bigobj /GR-)
    else()
        target_compile_options(lnv_harfbuzz PRIVATE -fno-exceptions -fno-rtti -fno-threadsafe-statics)
    endif()
    if(NOT WIN32)
        target_compile_definitions(lnv_harfbuzz PRIVATE HAVE_PTHREAD)   # hb-mutex.hh: pthread, not std::mutex
        target_link_libraries(lnv_harfbuzz PUBLIC Threads::Threads)
    endif()
    lnv_apply_third_party_defaults(lnv_harfbuzz)

    # SheenBidi: its single-file build Source/SheenBidi.c (SB_CONFIG_UNITY).
    # Disable SheenBidi's global lock-free scratch stack (SBAllocator.c DetachBuffer/RecycleBuffer),
    # which has a non-atomic `buffer->next` data race under concurrent layout (caught by TSan).
    add_library(lnv_sheenbidi STATIC sheenbidi/Source/SheenBidi.c)
    target_include_directories(lnv_sheenbidi SYSTEM
        PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sheenbidi/Headers>
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sheenbidi/Source)
    target_compile_definitions(lnv_sheenbidi PRIVATE SB_CONFIG_UNITY SB_CONFIG_DISABLE_SCRATCH_MEMORY)
    lnv_apply_third_party_defaults(lnv_sheenbidi)

    # libunibreak: the sources of upstream's library target (src/Makefile.am, libunibreak_la_SOURCES);
    # the other *data.c files are included by these.
    add_library(lnv_unibreak STATIC
        libunibreak/src/unibreakbase.c
        libunibreak/src/unibreakdef.c
        libunibreak/src/linebreak.c
        libunibreak/src/linebreakdata.c
        libunibreak/src/linebreakdef.c
        libunibreak/src/eastasianwidthdef.c
        libunibreak/src/emojidef.c
        libunibreak/src/graphemebreak.c
        libunibreak/src/wordbreak.c)
    target_include_directories(lnv_unibreak SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/libunibreak/src>)
    lnv_apply_third_party_defaults(lnv_unibreak)

    # Lunivect::Text links these; a static Lunivect::Text needs them in the export set too.
    install(TARGETS lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ---- Wuffs: PNG and JPEG decoding (T1-IMG-01, ADR-0011) ------------------------------------------
# Only an include path: src/image/image.c compiles the single-file C release itself, with every
# Wuffs function static. SYSTEM keeps the project's warning flags off the third-party code.
if(LNV_ENABLE_IMAGE)
    add_library(lnv_wuffs INTERFACE)
    target_include_directories(lnv_wuffs SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/wuffs/release/c")
endif()
