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
#  include "../../src/render2d/path.c"
#  if defined(LNV_UNITY_TEXT)
#    include "../../src/render2d/glyph.c"
#  endif
#endif
#include "../../src/platform/platform.c"
#include "../../src/platform/backend_host.c"
#if defined(LNV_UNITY_SDL3)
#  include "../../src/platform/backend_sdl3.c"
#endif
#if defined(LNV_UNITY_IMAGE)
#  include "../../src/image/image.c"
#endif
#if defined(LNV_UNITY_APP)
#  include "../../src/app/app.c"
#endif
#if defined(LNV_UNITY_TEXT)
#  include "../../src/text/text_engine.c"
#  include "../../src/text/font_match.c"
#  include "../../src/text/boundaries.c"
#  include "../../src/text/layout.c"
#  include "../../src/text/caret.c"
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
#  include "../../src/ui/ui_binding.c"
#  include "../../src/ui/ui_popup.c"
#  include "../../src/ui/ui_semantics.c"
#  include "../../src/ui/ui_draw.c"
#  include "../../src/ui/widgets/widget_common.c"
#  include "../../src/ui/widgets/widget_basic.c"
#  include "../../src/ui/widgets/widget_controls.c"
#  include "../../src/ui/widgets/widget_media.c"
#  include "../../src/ui/widgets/widget_text_field.c"
#  include "../../src/ui/widgets/widget_list_view.c"
#  include "../../src/ui/widgets/widget_split_view.c"
#  include "../../src/ui/widgets/widget_menu.c"
#  include "../../src/ui/widgets/widget_dialog.c"
#  include "../../src/ui/widgets/widget_tab_view.c"
#endif
#if defined(_WIN32)
#  include "../../src/gpu/d3d11/d3d11.c"
#endif
#if defined(LNV_UNITY_VULKAN)
#  include "../../src/gpu/vulkan/vulkan.c"
#endif
