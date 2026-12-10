# Lunivect::Media - audio decoding (Layer 1 dr_libs, Layer 2 xiph, Layer 3 platform),
# read-only metadata parser & optional LnvAudioStream feeder bridge
# (T3-MED-01, RFC-0013, ADR-0015).
# SPDX-License-Identifier: MIT

set(LNV_MEDIA_SOURCES
    media_source.c
    media_metadata.c
    media_decoder.c
    media_dec_drlibs.c
    media_dec_xiph.c
    media_dec_platform.c
    media_video_demux.c
    media_video_dav1d.c
    media_video_mf.c
    media_video_android.c
    media_video_ffmpeg.c
    media_video.c
    media_subtitle.c
    media_player.c)
if(APPLE)
    list(APPEND LNV_MEDIA_SOURCES media_video_apple.m)
endif()
if(LNV_ENABLE_AUDIO)
    # RFC-0013 §4: audio_feeder.c is compiled ONLY when LNV_ENABLE_AUDIO=ON so
    # LNV_ENABLE_MEDIA=ON + LNV_ENABLE_AUDIO=OFF links zero Lunivect::Audio symbols.
    list(APPEND LNV_MEDIA_SOURCES audio_feeder.c)
endif()
list(TRANSFORM LNV_MEDIA_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_MEDIA_SOURCES ${LNV_MEDIA_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

function(lnv_media_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_MEDIA=1)
    target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_dr_libs>)
    if(LNV_MEDIA_CODEC_OPUS OR LNV_MEDIA_CODEC_VORBIS)
        target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_ogg>)
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_OGG=1)
    endif()
    if(LNV_MEDIA_CODEC_OPUS)
        target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_opus>)
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_OPUS=1)
    endif()
    if(LNV_MEDIA_CODEC_VORBIS)
        target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_vorbis>)
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_VORBIS=1)
    endif()
    if(LNV_MEDIA_CODEC_AV1)
        target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_dav1d>)
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_AV1=1)
    endif()
    if(LNV_MEDIA_PLATFORM)
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_PLATFORM=1)
        if(APPLE)
            target_link_libraries(${target} PRIVATE
                "-framework CoreFoundation"
                "-framework Foundation"
                "-framework AudioToolbox"
                "-framework AVFoundation"
                "-framework CoreMedia"
                "-framework CoreVideo"
                "-framework VideoToolbox")
        elseif(ANDROID)
            target_link_libraries(${target} PRIVATE mediandk android dl)
        endif()
        # Windows uses runtime LoadLibraryW delay-loading for mfplat.dll / mfreadwrite.dll (ADR-0015):
        # zero static import of Media Foundation DLLs.
    endif()
    if(LNV_MEDIA_FFMPEG)
        # ADR-0008 §5: runtime dlopen/LoadLibraryW ONLY — NEVER statically link libavcodec/libavformat!
        target_compile_definitions(${target} PRIVATE LNV_MEDIA_HAS_FFMPEG=1)
        if(NOT WIN32 AND NOT APPLE)
            target_link_libraries(${target} PRIVATE dl)
        endif()
    endif()
    if(WIN32)
        target_link_libraries(${target} PRIVATE ole32)
    elseif(NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_media STATIC ${LNV_MEDIA_SOURCES})
add_library(Lunivect::Media ALIAS lunivect_media)
set_target_properties(lunivect_media PROPERTIES EXPORT_NAME Media OUTPUT_NAME lunivect_media)
target_link_libraries(lunivect_media PUBLIC Lunivect::Core)
if(TARGET Lunivect::GPU)
    target_link_libraries(lunivect_media PUBLIC Lunivect::GPU)
endif()
if(LNV_ENABLE_AUDIO)
    target_link_libraries(lunivect_media PUBLIC Lunivect::Audio)
endif()
lnv_media_setup(lunivect_media)
lnv_apply_defaults(lunivect_media)

install(TARGETS lunivect_media EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
