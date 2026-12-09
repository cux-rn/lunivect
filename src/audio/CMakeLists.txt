# Lunivect::Audio - device output, four playback modes, content clock, mixing graph, DSP & analysis
# (T3-AUD-01 / T3-AUD-02, RFC-0012, ADR-0013, ADR-0014, ADR-0016)
# SPDX-License-Identifier: MIT

set(LNV_AUDIO_SOURCES
    audio_engine.c
    audio_mixer.c
    resampler_speex.c
    backend_offline.c
    backend_miniaudio.c
    dsp/dsp_eq.c
    dsp/dsp_limiter.c
    analysis/analysis_fft.c
    analysis/analysis_waveform.c
    analysis/analysis_bpm.c)
if(LNV_AUDIO_STRETCH)
    list(APPEND LNV_AUDIO_SOURCES dsp/dsp_stretch.cpp)
endif()
list(TRANSFORM LNV_AUDIO_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_AUDIO_SOURCES ${LNV_AUDIO_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# miniaudio (MA_API static), SpeexDSP (hidden-visibility prefixed), KISS FFT (prefixed inside
# analysis_fft.c), and Signalsmith Stretch (single internal C++17 TU) are compiled directly into
# internal TUs, so none of these third-party INTERFACE targets are installed externally.
function(lnv_audio_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_AUDIO=1)
    target_link_libraries(${target} PRIVATE
        $<BUILD_INTERFACE:lnv_miniaudio>
        $<BUILD_INTERFACE:lnv_speexdsp>
        $<BUILD_INTERFACE:lnv_kissfft>)
    if(LNV_AUDIO_STRETCH)
        target_compile_definitions(${target} PRIVATE LNV_AUDIO_HAS_STRETCH=1)
        target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_signalsmith_stretch>)
    endif()
    if(APPLE)
        target_link_libraries(${target} PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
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
