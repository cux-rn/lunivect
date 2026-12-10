# Lunivect::Animation - easing, analytical springs, keyframes, multi-clock driver (T2-ANIM-01, RFC-0010)
# SPDX-License-Identifier: MIT

set(LNV_ANIMATION_SOURCES anim_math.c anim_driver.c anim_storyboard.c anim_timeline.c)
list(TRANSFORM LNV_ANIMATION_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_ANIMATION_SOURCES ${LNV_ANIMATION_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

function(lnv_animation_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_ANIMATION=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_animation STATIC ${LNV_ANIMATION_SOURCES})
add_library(Lunivect::Animation ALIAS lunivect_animation)
set_target_properties(lunivect_animation PROPERTIES EXPORT_NAME Animation OUTPUT_NAME lunivect_animation)
target_link_libraries(lunivect_animation PUBLIC Lunivect::Core)
lnv_animation_setup(lunivect_animation)
lnv_apply_defaults(lunivect_animation)

install(TARGETS lunivect_animation EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
