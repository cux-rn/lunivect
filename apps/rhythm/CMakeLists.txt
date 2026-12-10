# Lunivect Rhythm - original 4K vertical-scrolling rhythm validation app (T4-VAL-02)
# SPDX-License-Identifier: MIT

if(TARGET Lunivect::Game2D AND TARGET Lunivect::Audio AND TARGET Lunivect::Animation AND TARGET Lunivect::Render2D AND TARGET Lunivect::Text)
    add_library(lunivect_rhythm_core STATIC rhythm_core.c)
    target_include_directories(lunivect_rhythm_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(lunivect_rhythm_core PUBLIC
        Lunivect::Game2D
        Lunivect::Audio
        Lunivect::Animation
        Lunivect::Render2D
        Lunivect::Text)
    if(WIN32)
        target_compile_definitions(lunivect_rhythm_core PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect_rhythm_core PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect_rhythm_core)
endif()

if(TARGET Lunivect::App AND TARGET lunivect_rhythm_core)
    add_executable(lunivect-rhythm main.c)
    target_link_libraries(lunivect-rhythm PRIVATE Lunivect::App lunivect_rhythm_core)
    if(WIN32)
        target_compile_definitions(lunivect-rhythm PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect-rhythm PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect-rhythm)

    if(LNV_BUILD_TESTS AND TARGET SDL3::SDL3-static)
        if(APPLE)
            add_test(NAME app.rhythm.smoke COMMAND lunivect-rhythm --offline --autoplay --frames 5)
        else()
            add_test(NAME app.rhythm.smoke COMMAND lunivect-rhythm --offline --autoplay --frames 5 --software)
        endif()
        set_tests_properties(app.rhythm.smoke PROPERTIES TIMEOUT 120 LABELS "conformance")
    endif()
endif()
