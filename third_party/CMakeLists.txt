# Third-party libraries built from the unmodified sources in third_party/<dir>/ (MANIFEST.json).
# They use the project's language standards and sanitizers but not its warnings:
# lnv_apply_third_party_defaults().
# Private static dependency archives are installed under ${CMAKE_INSTALL_LIBDIR}/lunivect-deps
# (ADR-0018 §3.2) so out-of-tree static consumers resolve all transitive dependencies cleanly.
# SPDX-License-Identifier: MIT

set(_lnv_deps_libdir "${CMAKE_INSTALL_LIBDIR}/lunivect-deps")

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
        ARCHIVE DESTINATION ${_lnv_deps_libdir}
        LIBRARY DESTINATION ${_lnv_deps_libdir}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY vulkan-headers/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lunivect/third_party)
endif()

# ---- SDL3: the desktop platform backend (T1-PLAT-01, ADR-0004) ---------------------------------
# A static library with only what the platform layer uses: video (windows, events, keyboard and
# mouse, text input, clipboard, drag and drop) and file dialogs. Audio is miniaudio's (Audio
# module), SDL_GPU and SDL_Render are not used (Lunivect has its own RHI), and gamepads, haptics,
# sensors and cameras are off until a module needs them. Android and iOS get their own backends
# (11-cross-platform §3), so SDL is not built there.
if(WIN32 OR (APPLE AND NOT IOS) OR (UNIX AND NOT APPLE AND NOT ANDROID))
    set(_lnv_sdl_default ON)
else()
    set(_lnv_sdl_default OFF)
endif()
option(LNV_PLATFORM_SDL3 "SDL3 platform backend (desktop)" ${_lnv_sdl_default})
if(LNV_ENABLE_PLATFORM AND LNV_PLATFORM_SDL3)
    if(ANDROID OR IOS)
        message(FATAL_ERROR "LNV_PLATFORM_SDL3 is for desktop platforms; Android and iOS have their own backends.")
    endif()
    # T5-PERF-03: disable unused SDL3 subsystems (Lunivect loads Vulkan via volk directly, never
    # calls SDL_GetPowerInfo, never uses SDL audio/GPU/render/camera/joystick/haptic/sensor/offscreen).
    # Keep SDL_DUMMYVIDEO (headless tests), SDL_DIALOG, SDL_TRAY, SDL_VIDEO (IME/OSK/DnD), and
    # SDL_X11_XSCRNSAVER (screensaver inhibitor) enabled.
    foreach(_lnv_opt SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL_DOCS SDL_INSTALL_CPACK
                     SDL_AUDIO SDL_GPU SDL_RENDER SDL_CAMERA SDL_JOYSTICK SDL_HAPTIC SDL_HIDAPI SDL_SENSOR
                     SDL_OPENGL SDL_OPENGLES SDL_VULKAN SDL_POWER SDL_XINPUT SDL_OFFSCREEN
                     SDL_PIPEWIRE SDL_LIBURING SDL_KMSDRM SDL_FRIBIDI SDL_LIBTHAI)
        set(${_lnv_opt} OFF CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    endforeach()
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        set(SDL_ASSERTIONS "disabled" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    else()
        set(SDL_ASSERTIONS "auto" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    endif()
    # T5-PERF-03: disable SDL3's dynamic API jump table by default for static linking (saves
    # ~506 KB on Win x64 Release over subsystem trimming alone). Keep ON for distributors that
    # need to override SDL at runtime via the SDL3_DYNAMIC_API environment variable.
    option(LNV_SDL3_DYNAMIC_API "Enable SDL3 dynamic API override (SDL3_DYNAMIC_API env var)" OFF)
    set(SDL_STATIC ON CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    # ADR-0018 §3.2 (KI-024): install SDL3-static into Lunivect's private dependency sub-prefix so
    # out-of-tree static consumers of Lunivect::Platform resolve SDL3 3.4.22 without modifying
    # third_party/SDL3/ or polluting the SDK's top-level include/ and lib/ directories.
    set(_lnv_sdl_prefix "${_lnv_deps_libdir}/sdl3")
    set(SDL_INSTALL ON CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    set(SDL_INSTALL_CMAKEDIR_ROOT "${_lnv_sdl_prefix}/cmake" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    if(LNV_BUILD_SHARED)
        set(SDL_STATIC_PIC ON CACHE BOOL "set by Lunivect: linked into liblunivect" FORCE)
    endif()
    # Inside Lunivect's repository `git describe` would describe Lunivect, not SDL.
    set(SDL_REVISION "SDL-3.4.22 (vendored by Lunivect)" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    block(SCOPE_FOR VARIABLES)
        set(CMAKE_INSTALL_LIBDIR "${_lnv_sdl_prefix}/lib")
        set(CMAKE_INSTALL_INCLUDEDIR "${_lnv_sdl_prefix}/include")
        set(CMAKE_INSTALL_DATAROOTDIR "${_lnv_sdl_prefix}/share")
        add_subdirectory(SDL3)
    endblock()
    # SDL keeps its own language level and warnings (it relies on GNU extensions on Linux); only
    # the sanitizers are shared, so that sanitizer builds instrument it too.
    lnv_apply_sanitizers(SDL3-static)
    if(NOT LNV_SDL3_DYNAMIC_API)
        # Borrow __RESHARPER__ because SDL_dynapi.h:38 errors if SDL_DYNAMIC_API is passed on the
        # command line, whereas SDL_dynapi.h:60 sets SDL_DYNAMIC_API 0 when __RESHARPER__ is
        # defined (sole occurrence in third_party/SDL3/src/). Trade-off (SDL_dynapi.h:26-36):
        # users cannot override SDL in the field via SDL3_DYNAMIC_API, and static consumers must
        # relink to pick up future SDL updates. Zero upstream files are modified.
        target_compile_definitions(SDL3-static PRIVATE __RESHARPER__)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_custom_target(lnv_check_sdl_no_dynapi ALL
            DEPENDS SDL3-static
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/checks/check_sdl_no_dynapi.py"
                "$<TARGET_FILE:SDL3-static>"
            COMMENT "Verifying SDL3-static omits SDL3_DYNAMIC_API (LNV_SDL3_DYNAMIC_API=OFF)"
            VERBATIM)
    endif()
endif()

# ---- AGDK GameActivity + GameTextInput: Android platform backend (RFC-0025 §1.1 & §10.1) -------
# Built unmodified from third_party/agdk/ (Apache-2.0) with NDK r30 + c++_static and hidden
# visibility inside liblunivect.so. Does NOT compile android_native_app_glue.c: backend_android.c
# installs GameActivityCallbacks directly for exact synchronous surface/background handshakes.
if(ANDROID)
    set(_lnv_and_default ON)
else()
    set(_lnv_and_default OFF)
endif()
option(LNV_PLATFORM_ANDROID "Android GameActivity platform backend" ${_lnv_and_default})
if(LNV_ENABLE_PLATFORM AND LNV_PLATFORM_ANDROID)
    if(NOT ANDROID)
        message(FATAL_ERROR "LNV_PLATFORM_ANDROID is only supported when building for Android.")
    endif()
    add_library(lnv_agdk STATIC
        agdk/src/common/system_utils.cpp
        agdk/game-activity/prefab-src/modules/game-activity/src/game-activity/GameActivity.cpp
        agdk/game-activity/prefab-src/modules/game-activity/src/game-activity/GameActivityEvents.cpp
        agdk/game-text-input/prefab-src/modules/game-text-input/src/game-text-input/gametextinput.cpp)
    target_include_directories(lnv_agdk SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/agdk/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/agdk/game-activity/prefab-src/modules/game-activity/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/agdk/game-text-input/prefab-src/modules/game-text-input/include>)
    target_include_directories(lnv_agdk PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/agdk/src/common
        ${CMAKE_CURRENT_SOURCE_DIR}/agdk/game-activity/prefab-src/modules/game-activity/src/game-activity)
    target_link_libraries(lnv_agdk PUBLIC android log)
    lnv_apply_third_party_defaults(lnv_agdk)
    set_target_properties(lnv_agdk PROPERTIES POSITION_INDEPENDENT_CODE ON)
    install(TARGETS lnv_agdk EXPORT LunivectTargets
        ARCHIVE DESTINATION ${_lnv_deps_libdir})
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
        ARCHIVE DESTINATION ${_lnv_deps_libdir}
        LIBRARY DESTINATION ${_lnv_deps_libdir}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ---- Wuffs: PNG and JPEG decoding (T1-IMG-01, ADR-0011) ------------------------------------------
# Only an include path: src/image/image.c compiles the single-file C release itself, with every
# Wuffs function static. SYSTEM keeps the project's warning flags off the third-party code.
if(LNV_ENABLE_IMAGE)
    add_library(lnv_wuffs INTERFACE)
    target_include_directories(lnv_wuffs SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/wuffs/release/c")
endif()

# ---- Audio third-party stack: miniaudio, SpeexDSP, KISS FFT, Signalsmith Stretch (T3-DEP-01) ---
# All Audio dependencies are gated by LNV_ENABLE_AUDIO so disabling Audio builds and links none.
if(LNV_ENABLE_AUDIO)
    # miniaudio 0.11.26 (ADR-0013): low-level device layer only (MA_NO_DECODING), compiled inside
    # one internal src/audio/ TU with MA_API static (zero exported ma_* symbols).
    add_library(lnv_miniaudio INTERFACE)
    target_include_directories(lnv_miniaudio SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/miniaudio>)

    # SpeexDSP 1.2.1 resampler (ADR-0016): exact 7-file subset compiled inside one internal
    # src/audio/ TU with hidden-visibility prefixed symbols and os_support.h OVERRIDE_SPEEX_* hooks.
    # Generate portable speexdsp_types.h via <stdint.h> so upstream files stay unmodified.
    set(_lnv_spx_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/speexdsp-gen")
    file(MAKE_DIRECTORY "${_lnv_spx_gen_dir}/speex")
    file(WRITE "${_lnv_spx_gen_dir}/speex/speexdsp_types.h"
        "#ifndef LNV_SPEEXDSP_TYPES_H\n"
        "#define LNV_SPEEXDSP_TYPES_H\n"
        "#include <stdint.h>\n"
        "typedef int16_t spx_int16_t;\n"
        "typedef uint16_t spx_uint16_t;\n"
        "typedef int32_t spx_int32_t;\n"
        "typedef uint32_t spx_uint32_t;\n"
        "#endif\n")
    add_library(lnv_speexdsp INTERFACE)
    target_include_directories(lnv_speexdsp SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/speexdsp/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/speexdsp/libspeexdsp>
        $<BUILD_INTERFACE:${_lnv_spx_gen_dir}>
        $<BUILD_INTERFACE:${_lnv_spx_gen_dir}/speex>)

    # KISS FFT 131.2.0 (ADR-0014): minimal 1D complex/real C sources compiled inside src/audio/
    # with custom KISS_FFT_MALLOC/FREE macros routed through LnvAllocator (zero exported symbols).
    add_library(lnv_kissfft INTERFACE)
    target_include_directories(lnv_kissfft SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/kissfft>)

    # Signalsmith Stretch 1.4.0 + signalsmith-linear 0.6.4 (ADR-0014): header-only C++11/17
    # time-stretch/pitch-shift wrapped in a single internal C++17 TU in src/audio/.
    if(LNV_AUDIO_STRETCH)
        add_library(lnv_signalsmith_stretch INTERFACE)
        target_include_directories(lnv_signalsmith_stretch SYSTEM INTERFACE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/signalsmith-stretch>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
    endif()
endif()

# ---- Media third-party stack: dr_libs, libogg, libopus, libvorbis (T3-DEP-01) ------------------
# Strictly gated by LNV_ENABLE_MEDIA so disabling Media compiles and links zero codec objects.
if(LNV_ENABLE_MEDIA)
    # dr_libs (ADR-0013, ADR-0015): Layer 1 WAV/RF64, FLAC, MP3 single-header decoders compiled
    # inside src/media/ internal TUs with DR*_API static (zero exported dr* symbols).
    add_library(lnv_dr_libs INTERFACE)
    target_include_directories(lnv_dr_libs SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/dr_libs>)

    if(LNV_MEDIA_CODEC_OPUS OR LNV_MEDIA_CODEC_VORBIS)
        # libogg 1.3.6 (ADR-0014, ADR-0015): generate portable <ogg/config_types.h> via <stdint.h>
        # so Linux/Android/macOS/Windows share identical fixed-width types with unmodified upstream.
        set(_lnv_ogg_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/ogg-gen")
        file(MAKE_DIRECTORY "${_lnv_ogg_gen_dir}/ogg")
        file(WRITE "${_lnv_ogg_gen_dir}/ogg/config_types.h"
            "#ifndef LNV_OGG_CONFIG_TYPES_H\n"
            "#define LNV_OGG_CONFIG_TYPES_H\n"
            "#include <stdint.h>\n"
            "typedef int16_t ogg_int16_t;\n"
            "typedef uint16_t ogg_uint16_t;\n"
            "typedef int32_t ogg_int32_t;\n"
            "typedef uint32_t ogg_uint32_t;\n"
            "typedef int64_t ogg_int64_t;\n"
            "typedef uint64_t ogg_uint64_t;\n"
            "#endif\n")

        add_library(lnv_ogg STATIC
            ogg/src/bitwise.c
            ogg/src/framing.c)
        target_include_directories(lnv_ogg SYSTEM PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/ogg/include>
            $<BUILD_INTERFACE:${_lnv_ogg_gen_dir}>)
        lnv_apply_third_party_defaults(lnv_ogg)
        if(NOT MSVC AND "undefined" IN_LIST LNV_SANITIZE)
            # Upstream libogg 1.3.6 framing.c:649 computes `oy->data + oy->returned` (`NULL + 0`)
            # before the first buffer fill (called by vorbisfile.c), triggering Clang UBSan
            # pointer-overflow. Keep ASan and all other UBSan checks enabled.
            target_compile_options(lnv_ogg PRIVATE -fno-sanitize=pointer-overflow)
        endif()
        install(TARGETS lnv_ogg EXPORT LunivectTargets
            ARCHIVE DESTINATION ${_lnv_deps_libdir}
            LIBRARY DESTINATION ${_lnv_deps_libdir}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()

    if(LNV_MEDIA_CODEC_OPUS)
        # libopus 1.6.1 (ADR-0014, ADR-0015, PR #113 follow-up #1): DECODER-ONLY sources in lnv_opus
        # so production binaries never compile/link Opus encoder code (opus_encode*, silk_Encode*, etc.).
        # Encoder sources are split into test-only target lnv_opus_test_enc when LNV_BUILD_TESTS is ON.
        add_library(lnv_opus STATIC
            opus/src/opus.c
            opus/src/opus_decoder.c
            opus/src/extensions.c
            opus/src/opus_multistream.c
            opus/src/opus_multistream_decoder.c
            opus/src/repacketizer.c
            opus/src/opus_projection_decoder.c
            opus/src/mapping_matrix.c
            opus/celt/bands.c
            opus/celt/celt.c
            opus/celt/celt_decoder.c
            opus/celt/cwrs.c
            opus/celt/entcode.c
            opus/celt/entdec.c
            opus/celt/entenc.c
            opus/celt/kiss_fft.c
            opus/celt/laplace.c
            opus/celt/mathops.c
            opus/celt/mdct.c
            opus/celt/modes.c
            opus/celt/pitch.c
            opus/celt/celt_lpc.c
            opus/celt/quant_bands.c
            opus/celt/rate.c
            opus/celt/vq.c
            opus/silk/CNG.c
            opus/silk/code_signs.c
            opus/silk/init_decoder.c
            opus/silk/decode_core.c
            opus/silk/decode_frame.c
            opus/silk/decode_parameters.c
            opus/silk/decode_indices.c
            opus/silk/decode_pulses.c
            opus/silk/decoder_set_fs.c
            opus/silk/dec_API.c
            opus/silk/gain_quant.c
            opus/silk/interpolate.c
            opus/silk/LP_variable_cutoff.c
            opus/silk/NLSF_decode.c
            opus/silk/PLC.c
            opus/silk/shell_coder.c
            opus/silk/tables_gain.c
            opus/silk/tables_LTP.c
            opus/silk/tables_NLSF_CB_NB_MB.c
            opus/silk/tables_NLSF_CB_WB.c
            opus/silk/tables_other.c
            opus/silk/tables_pitch_lag.c
            opus/silk/tables_pulses_per_block.c
            opus/silk/NLSF_unpack.c
            opus/silk/stereo_MS_to_LR.c
            opus/silk/A2NLSF.c
            opus/silk/biquad_alt.c
            opus/silk/bwexpander_32.c
            opus/silk/bwexpander.c
            opus/silk/debug.c
            opus/silk/decode_pitch.c
            opus/silk/inner_prod_aligned.c
            opus/silk/lin2log.c
            opus/silk/log2lin.c
            opus/silk/LPC_analysis_filter.c
            opus/silk/LPC_inv_pred_gain.c
            opus/silk/table_LSF_cos.c
            opus/silk/NLSF2A.c
            opus/silk/NLSF_stabilize.c
            opus/silk/pitch_est_tables.c
            opus/silk/resampler.c
            opus/silk/resampler_down2_3.c
            opus/silk/resampler_down2.c
            opus/silk/resampler_private_AR2.c
            opus/silk/resampler_private_down_FIR.c
            opus/silk/resampler_private_IIR_FIR.c
            opus/silk/resampler_private_up2_HQ.c
            opus/silk/resampler_rom.c
            opus/silk/sigm_Q15.c
            opus/silk/sort.c
            opus/silk/sum_sqr_shift.c
            opus/silk/stereo_decode_pred.c
            opus/silk/LPC_fit.c)
        target_include_directories(lnv_opus SYSTEM
            PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/opus/include>
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/opus/celt
                ${CMAKE_CURRENT_SOURCE_DIR}/opus/silk
                ${CMAKE_CURRENT_SOURCE_DIR}/opus/silk/float
                ${CMAKE_CURRENT_SOURCE_DIR}/opus/src)
        target_compile_definitions(lnv_opus
            PUBLIC OPUS_EXPORT=
            PRIVATE
                OPUS_BUILD
                USE_ALLOCA
                ENABLE_HARDENING
                DISABLE_DEBUG_FLOAT
                HAVE_LRINTF
                HAVE_LRINT
                "PACKAGE_VERSION=\"1.6.1\"")
        if(NOT WIN32)
            target_compile_definitions(lnv_opus PRIVATE HAVE_ALLOCA_H)
            target_link_libraries(lnv_opus PRIVATE m)
        endif()
        lnv_apply_third_party_defaults(lnv_opus)
        install(TARGETS lnv_opus EXPORT LunivectTargets
            ARCHIVE DESTINATION ${_lnv_deps_libdir}
            LIBRARY DESTINATION ${_lnv_deps_libdir}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

        if(LNV_BUILD_TESTS)
            # Test-only Opus encoder sources for synthesizing Ogg Opus test streams in deps.media / media.*.
            add_library(lnv_opus_test_enc STATIC
                opus/src/opus_encoder.c
                opus/src/opus_multistream_encoder.c
                opus/src/opus_projection_encoder.c
                opus/src/analysis.c
                opus/src/mlp.c
                opus/src/mlp_data.c
                opus/celt/celt_encoder.c
                opus/silk/enc_API.c
                opus/silk/encode_indices.c
                opus/silk/encode_pulses.c
                opus/silk/NSQ.c
                opus/silk/NSQ_del_dec.c
                opus/silk/VAD.c
                opus/silk/control_audio_bandwidth.c
                opus/silk/quant_LTP_gains.c
                opus/silk/VQ_WMat_EC.c
                opus/silk/HP_variable_cutoff.c
                opus/silk/NLSF_encode.c
                opus/silk/NLSF_VQ.c
                opus/silk/NLSF_del_dec_quant.c
                opus/silk/process_NLSFs.c
                opus/silk/stereo_LR_to_MS.c
                opus/silk/check_control_input.c
                opus/silk/control_SNR.c
                opus/silk/init_encoder.c
                opus/silk/control_codec.c
                opus/silk/ana_filt_bank_1.c
                opus/silk/NLSF_VQ_weights_laroia.c
                opus/silk/stereo_encode_pred.c
                opus/silk/stereo_find_predictor.c
                opus/silk/stereo_quant_pred.c
                opus/silk/float/apply_sine_window_FLP.c
                opus/silk/float/corrMatrix_FLP.c
                opus/silk/float/encode_frame_FLP.c
                opus/silk/float/find_LPC_FLP.c
                opus/silk/float/find_LTP_FLP.c
                opus/silk/float/find_pitch_lags_FLP.c
                opus/silk/float/find_pred_coefs_FLP.c
                opus/silk/float/LPC_analysis_filter_FLP.c
                opus/silk/float/LTP_analysis_filter_FLP.c
                opus/silk/float/LTP_scale_ctrl_FLP.c
                opus/silk/float/noise_shape_analysis_FLP.c
                opus/silk/float/process_gains_FLP.c
                opus/silk/float/regularize_correlations_FLP.c
                opus/silk/float/residual_energy_FLP.c
                opus/silk/float/warped_autocorrelation_FLP.c
                opus/silk/float/wrappers_FLP.c
                opus/silk/float/autocorrelation_FLP.c
                opus/silk/float/burg_modified_FLP.c
                opus/silk/float/bwexpander_FLP.c
                opus/silk/float/energy_FLP.c
                opus/silk/float/inner_product_FLP.c
                opus/silk/float/k2a_FLP.c
                opus/silk/float/LPC_inv_pred_gain_FLP.c
                opus/silk/float/pitch_analysis_core_FLP.c
                opus/silk/float/scale_copy_vector_FLP.c
                opus/silk/float/scale_vector_FLP.c
                opus/silk/float/schur_FLP.c
                opus/silk/float/sort_FLP.c)
            target_include_directories(lnv_opus_test_enc SYSTEM
                PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/opus/celt
                    ${CMAKE_CURRENT_SOURCE_DIR}/opus/silk
                    ${CMAKE_CURRENT_SOURCE_DIR}/opus/silk/float
                    ${CMAKE_CURRENT_SOURCE_DIR}/opus/src)
            target_compile_definitions(lnv_opus_test_enc
                PRIVATE
                    OPUS_BUILD
                    USE_ALLOCA
                    ENABLE_HARDENING
                    DISABLE_DEBUG_FLOAT
                    HAVE_LRINTF
                    HAVE_LRINT
                    "PACKAGE_VERSION=\"1.6.1\"")
            if(NOT WIN32)
                target_compile_definitions(lnv_opus_test_enc PRIVATE HAVE_ALLOCA_H)
            endif()
            target_link_libraries(lnv_opus_test_enc PUBLIC lnv_opus)
            lnv_apply_third_party_defaults(lnv_opus_test_enc)
        endif()
    endif()

    if(LNV_MEDIA_CODEC_VORBIS)
        # libvorbis + libvorbisfile decoder sources (ADR-0014, ADR-0015; commit 1b75110b5a UAF fix).
        # vorbisenc.c is omitted because Phase 3 Media is decode-only.
        add_library(lnv_vorbis STATIC
            vorbis/lib/mdct.c
            vorbis/lib/smallft.c
            vorbis/lib/block.c
            vorbis/lib/envelope.c
            vorbis/lib/window.c
            vorbis/lib/lsp.c
            vorbis/lib/lpc.c
            vorbis/lib/analysis.c
            vorbis/lib/synthesis.c
            vorbis/lib/psy.c
            vorbis/lib/info.c
            vorbis/lib/floor1.c
            vorbis/lib/floor0.c
            vorbis/lib/res0.c
            vorbis/lib/mapping0.c
            vorbis/lib/registry.c
            vorbis/lib/codebook.c
            vorbis/lib/sharedbook.c
            vorbis/lib/lookup.c
            vorbis/lib/bitrate.c
            vorbis/lib/vorbisfile.c)
        target_include_directories(lnv_vorbis SYSTEM
            PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vorbis/include>
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/vorbis/lib)
        target_link_libraries(lnv_vorbis PUBLIC lnv_ogg)
        if(NOT WIN32)
            target_link_libraries(lnv_vorbis PRIVATE m)
        endif()
        lnv_apply_third_party_defaults(lnv_vorbis)
        install(TARGETS lnv_vorbis EXPORT LunivectTargets
            ARCHIVE DESTINATION ${_lnv_deps_libdir}
            LIBRARY DESTINATION ${_lnv_deps_libdir}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()

    if(LNV_MEDIA_CODEC_AV1)
        # VideoLAN dav1d 1.5.5 AV1 software decoder (ADR-0008): pure C (HAVE_ASM=0), 8+10-bit,
        # DAV1D_API empty for hidden visibility; all generated headers live in binary dir so
        # third_party/dav1d/ stays 100% unmodified upstream.
        include(CheckIncludeFile)
        include(CheckSymbolExists)
        include(CheckCSourceCompiles)

        set(_lnv_d1d_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/dav1d-gen")
        file(MAKE_DIRECTORY "${_lnv_d1d_gen_dir}")

        check_include_file("stdatomic.h" LNV_DAV1D_HAVE_STDATOMIC_H)
        check_include_file("unistd.h" LNV_DAV1D_HAVE_UNISTD_H)
        check_include_file("sys/types.h" LNV_DAV1D_HAVE_SYS_TYPES_H)
        check_include_file("io.h" LNV_DAV1D_HAVE_IO_H)
        check_include_file("pthread_np.h" LNV_DAV1D_HAVE_PTHREAD_NP_H)

        set(LNV_DAV1D_HAVE_POSIX_MEMALIGN 0)
        set(LNV_DAV1D_HAVE_MEMALIGN 0)
        set(LNV_DAV1D_HAVE_ALIGNED_ALLOC 0)
        set(LNV_DAV1D_HAVE_CLOCK_GETTIME 0)
        set(LNV_DAV1D_HAVE_PTHREAD_GETAFFINITY_NP 0)
        set(LNV_DAV1D_HAVE_PTHREAD_SETAFFINITY_NP 0)
        set(LNV_DAV1D_HAVE_PTHREAD_SETNAME_NP 0)
        set(LNV_DAV1D_HAVE_PTHREAD_SET_NAME_NP 0)
        if(NOT WIN32)
            set(CMAKE_REQUIRED_DEFINITIONS "-D_GNU_SOURCE")
            check_symbol_exists(posix_memalign "stdlib.h" LNV_DAV1D_HAVE_POSIX_MEMALIGN)
            check_symbol_exists(memalign "malloc.h" LNV_DAV1D_HAVE_MEMALIGN)
            check_symbol_exists(aligned_alloc "stdlib.h" LNV_DAV1D_HAVE_ALIGNED_ALLOC)
            check_symbol_exists(clock_gettime "time.h" LNV_DAV1D_HAVE_CLOCK_GETTIME)
            if(NOT ANDROID)
                set(_lnv_d1d_saved_libs ${CMAKE_REQUIRED_LIBRARIES})
                find_package(Threads REQUIRED)
                list(APPEND CMAKE_REQUIRED_LIBRARIES Threads::Threads)
                check_symbol_exists(pthread_getaffinity_np "pthread.h" LNV_DAV1D_HAVE_PTHREAD_GETAFFINITY_NP)
                check_symbol_exists(pthread_setaffinity_np "pthread.h" LNV_DAV1D_HAVE_PTHREAD_SETAFFINITY_NP)
                check_symbol_exists(pthread_setname_np "pthread.h" LNV_DAV1D_HAVE_PTHREAD_SETNAME_NP)
                if(LNV_DAV1D_HAVE_PTHREAD_NP_H)
                    check_symbol_exists(pthread_set_name_np "pthread.h;pthread_np.h" LNV_DAV1D_HAVE_PTHREAD_SET_NAME_NP)
                endif()
                set(CMAKE_REQUIRED_LIBRARIES ${_lnv_d1d_saved_libs})
            endif()
            unset(CMAKE_REQUIRED_DEFINITIONS)
        endif()

        check_c_source_compiles("int main(void) { int x = _Generic(0, default: 0); return x; }"
                                LNV_DAV1D_HAVE_C11_GENERIC)

        foreach(_v IN ITEMS
                LNV_DAV1D_HAVE_UNISTD_H LNV_DAV1D_HAVE_SYS_TYPES_H LNV_DAV1D_HAVE_IO_H
                LNV_DAV1D_HAVE_PTHREAD_NP_H LNV_DAV1D_HAVE_POSIX_MEMALIGN LNV_DAV1D_HAVE_MEMALIGN
                LNV_DAV1D_HAVE_ALIGNED_ALLOC LNV_DAV1D_HAVE_CLOCK_GETTIME
                LNV_DAV1D_HAVE_PTHREAD_GETAFFINITY_NP LNV_DAV1D_HAVE_PTHREAD_SETAFFINITY_NP
                LNV_DAV1D_HAVE_PTHREAD_SETNAME_NP LNV_DAV1D_HAVE_PTHREAD_SET_NAME_NP
                LNV_DAV1D_HAVE_C11_GENERIC)
            if(${_v})
                set(${_v} 1)
            else()
                set(${_v} 0)
            endif()
        endforeach()

        set(_lnv_d1d_cfg "#ifndef LNV_DAV1D_CONFIG_H\n#define LNV_DAV1D_CONFIG_H\n")
        string(APPEND _lnv_d1d_cfg "#define CONFIG_8BPC 1\n")
        string(APPEND _lnv_d1d_cfg "#define CONFIG_16BPC 1\n")
        string(APPEND _lnv_d1d_cfg "#define CONFIG_LOG 0\n")
        string(APPEND _lnv_d1d_cfg "#define CONFIG_ASM_DEBUG 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_ASM 0\n")
        string(APPEND _lnv_d1d_cfg "#define TRIM_DSP_FUNCTIONS 0\n")
        string(APPEND _lnv_d1d_cfg "#define ENDIANNESS_BIG 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_AARCH64 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_ARM 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_X86 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_X86_64 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_X86_32 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_PPC64LE 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_RISCV 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_RV32 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_RV64 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_LOONGARCH 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_LOONGARCH32 0\n")
        string(APPEND _lnv_d1d_cfg "#define ARCH_LOONGARCH64 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_DLSYM 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_GETAUXVAL 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_ELF_AUX_INFO 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_SIGACTION 0\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_UNISTD_H ${LNV_DAV1D_HAVE_UNISTD_H}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_SYS_TYPES_H ${LNV_DAV1D_HAVE_SYS_TYPES_H}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_IO_H ${LNV_DAV1D_HAVE_IO_H}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_PTHREAD_NP_H ${LNV_DAV1D_HAVE_PTHREAD_NP_H}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_POSIX_MEMALIGN ${LNV_DAV1D_HAVE_POSIX_MEMALIGN}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_MEMALIGN ${LNV_DAV1D_HAVE_MEMALIGN}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_ALIGNED_ALLOC ${LNV_DAV1D_HAVE_ALIGNED_ALLOC}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_CLOCK_GETTIME ${LNV_DAV1D_HAVE_CLOCK_GETTIME}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_PTHREAD_GETAFFINITY_NP ${LNV_DAV1D_HAVE_PTHREAD_GETAFFINITY_NP}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_PTHREAD_SETAFFINITY_NP ${LNV_DAV1D_HAVE_PTHREAD_SETAFFINITY_NP}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_PTHREAD_SETNAME_NP ${LNV_DAV1D_HAVE_PTHREAD_SETNAME_NP}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_PTHREAD_SET_NAME_NP ${LNV_DAV1D_HAVE_PTHREAD_SET_NAME_NP}\n")
        string(APPEND _lnv_d1d_cfg "#define HAVE_C11_GENERIC ${LNV_DAV1D_HAVE_C11_GENERIC}\n")
        if(WIN32)
            string(APPEND _lnv_d1d_cfg "#ifndef _WIN32_WINNT\n#define _WIN32_WINNT 0x0601\n#endif\n")
            string(APPEND _lnv_d1d_cfg "#ifndef UNICODE\n#define UNICODE 1\n#endif\n")
            string(APPEND _lnv_d1d_cfg "#ifndef _UNICODE\n#define _UNICODE 1\n#endif\n")
            string(APPEND _lnv_d1d_cfg "#define _CRT_DECLARE_NONSTDC_NAMES 1\n")
        endif()
        string(APPEND _lnv_d1d_cfg "#endif\n")
        file(WRITE "${_lnv_d1d_gen_dir}/config.h" "${_lnv_d1d_cfg}")
        file(WRITE "${_lnv_d1d_gen_dir}/vcs_version.h" "#define DAV1D_VERSION \"1.5.5\"\n")

        set(_lnv_d1d_inc
            "${_lnv_d1d_gen_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/dav1d"
            "${CMAKE_CURRENT_SOURCE_DIR}/dav1d/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/dav1d/include/dav1d")
        if(NOT LNV_DAV1D_HAVE_STDATOMIC_H)
            if(MSVC)
                list(APPEND _lnv_d1d_inc "${CMAKE_CURRENT_SOURCE_DIR}/dav1d/include/compat/msvc")
            else()
                list(APPEND _lnv_d1d_inc "${CMAKE_CURRENT_SOURCE_DIR}/dav1d/include/compat/gcc")
            endif()
        endif()

        set(_lnv_d1d_tmpl_sources
            dav1d/src/cdef_apply_tmpl.c
            dav1d/src/cdef_tmpl.c
            dav1d/src/fg_apply_tmpl.c
            dav1d/src/filmgrain_tmpl.c
            dav1d/src/ipred_prepare_tmpl.c
            dav1d/src/ipred_tmpl.c
            dav1d/src/itx_tmpl.c
            dav1d/src/lf_apply_tmpl.c
            dav1d/src/loopfilter_tmpl.c
            dav1d/src/looprestoration_tmpl.c
            dav1d/src/lr_apply_tmpl.c
            dav1d/src/mc_tmpl.c
            dav1d/src/recon_tmpl.c)

        foreach(_bd IN ITEMS 8 16)
            add_library(lnv_dav1d_${_bd}bpc OBJECT ${_lnv_d1d_tmpl_sources})
            target_include_directories(lnv_dav1d_${_bd}bpc SYSTEM PRIVATE ${_lnv_d1d_inc})
            target_compile_definitions(lnv_dav1d_${_bd}bpc PRIVATE BITDEPTH=${_bd} "DAV1D_API=")
            if(NOT WIN32 AND NOT APPLE)
                target_compile_definitions(lnv_dav1d_${_bd}bpc PRIVATE _GNU_SOURCE)
            endif()
            lnv_apply_third_party_defaults(lnv_dav1d_${_bd}bpc)
        endforeach()

        set(_lnv_d1d_core_sources
            dav1d/src/cdf.c
            dav1d/src/cpu.c
            dav1d/src/ctx.c
            dav1d/src/data.c
            dav1d/src/decode.c
            dav1d/src/dequant_tables.c
            dav1d/src/getbits.c
            dav1d/src/intra_edge.c
            dav1d/src/itx_1d.c
            dav1d/src/lf_mask.c
            dav1d/src/lib.c
            dav1d/src/log.c
            dav1d/src/mem.c
            dav1d/src/msac.c
            dav1d/src/obu.c
            dav1d/src/pal.c
            dav1d/src/picture.c
            dav1d/src/qm.c
            dav1d/src/ref.c
            dav1d/src/refmvs.c
            dav1d/src/scan.c
            dav1d/src/tables.c
            dav1d/src/thread_task.c
            dav1d/src/warpmv.c
            dav1d/src/wedge.c)
        if(WIN32)
            list(APPEND _lnv_d1d_core_sources dav1d/src/win32/thread.c)
        endif()

        add_library(lnv_dav1d STATIC
            ${_lnv_d1d_core_sources}
            $<TARGET_OBJECTS:lnv_dav1d_8bpc>
            $<TARGET_OBJECTS:lnv_dav1d_16bpc>)
        target_include_directories(lnv_dav1d SYSTEM
            PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/dav1d/include>
            PRIVATE ${_lnv_d1d_inc})
        target_compile_definitions(lnv_dav1d PUBLIC "DAV1D_API=")
        if(NOT WIN32)
            if(NOT APPLE)
                target_compile_definitions(lnv_dav1d PRIVATE _GNU_SOURCE)
                target_link_libraries(lnv_dav1d PRIVATE m)
            endif()
            if(NOT ANDROID)
                find_package(Threads REQUIRED)
                target_link_libraries(lnv_dav1d PRIVATE Threads::Threads)
            endif()
        endif()
        lnv_apply_third_party_defaults(lnv_dav1d)
        install(TARGETS lnv_dav1d EXPORT LunivectTargets
            ARCHIVE DESTINATION ${_lnv_deps_libdir}
            LIBRARY DESTINATION ${_lnv_deps_libdir}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
endif()

# ---- 3D stack: cgltf and D3D12 Memory Allocator (T6-DEP-01, ADR-0019, ADR-0022) ----------------
# cgltf 1.15 (ADR-0022): single-header pure-C glTF 2.0 parser compiled inside one private TU of
# Lunivect::Ext::ModelImport (hidden visibility, LnvAllocator + LnvFileSystem callbacks).
add_library(lnv_cgltf INTERFACE)
target_include_directories(lnv_cgltf SYSTEM INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cgltf>)

# D3D12 Memory Allocator 3.3.1 (ADR-0019): Windows Direct3D 12 sub-allocator built as a static
# internal library with no dllexport (D3D12MA_EXPORTS is never defined). Only built and installed
# into LunivectTargets when LNV_GPU_D3D12=ON so LNV_GPU_D3D12=OFF carries zero D3D12 code.
if(WIN32 AND LNV_ENABLE_GPU)
    option(LNV_GPU_D3D12 "Direct3D 12 backend" ON)
else()
    set(LNV_GPU_D3D12 OFF CACHE BOOL "Direct3D 12 backend (Windows only)" FORCE)
endif()
if(LNV_GPU_D3D12)
    add_library(lnv_d3d12ma STATIC d3d12ma/src/D3D12MemAlloc.cpp)
    target_include_directories(lnv_d3d12ma SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/d3d12ma/include>)
    target_compile_definitions(lnv_d3d12ma PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    lnv_apply_third_party_defaults(lnv_d3d12ma)
    install(TARGETS lnv_d3d12ma EXPORT LunivectTargets
        ARCHIVE DESTINATION ${_lnv_deps_libdir}
        LIBRARY DESTINATION ${_lnv_deps_libdir}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
