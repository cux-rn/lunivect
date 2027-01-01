# Lunivect::UI - Node tree, typed property system, animation layer, and widget registry (T2-UI-01, RFC-0011)
# SPDX-License-Identifier: MIT

set(LNV_UI_SOURCES
    generated/widget_tables.c
    generated/builtin_themes.c
    ui_value.c
    ui_registry.c
    ui_custom.c
    ui_glyph_grid.c
    ui_tree.c
    ui_props.c
    ui_anim.c
    ui_scroll.c
    ui_scrollbar.c
    ui_touch.c
    ui_text_ext.c
    ui_theme.c
    ui_layout.c
    ui_sticky.c
    ui_events.c
    ui_binding.c
    ui_popup.c
    ui_semantics.c
    ui_draw.c
    ui_prepare.c
    ui_motion.c
    ui_machine_desc.c
    ui_machine.c
    ui_drag.c
    ui_drop.c
    ui_drag_draw.c
    ui_tab_drag.c
    ui_date_style.c
    ui_reorder.c
    ui_drag_text.c
    ui_list_move.c
    ui_effects.c
    ui_icons.c
    ui_keymap.c
    ui_menu_model.c
    ui_tab_switch.c
    widgets/widget_common.c
    widgets/widget_basic.c
    widgets/widget_controls.c
    widgets/widget_media.c
    widgets/widget_text_edit_common.c
    widgets/text_fit.c
    widgets/text_select.c
    widgets/widget_text_field.c
    widgets/widget_list_view.c
    widgets/widget_split_view.c
    widgets/widget_menu.c
    widgets/widget_dialog.c
    widgets/widget_tab_view.c
    widgets/widget_video_view.c
    widgets/video_view_frame.c
    widgets/widget_text_area.c
    widgets/widget_combo_box.c
    widgets/widget_toast.c
    widgets/widget_spin_box.c
    widgets/widget_calendar.c
    widgets/widget_date_time_picker.c
    widgets/widget_color_picker.c
    widgets/widget_color_well.c
    widgets/widget_font_picker.c
    widgets/widget_scroll_area.c
    widgets/widget_zoom_area.c
    widgets/widget_rich_text.c
    widgets/widget_effect_text.c
    widgets/widget_animated_image.c
    widgets/widget_particle_view.c
    widgets/widget_glass_view.c
    widgets/widget_tilt_view.c
    widgets/widget_mirror_view.c
    widgets/widget_tree_view.c
    widgets/widget_table_view.c
    widgets/widget_property_grid.c
    widgets/widget_dock_space.c
    widgets/widget_tool_bar.c
    widgets/widget_status_bar.c
    widgets/widget_command_palette.c
    widgets/widget_menu_bar.c
    widgets/group_basic.c
    widgets/group_extended.c
    widgets/group_pro.c
    widgets/group_all.c)
list(TRANSFORM LNV_UI_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_UI_SOURCES ${LNV_UI_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)
# State machines are a third smaller this way, and as fast: 1000 of them take less than a millisecond.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/ui_machine.c ${CMAKE_CURRENT_SOURCE_DIR}/ui_machine_desc.c PROPERTIES COMPILE_OPTIONS
    "$<$<AND:$<C_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/Os>;$<$<AND:$<C_COMPILER_ID:GNU,Clang,AppleClang>,$<CONFIG:Release>>:-Os>")

function(lnv_ui_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_UI=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_ui STATIC ${LNV_UI_SOURCES})
add_library(Lunivect::UI ALIAS lunivect_ui)
set_target_properties(lunivect_ui PROPERTIES EXPORT_NAME UI OUTPUT_NAME lunivect_ui)
target_link_libraries(lunivect_ui PUBLIC Lunivect::Render2D Lunivect::Text Lunivect::Animation)
lnv_ui_setup(lunivect_ui)
lnv_apply_defaults(lunivect_ui)

install(TARGETS lunivect_ui EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
