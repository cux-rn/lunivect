# Lunivect::Audio - device output, four playback modes, content clock, mixing graph, DSP & analysis
# (T3-AUD-01 / T3-AUD-02, RFC-0012, ADR-0013, ADR-0014, ADR-0016)
# SPDX-License-Identifier: MIT

set(LNV_AUDIO_SOURCES
    audio_engine.c
    audio_mixer.c
    audio_session.c
    resampler_speex.c
    backend_offline.c
    backend_miniaudio.c
    dsp/dsp_eq.c
    dsp/dsp_limiter.c
    analysis/analysis_fft.c
    analysis/analysis_waveform.c)
if(IOS)
    list(APPEND LNV_AUDIO_SOURCES session_ios.m)
elseif(ANDROID)
    list(APPEND LNV_AUDIO_SOURCES session_android.c)
endif()
list(TRANSFORM LNV_AUDIO_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_AUDIO_SOURCES ${LNV_AUDIO_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

if(IOS)
    # miniaudio speaks to AVAudioSession there, which is Objective-C.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/backend_miniaudio.c" PROPERTIES COMPILE_OPTIONS "-x;objective-c")
endif()

# Signalsmith Stretch is compiled in its own static archive (like lnv_vma / lnv_harfbuzz) so
# LINKER:--exclude-libs,ALL hides libstdc++'s explicit default-visibility std::vector template
# instantiations when linking liblunivect.so under GCC Release (shared.exports stays pure LNV_API).
if(LNV_AUDIO_STRETCH)
    add_library(lunivect_audio_stretch STATIC dsp/dsp_stretch.cpp)
    target_link_libraries(lunivect_audio_stretch PRIVATE
        Lunivect::Core
        $<BUILD_INTERFACE:lnv_signalsmith_stretch>)
    lnv_apply_defaults(lunivect_audio_stretch)
    install(TARGETS lunivect_audio_stretch EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# miniaudio (MA_API static), SpeexDSP (hidden-visibility prefixed), KISS FFT (prefixed inside
# analysis_fft.c), and Signalsmith Stretch (isolated internal static C++17 archive) are all
# hidden from external exports.
function(lnv_audio_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_AUDIO=1)
    target_link_libraries(${target} PRIVATE
        $<BUILD_INTERFACE:lnv_miniaudio>
        $<BUILD_INTERFACE:lnv_speexdsp>
        $<BUILD_INTERFACE:lnv_kissfft>)
    if(LNV_AUDIO_STRETCH)
        target_compile_definitions(${target} PRIVATE LNV_AUDIO_HAS_STRETCH=1)
        target_link_libraries(${target} PRIVATE lunivect_audio_stretch)
    endif()
    if(APPLE)
        target_link_libraries(${target} PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
        if(IOS)
            target_link_libraries(${target} PRIVATE "-framework AVFoundation" "-framework Foundation" "-lobjc")
        endif()
    elseif(UNIX AND NOT ANDROID)
        find_package(Threads REQUIRED)
        target_link_libraries(${target} PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
    elseif(ANDROID)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_audio STATIC ${LNV_AUDIO_SOURCES})
add_library(Lunivect::Audio ALIAS lunivect_audio)
set_target_properties(lunivect_audio PROPERTIES EXPORT_NAME Audio OUTPUT_NAME lunivect_audio)
target_link_libraries(lunivect_audio PUBLIC Lunivect::Core)
lnv_audio_setup(lunivect_audio)
lnv_apply_defaults(lunivect_audio)

install(TARGETS lunivect_audio EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
