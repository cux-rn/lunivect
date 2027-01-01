// Compiles the sources of every module as C++17 in one translation unit, like the amalgamated
// distribution will (docs/architecture/05-context-and-embedding.md §5.1): checks C++ validity and
// that file-local (static) names are unique across modules, not only within one.
// SPDX-License-Identifier: MIT
#include "core_unity.cpp"
#include "../../src/gpu/common/format.c"
#include "../../src/gpu/common/device.c"
#include "../../src/gpu/common/resources.c"
#include "../../src/gpu/common/commands.c"
#include "../../src/gpu/common/swapchain.c"
#include "../../src/gpu/common/recovery.c"
#if defined(LNV_UNITY_RENDER2D)
#  include "../../src/render2d/render2d.c"
#  include "../../src/render2d/atlas.c"
#  include "../../src/render2d/canvas.c"
#  include "../../src/render2d/filter.c"
#  include "../../src/render2d/filter_custom.c"
#  include "../../src/render2d/particles.c"
#  include "../../src/render2d/particles_path.c"
#  include "../../src/render2d/particles_pixels.c"
#  include "../../src/render2d/path.c"
#  include "../../src/render2d/warp.c"
#  if defined(LNV_UNITY_TEXT)
#    include "../../src/render2d/glyph.c"
#    include "../../src/render2d/text_draw_ex.c"
#    include "../../src/render2d/particles_text.c"
#  endif
#endif
#if defined(LNV_UNITY_RENDER3D)
#  include "../../src/render3d/r3d_math.c"
#  include "../../src/render3d/r3d_core.c"
#  include "../../src/render3d/r3d_mesh_mat.c"
#  include "../../src/render3d/r3d_ibl_csm.c"
#  include "../../src/render3d/r3d_post_particles.c"
#  include "../../src/render3d/r3d_frame.c"
#endif
#if defined(LNV_UNITY_SCENE3D)
#  include "../../src/scene3d/scene3d.c"
#  include "../../src/scene3d/s3d_anim.c"
#endif
#if defined(LNV_UNITY_MODEL_IMPORT)
#  include "../../src/ext/model_import/mi_common.c"
#  include "../../src/ext/model_import/mi_gltf.c"
#  include "../../src/ext/model_import/mi_obj.c"
#endif
#if defined(LNV_UNITY_EXT)
#  include "../../src/ext/ext_register.c"
#endif
#include "../../src/platform/platform.c"
#include "../../src/platform/locale.c"
#include "../../src/platform/date_style.c"
#include "../../src/platform/system_prefs.c"
#include "../../src/platform/tray.c"
#include "../../src/platform/drag_out.c"
#include "../../src/platform/app_menu.c"
#include "../../src/platform/clipboard_bmp.c"
#include "../../src/platform/transfer_unix.c"
#include "../../src/platform/fs_watch.c"
#include "../../src/platform/folders.c"
#include "../../src/platform/trash.c"
#include "../../src/platform/backend_host.c"
#include "../../src/platform/backend_android.c"
#if defined(_WIN32)
#  include "../../src/platform/clipboard_win32.c"
#  include "../../src/platform/fs_watch_win32.c"
#  include "../../src/platform/trash_win32.c"
#elif defined(__linux__) && !defined(__ANDROID__)
#  include "../../src/platform/fs_watch_linux.c"
#  include "../../src/platform/dbus_client_linux.c"
#  include "../../src/platform/trash_linux.c"
#elif defined(__APPLE__) && defined(LNV_PLATFORM_MACOS)
#  include "../../src/platform/fs_watch_macos.c"
#  include "../../src/platform/trash_macos.c"
#else
#  include "../../src/platform/fs_watch_stub.c"
#endif
#if defined(LNV_UNITY_SDL3)
#  include "../../src/platform/backend_sdl3.c"
#  if defined(__linux__) && !defined(__ANDROID__)
#    include "../../src/platform/x11_common.c"
#    include "../../src/platform/clipboard_x11.c"
#    include "../../src/platform/clipboard_offer_x11.c"
#    include "../../src/platform/drop_in_x11.c"
#    include "../../src/platform/drag_out_x11.c"
#    include "../../src/platform/drag_out_wayland.c"
#  endif
#endif
#if defined(LNV_UNITY_IMAGE)
#  include "../../src/image/image.c"
#  include "../../src/image/image_anim.c"
#  include "../../src/image/image_color.c"
#  include "../../src/image/icc.c"
#  include "../../src/image/codec_gif.c"
#  include "../../src/image/codec_webp.c"
#  include "../../src/image/main_colors.c"
#  include "../../src/image/image_provider.c"
#  include "../../src/image/image_fetch_file.c"
#endif
#if defined(LNV_UNITY_APP)
#  include "../../src/app/app.c"
#endif
#if defined(LNV_UNITY_TEXT)
#  include "../../src/text/text_engine.c"
#  include "../../src/text/font_match.c"
#  include "../../src/text/font_list.c"
#  include "../../src/text/boundaries.c"
#  include "../../src/text/layout.c"
#  include "../../src/text/caret.c"
#  include "../../src/text/pieces.c"
#  include "../../src/text/raster.c"
#  include "../../src/text/color_glyph.c"
#endif
#if defined(LNV_UNITY_UI)
#  include "../../src/ui/generated/widget_tables.c"
#  include "../../src/ui/generated/builtin_themes.c"
#  include "../../src/ui/ui_value.c"
#  include "../../src/ui/ui_registry.c"
#  include "../../src/ui/ui_tree.c"
#  include "../../src/ui/ui_props.c"
#  include "../../src/ui/ui_anim.c"
#  include "../../src/ui/ui_theme.c"
#  include "../../src/ui/ui_layout.c"
#  include "../../src/ui/ui_events.c"
#  include "../../src/ui/ui_icons.c"
#  include "../../src/ui/ui_keymap.c"
#  include "../../src/ui/ui_binding.c"
#  include "../../src/ui/ui_popup.c"
#  include "../../src/ui/ui_semantics.c"
#  include "../../src/ui/ui_draw.c"
#  include "../../src/ui/ui_motion.c"
#  include "../../src/ui/ui_drag.c"
#  include "../../src/ui/ui_drop.c"
#  include "../../src/ui/ui_drag_draw.c"
#  include "../../src/ui/ui_date_style.c"
#  include "../../src/ui/ui_reorder.c"
#  include "../../src/ui/ui_list_move.c"
#  include "../../src/ui/widgets/widget_common.c"
#  include "../../src/ui/widgets/text_select.c"
#  include "../../src/ui/widgets/widget_basic.c"
#  include "../../src/ui/widgets/widget_controls.c"
#  include "../../src/ui/widgets/widget_media.c"
#  include "../../src/ui/widgets/widget_text_field.c"
#  include "../../src/ui/widgets/widget_list_view.c"
#  include "../../src/ui/widgets/widget_split_view.c"
#  include "../../src/ui/widgets/widget_menu.c"
#  include "../../src/ui/widgets/widget_dialog.c"
#  include "../../src/ui/widgets/widget_tab_view.c"
#  include "../../src/ui/widgets/widget_calendar.c"
#  include "../../src/ui/widgets/widget_date_time_picker.c"
#  include "../../src/ui/widgets/widget_color_picker.c"
#  include "../../src/ui/widgets/widget_color_well.c"
#  include "../../src/ui/widgets/widget_font_picker.c"
#  include "../../src/ui/widgets/widget_scroll_area.c"
#  include "../../src/ui/widgets/widget_effect_text.c"
#  include "../../src/ui/widgets/widget_animated_image.c"
#  include "../../src/ui/widgets/widget_particle_view.c"
#endif
#if defined(LNV_UNITY_VIEWPORT3D)
#  include "../../src/ext/viewport3d/viewport3d.c"
#endif
#if defined(LNV_UNITY_INSPECT)
#  include "../../src/inspect/inspect.c"
#endif
#if defined(_WIN32)
#  include "../../src/gpu/d3d11/d3d11.c"
#endif
#if defined(LNV_UNITY_D3D12)
#  include "../../src/gpu/d3d12/d3d12.c"
#endif
#if defined(LNV_UNITY_VULKAN)
#  include "../../src/gpu/vulkan/vulkan.c"
#endif
#if defined(LNV_UNITY_GLES3)
#  include "../../src/gpu/gles3/gles3_loader.c"
#  include "../../src/gpu/gles3/gles3.c"
#endif
#if defined(LNV_UNITY_LAYOUT)
#  include "../../src/layout/syntax/lnvl_ast.c"
#  include "../../src/layout/syntax/lnvl_lexer.c"
#  include "../../src/layout/syntax/lnvl_parser.c"
#  include "../../src/layout/syntax/lnvl_format.c"
#  include "../../src/layout/sema/generated/layout_schema_tables.c"
#  include "../../src/layout/sema/lnvl_bind.c"
#  include "../../src/layout/sema/lnvl_sema_values.c"
#  include "../../src/layout/sema/lnvl_sema.c"
#  include "../../src/layout/binary/lnvl_binary.c"
#  include "../../src/layout/runtime/layout_doc.c"
#  include "../../src/layout/runtime/layout_vm.c"
#  include "../../src/layout/runtime/layout_runtime.c"
#endif
