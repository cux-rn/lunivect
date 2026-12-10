# Lunivect::Game2D - fixed loop, input/action map, Camera2D, Scene, Sprite/TileMap/Particles,
# SAT collision & spatial grid, async assets, and optional 2D SFX pool (T4-G2D-01, RFC-0020)
# SPDX-License-Identifier: MIT

set(LNV_GAME2D_SOURCES
    g2d_loop_input.c
    g2d_camera_scene.c
    g2d_tilemap_particles.c
    g2d_collision.c
    g2d_assets.c
    g2d_sfx.c)
list(TRANSFORM LNV_GAME2D_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_GAME2D_SOURCES ${LNV_GAME2D_SOURCES} PARENT_SCOPE) # also compiled into liblunivect (LNV_BUILD_SHARED)

function(lnv_game2d_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_GAME2D=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_game2d STATIC ${LNV_GAME2D_SOURCES})
add_library(Lunivect::Game2D ALIAS lunivect_game2d)
set_target_properties(lunivect_game2d PROPERTIES EXPORT_NAME Game2D OUTPUT_NAME lunivect_game2d)
target_link_libraries(lunivect_game2d PUBLIC Lunivect::Render2D Lunivect::Animation)
if(LNV_ENABLE_AUDIO)
    target_link_libraries(lunivect_game2d PUBLIC Lunivect::Audio)
endif()
if(LNV_ENABLE_IMAGE)
    target_link_libraries(lunivect_game2d PRIVATE Lunivect::Image)
endif()
lnv_game2d_setup(lunivect_game2d)
lnv_apply_defaults(lunivect_game2d)

install(TARGETS lunivect_game2d EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
