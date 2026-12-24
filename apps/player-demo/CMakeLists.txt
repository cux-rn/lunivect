# Lunivect Player Demo - Phase 3 validation app (T3-VAL-01)
# SPDX-License-Identifier: MIT

if(TARGET Lunivect::Layout AND TARGET Lunivect::Audio AND TARGET Lunivect::Media AND TARGET Lunivect::Animation)
    set(LNV_PLAYER_LNVL "${CMAKE_CURRENT_SOURCE_DIR}/ui/player.lnvl")
    set(LNV_PLAYER_LNVLB "${CMAKE_CURRENT_BINARY_DIR}/player.lnvlb")

    if(TARGET layoutc)
        add_custom_command(
            OUTPUT "${LNV_PLAYER_LNVLB}"
            COMMAND layoutc build "${LNV_PLAYER_LNVL}" -o "${LNV_PLAYER_LNVLB}"
            DEPENDS layoutc "${LNV_PLAYER_LNVL}"
            COMMENT "Compiling player-demo UI layout (player.lnvl -> player.lnvlb)")
        add_custom_target(lunivect_player_demo_ui_bin DEPENDS "${LNV_PLAYER_LNVLB}")
    endif()

    add_library(lunivect_player_demo_core STATIC player_core.c osu_importer.c player_bg.c)
    target_include_directories(lunivect_player_demo_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(lunivect_player_demo_core PUBLIC Lunivect::Layout Lunivect::Audio Lunivect::Media Lunivect::Animation)
    target_compile_definitions(lunivect_player_demo_core PUBLIC
        LNV_PLAYER_DEMO_LNVL_PATH="${LNV_PLAYER_LNVL}"
        LNV_PLAYER_DEMO_LNVLB_PATH="${LNV_PLAYER_LNVLB}")
    if(TARGET lunivect_player_demo_ui_bin)
        add_dependencies(lunivect_player_demo_core lunivect_player_demo_ui_bin)
    endif()
    if(WIN32)
        target_compile_definitions(lunivect_player_demo_core PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect_player_demo_core PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect_player_demo_core)
endif()

if(TARGET Lunivect::App AND TARGET lunivect_player_demo_core)
    add_executable(lunivect-player-demo main.c)
    target_link_libraries(lunivect-player-demo PRIVATE Lunivect::App lunivect_player_demo_core)
    if(WIN32)
        target_compile_definitions(lunivect-player-demo PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect-player-demo PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect-player-demo)
    lnv_test_drag_zero_link(lunivect-player-demo)

    if(LNV_BUILD_TESTS AND TARGET SDL3::SDL3-static)
        if(APPLE)
            add_test(NAME app.player_demo.smoke COMMAND lunivect-player-demo --offline --frames 5)
        else()
            add_test(NAME app.player_demo.smoke COMMAND lunivect-player-demo --offline --frames 5 --software)
        endif()
        set_tests_properties(app.player_demo.smoke PROPERTIES TIMEOUT 120 LABELS "conformance")
    endif()
endif()
