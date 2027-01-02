#!/usr/bin/env python3
"""Parts of the library that a program does not use must not be in it (RFC-0039 section 10, T5-PAR-03; RFC-0029 section 5.0).

Reads the link maps of two small programs (tests/unit/unused_parts_main.c for Core, tests/render2d/unused_styles_main.c for
Render2D and, with all built-in widgets, for UI): one that uses nothing of these parts, and one that uses all of them. The second one proves that the names are
found if they are there.

    check_unused_parts.py [--of core|render2d|ui|viewport3d|...] [--functions=1] --unused-map MAP --used-map MAP

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys

# part -> its public functions. Not the object files: GNU ld names one that it opened even if nothing of it stays.
PARTS = {
    "JSON, reading": r"\b_?lnv_json_(?:parse|doc|root|type|count|at|key_at|find|get)\w*",
    "JSON, writing": r"\b_?lnv_json_(?:write|begin|end)\w*",
    "paths as text": r"\b_?lnv_file_path_\w*",
    "natural order": r"\b_?lnv_str_cmp_natural\b",
    "dates": r"\b_?lnv_(?:date|time_is_valid)\w*",
    "addresses": r"\b_?lnv_url_\w*",
    "types of files": r"\b_?lnv_mime_\w*",
    "files and folders": r"\b_?lnv_(?:fs_stat|dir_(?:open|next|entry_info|skipped|close)|os_path|os_result)\w*",
    "making, renaming, deleting": r"\b_?lnv_fs_(?:make_dir|rename|remove|disk_space|current_dir)\b",
    "saving a file": r"\b_?lnv_(?:fs_write_all|file_save_|os_resolve_|os_temp_)\w*",
    "copying a file": r"\b_?lnv_fs_copy_file\b",
    "deleting a folder with all in it": r"\b_?lnv_fs_remove_tree\b",
}

RENDER2D_PARTS = {
    "styles of RFC-0029 section 5": r"\b_?lnv_r2d_fx_\w*",
    "strokes with dashes": r"\b_?lnv_canvas_stroke_shape\b",
    "fills with patterns": r"\b_?lnv_canvas_fill_shape\b",
    "mesh gradients": r"\b_?lnv_canvas_draw_mesh_gradient\b",
    "blend modes with a shader": r"\b_?lnv_canvas_push_blend_layer\b",
    "borders with four sides": r"\b_?lnv_canvas_draw_border\b",
    "edges that fade": r"\b_?lnv_canvas_push_edge_fade\b",
    "many curves at once": r"\b_?lnv_canvas_stroke_curves\b",
    "particles": r"\b_?lnv_particles_create\b",
    "particle homes from path": r"\b_?lnv_particle_homes_from_path\b",
    "particle homes from pixels": r"\b_?lnv_particle_homes_from_pixels\b",
    "particle homes from text": r"\b_?lnv_particle_homes_from_text\b",
    "ready-made effects": r"\b_?lnv_(?:effect_[a-z_]+|filter_effect_fx_[a-z_]+)\b",
    # Filters of LnvFilterOp whose shaders are in a file of their own (LnvFilterCode).
    "look-up tables": r"\b_?lnv_filter_color_lut_code\b",
    "outlines of layers": r"\b_?lnv_filter_outline_code\b",
    "bloom": r"\b_?lnv_filter_bloom_code\b",
    "bent layers": r"\b_?lnv_canvas_push_warp_layer\b",
    # The one that EffectText calls as well: a program may have it without the public function.
    "text with paints and outlines": r"\b_?lnv_(?:canvas_draw_text_layout_ex|r2d_draw_text_ex_)\b",
    "pictures in half floats": r"\b_?lnv_render2d_image_create_hdr\b",
    # VideoView is one of the built-in widgets, but draws nothing until lnv_video_view_set_frame gives it a frame.
    "video": r"\b_?(?:lnv_canvas_draw_yuv|lnv_r2d_yuv_\w+|lnv_shader_render2d_yuv_\w+)\b",
    # An image or an icon may be a drawing, and that alone does not bring in the code that plays one.
    "drawings": r"\b_?(?:lnv_drawing_create|lnv_canvas_draw_drawing|lnv_render2d_image_from_drawing)\b",
    "pieces of a layout": r"\b_?lnv_text_layout_(?:piece|visit_pieces_)\w*",
}
# With all built-in widgets registered. They fade the edges of what scrolls.
UI_PARTS = {name: pattern for name, pattern in RENDER2D_PARTS.items() if name != "edges that fade"}
UI_PARTS["EffectText"] = r"\b_?lnv_ui_register_widget_effect_text\b"
UI_PARTS["AnimatedImage"] = r"\b_?lnv_ui_register_widget_animated_image\b"
UI_PARTS["ParticleView"] = r"\b_?lnv_ui_register_widget_particle_view\b"
UI_PARTS["TiltView"] = r"\b_?lnv_ui_register_widget_tilt_view\b"
UI_PARTS["MirrorView"] = r"\b_?lnv_ui_register_widget_mirror_view\b"
UI_PARTS["GlassView"] = r"\b_?lnv_ui_register_widget_glass_view\b"
UI_PARTS["state machines"] = r"\b_?lnv_(?:ui_enable_machines_|node_set_machine|uima_\w+|mchd_\w+)\b"
IMAGE_PARTS = {
    "GIF codec": r"\b_?lnv_image_codec_gif\b",
    "WebP codec": r"\b_?lnv_image_codec_webp\b",
    "animation": r"\b_?lnv_image_animation_create\b",
    "main colors": r"\b_?lnv_image_main_colors\b",
    "colors that files describe": r"\b_?lnv_image_(?:color_(?:srgb|wide|info)|icc_|decode_wide)\b",
}
DRAWING_PARTS = {name: RENDER2D_PARTS[name] for name in ("styles of RFC-0029 section 5", "strokes with dashes", "fills with patterns",
                                                         "blend modes with a shader", "ready-made effects")}
DRAWING_FILLS_PARTS = {name: RENDER2D_PARTS[name] for name in ("strokes with dashes", "blend modes with a shader")}
# A program with all built-in widgets and no 3D, and one that draws a scene without a user interface (RFC-0024 section 5).
VIEWPORT3D_PARTS = {
    "Viewport3D": r"\b_?lnv_(?:ui_register_widget_viewport3d|viewport3d_\w+)\b",
    "Scene3D": r"\b_?lnv_s3d_\w+",
    "Render3D": r"\b_?lnv_r3d_\w+",
}
VIEWPORT3D_CONTROL_PARTS = {"Viewport3D": VIEWPORT3D_PARTS["Viewport3D"], "the user interface": r"\b_?lnv_ui_(?:create|draw|register_\w+)\b"}


def widget_groups(header):
    """{LNV_WIDGETS_*: pattern}: what registers the widgets of a group. metagen checks that the comments in ui.h name them all."""
    groups = {}
    for group, names in re.findall(r"^#define (LNV_WIDGETS_\w+) \w+ +/\* (.*?) \(\d+[;)]", header, re.M):
        snake = "|".join(re.sub(r"(?<=[a-z])(?=[A-Z])", "_", name).lower() for name in names.split(", "))
        groups[group] = rf"\b_?lnv_ui_register_(?:{group[len('LNV_WIDGETS_'):].lower()}_widgets|widget_(?:{snake}))\b"
    return groups


WIDGET_GROUPS = widget_groups((pathlib.Path(__file__).resolve().parents[2] / "include" / "lunivect" / "ui.h").read_text(encoding="utf-8"))
# In a Debug build a file of the library is in the program as a whole or not at all, and these are called from a file that every program
# has: only a build that leaves out single functions is without them (--functions=1). `prepare` is for classes that a program registers
# itself, and for Viewport3D. The two halves of a layout are one file each as well: what a layout has only with a state machine goes
# with lnv_layout_enable_machines, and what checks its text is not in a program with only compiled ones (RFC-0058 section 10).
# lnv_canvas_draw_text_layout and lnv_canvas_draw_text_decorations bring it in, which widgets with plain text do not call (KI-2241).
WAVES = {"waves under text": r"\b_?lnv_r2d_(?:wave_strips|kept_wave)_\b"}
# The core calls these widgets only through what they set when they are registered (KI-2278). Nothing of them may be left, apart from
# lnv_wmb_edit_*: what Copy and the like of a native menu do, which needs no MenuBar.
CODE_OF_WIDGETS = {f"the code of {name}": rf"\b_?lnv_{prefix}_(?!edit_)\w+" for name, prefix in (
    ("TextArea", "wta"), ("ListView", "wlv"), ("TabView", "wtab"), ("DockSpace", "wds"), ("ToolBar", "wtlb"), ("StatusBar", "wstb"),
    ("SplitView", "wsv"), ("MenuBar", "wmb"))}
CODE_OF_TEXT_FIELD = {"the code of TextField": r"\b_?lnv_wtf_\w+"}
FUNCTION_PARTS = {
    "ui": {"prepare": r"\b_?lnv_ui_prepare_use_\b"},
    "layout": {
        "state machines": r"\b_?lnv_(?:ui_enable_machines_|uima_\w+|mchd_\w+)\b",
        "state machines in the text of a layout": r"\b_?(?:sema_parse_machine_|lnvl_sema_doc_push_mach\w+)\b",
        "state machines in a compiled layout": r"\b_?lnvl_binary_machines_\b",
    },
    # Which groups a program asks for is known when it is compiled, but only an optimizing compiler leaves out the calls for the others.
    "ui_layout_only": {g: p for g, p in WIDGET_GROUPS.items() if g != "LNV_WIDGETS_LAYOUT"} | WAVES | CODE_OF_WIDGETS | CODE_OF_TEXT_FIELD,
    "ui_basic_only": {g: p for g, p in WIDGET_GROUPS.items() if g not in ("LNV_WIDGETS_LAYOUT", "LNV_WIDGETS_BASIC")} | WAVES | CODE_OF_WIDGETS,
    "layout_binary": {"the checker of layouts": r"\b_?(?:lnvl_sema_analyze_with_|sema_parse_(?:machine|typed_value|style_block)_|lnvl_bind_compile)\b"},
    # Outgoing drag-and-drop stays out of Linux programs that never call lnv_platform_start_drag (KI-2408).
    "linux_drag_out": {
        "X11 outgoing drag motion": r"\b_?lnv_x11_handle_motion_\b",
        "X11 outgoing drag hit-test": r"\b_?lnv_x11_find_target_at_\b",
        "Wayland outgoing drag lazy sends": r"\b_?lnv_wl_drain_lazy_sends_\b",
    },
}
# What the bridges of iOS, macOS and Android share has no place in a program for Windows or Linux (RFC-0059 section 2).
APP_PARTS = {"what a screen reader stops at": r"\b_?lnv_a11y_(?:tree_init|stops|news|reached|number)_\b"}
ALL_PARTS = {"app": APP_PARTS, "linux_drag_out": {}, "ui_layout_only": {}, "ui_basic_only": {}, "layout": {}, "layout_binary": {}, "viewport3d": VIEWPORT3D_PARTS, "viewport3d_control": VIEWPORT3D_CONTROL_PARTS,
             "drawing": DRAWING_PARTS, "drawing_fills": DRAWING_FILLS_PARTS, "core": PARTS, "render2d": RENDER2D_PARTS, "ui": UI_PARTS, "image": IMAGE_PARTS}


def in_program(map_text):
    """The map without the lists of why files were opened and what was thrown away (GNU ld), or of what was stripped (ld64), and
    without the text of strings, which ld64 lists as well, and which is part of their names in Windows (??_C@...): a message may name a
    function that is not there. GNU ld calls the strings that several functions share by the name of one of them."""
    text = re.sub(r"\A.*^Memory Configuration$", "", map_text, flags=re.M | re.S)
    text = re.sub(r"^# Dead Stripped Symbols:.*", "", text, flags=re.M | re.S)
    text = re.sub(r"\?\?_C@\S+", "", text)
    text = re.sub(r"^ \.rodata\.\S+\.str\d+\.\d+$", "", text, flags=re.M)
    return re.sub(r"^.*\] literal string: .*$", "", text, flags=re.M)


def check(unused, used, parts=None):
    parts = PARTS if parts is None else parts
    errors = []
    for name, text in (("the program without them", unused), ("the program with them", used)):
        if not re.search(r"\b_?lnv_version\b", text):
            errors.append(f"{name}: lnv_version is not in the map; is this the right file?")
    without, with_all = in_program(unused), in_program(used)     # a map has some 15 MB
    for part, pattern in parts.items():
        found = re.search(pattern, without)
        if found:
            errors.append(f"{part}: '{found.group(0)}' is linked into a program that does not use it")
        if not re.search(pattern, with_all):
            errors.append(f"{part}: not found in the program that uses it; the check cannot see it")
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--of", choices=sorted(ALL_PARTS), default="core")
    ap.add_argument("--functions", type=int, choices=(0, 1), default=0, help="1: the build leaves out single functions")
    ap.add_argument("--unused-map", type=pathlib.Path, required=True)
    ap.add_argument("--used-map", type=pathlib.Path, required=True)
    a = ap.parse_args(argv)
    parts = {**ALL_PARTS[a.of], **(FUNCTION_PARTS.get(a.of, {}) if a.functions else {})}
    errors = check(a.unused_map.read_text(encoding="utf-8", errors="replace"), a.used_map.read_text(encoding="utf-8", errors="replace"), parts)
    for e in errors:
        print(f"check_unused_parts: {e}", file=sys.stderr)
    if not errors and not parts:
        print("check_unused_parts: this build does not leave out single functions, so there is nothing to see")
    elif not errors:
        print(f"check_unused_parts: {len(parts)} parts stay out of a program that does not use them")
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
