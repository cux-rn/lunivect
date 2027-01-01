# Lunivect::Render2D - 2D SDF primitives, gradients, shadows, batching and atlases (T2-R2D-01, RFC-0007)
# SPDX-License-Identifier: MIT

set(LNV_RENDER2D_SOURCES
    render2d.c
    atlas.c
    blend.c
    border.c
    canvas.c
    cube_lut.c
    curves.c
    drawing.c
    drawing_masks.c
    drawing_strokes.c
    drawing_fills.c
    edge_fade.c
    effects/bevel.c
    effects/chroma_key.c
    effects/chromatic_aberration.c
    effects/convolve.c
    effects/directional_blur.c
    effects/displace.c
    effects/dots.c
    effects/glitch.c
    effects/hsl.c
    effects/legible.c
    effects/luminance_to_alpha.c
    effects/magnify.c
    effects/pixelate.c
    effects/progressive_blur.c
    effects/ripple.c
    effects/scanlines.c
    effects/sharpen.c
    effects/spin_blur.c
    effects/swirl.c
    effects/vignette.c
    effects/wave.c
    effects/zoom_blur.c
    fill.c
    filter.c
    filter_bloom.c
    filter_custom.c
    filter_lut.c
    filter_outline.c
    fx.c
    kept.c
    mesh.c
    output.c
    particles.c
    particles_path.c
    particles_pixels.c
    pass_plan.c
    passes.c
    path.c
    stroke.c
    warp.c
    wide.c
    image_drawing.c
    image_hdr.c
    yuv.c)
if(LNV_ENABLE_TEXT)
    list(APPEND LNV_RENDER2D_SOURCES glyph.c text_draw_ex.c particles_text.c)
endif()
list(TRANSFORM LNV_RENDER2D_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_RENDER2D_SOURCES ${LNV_RENDER2D_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the Render2D sources, for the static module library and for liblunivect.
function(lnv_render2d_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_RENDER2D=1)
    if(NOT LNV_RENDER2D_FILTERS)
        target_compile_definitions(${target} PRIVATE LNV_RENDER2D_HAS_FILTERS=0)
    endif()
    if(NOT WIN32)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_render2d STATIC ${LNV_RENDER2D_SOURCES})
add_library(Lunivect::Render2D ALIAS lunivect_render2d)
set_target_properties(lunivect_render2d PROPERTIES EXPORT_NAME Render2D OUTPUT_NAME lunivect_render2d)
target_link_libraries(lunivect_render2d PUBLIC Lunivect::GPU)
if(LNV_ENABLE_TEXT)
    target_link_libraries(lunivect_render2d PUBLIC Lunivect::Text)
endif()
lnv_render2d_setup(lunivect_render2d)
lnv_apply_defaults(lunivect_render2d)

install(TARGETS lunivect_render2d EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
