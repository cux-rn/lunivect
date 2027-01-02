# Lunivect::Image - PNG and JPEG decoding of untrusted files (T1-IMG-01, RFC-0004, ADR-0011)
# SPDX-License-Identifier: MIT

set(LNV_IMAGE_SOURCES image.c image_anim.c image_color.c icc.c codec_gif.c codec_webp.c main_colors.c image_provider.c image_fetch_file.c image_fetch_local.c)
list(TRANSFORM LNV_IMAGE_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_IMAGE_SOURCES ${LNV_IMAGE_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the Image sources, for the static module library and for liblunivect. Wuffs is
# compiled into image.c (static functions only), so nothing of it is linked or installed.
function(lnv_image_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_IMAGE=1)
    target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:lnv_wuffs>)
endfunction()

add_library(lunivect_image STATIC ${LNV_IMAGE_SOURCES})
add_library(Lunivect::Image ALIAS lunivect_image)
set_target_properties(lunivect_image PROPERTIES EXPORT_NAME Image OUTPUT_NAME lunivect_image)
target_link_libraries(lunivect_image PUBLIC Lunivect::Core)
lnv_image_setup(lunivect_image)
lnv_apply_defaults(lunivect_image)

install(TARGETS lunivect_image EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
