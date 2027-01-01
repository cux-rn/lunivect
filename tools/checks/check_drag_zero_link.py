#!/usr/bin/env python3
"""A program does not contain the code of what it does not use: drag and drop, the lazy clipboard (RFC-0040 §12, T5-REF-01), the
controls that choose dates (RFC-0041 §11, T5-PAR-07), the base of widgets that an application writes and what these ask the UI for
(RFC-0043 §13, T5-UI-11), how layouts get to know such widgets (T5-UI-12), and panels that dock (RFC-0023 §2.7, T5-UI-07).

Reads the link maps of MSVC and lld-link (/MAP), GNU ld and lld (-Wl,-Map) and Apple's linkers (-Wl,-map) and looks for
names. Those of ui_drag.c, ui_drop.c and ui_drag_draw.c all begin with lnv_uidrag_; the reader of file lists belongs to them.
CTest runs it over programs built with optimisation; with --expect-present over one that does use all of it, with
--reads-layouts over one that reads .lnvl: that checks the dates which are written in a layout.

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys

PARTS = {
    "drag and drop": r"lnv_uidrag_\w+|lnv_transfer_decode_uri_list_",
    "choosing dates": r"lnv_date_\w+|lnv_platform_date_style|lnv_dpat_\w+|lnv_uidate_\w+|lnv_wcal_\w+|lnv_wdtp_\w+|lnv_calendar_\w+",
    "choosing colors": r"lnv_wclr_\w+|lnv_wwell_\w+|lnv_color_picker_\w+",
    "choosing fonts": r"lnv_wfont_\w+|lnv_font_family_list_\w+",
    "scrolling in widgets of an application": r"lnv_uiarea_\w+|lnv_scroll_area_\w+|lnv_uiscroll_(?:follow|halt)_",
    "content that can be zoomed": r"lnv_uizoom_\w+",
    "panels that dock": r"lnv_wd[sd]_\w+|lnv_uiguide_\w+|lnv_dock_space_\w+",
    "what widgets of an application call": r"lnv_uicus_\w+|lnv_uisem_notify_states_|lnv_ui_(?:text_engine|fonts|time_ns|widget_user|[gs]et_clipboard_text)|"
                                           r"lnv_node_(?:content_scale|text_style|theme_token|invalidate_layout|semantics_changed|semantic_states_changed)|"
                                           r"lnv_widget_(?:set_timer|cancel_timer|append_internal)|lnv_key_mods_normalize",
}
# Parts of Platform (RFC-0040 §6 and §7) and of Layout (RFC-0043 §9): the program with --expect-present has only a UI, and need
# not have them.
NOT_IN_UI = {
    "the lazy clipboard": r"lnv_platform_clipboard_(?:set_offer|flush|read_async|cancel_read)|lnv_clip_(?:offer|reads?)_\w+|lnv_win32_clip_offer_\w+|lnv_x11co_\w+|lnv_x11_clip_offer_\w+|lnv_wlco_\w+|lnv_wl_clip_offer_\w+|lnv_wl_clip_aside_\w+",
    "receiving the drags of other programs": r"lnv_platform_set_drop_handler|lnv_w32i_\w+|lnv_x11i_\w+|lnv_x11_set_drop_handler_|lnv_wli_\w+|lnv_wl_set_drop_handler_",
    "HTML and files for other programs": r"lnv_clip_(?:html|files)_\w+",
    "widgets of an application in layouts": r"lnv_layout_schema_(?:create|write_json)|lnvl_app_schema_(?:init|add_\w+)|lnvl_schema_write_json",
    "reading and writing JSON": r"lnv_json_\w+|lnvl_widgets_\w+",
    # Every platform ends a drag that still runs when it goes: that is what lnv_w32d_shell_unbind_ is for.
    "giving a drag to the system": r"lnv_platform_start_drag|lnv_w32d_(?!shell_unbind_)\w+|lnv_app_drag_\w+",
}
# What the check of a date in a layout needs (lnvl_sema_values.c).
IN_LAYOUTS = {"lnv_date_time_parse", "lnv_date_is_valid", "lnv_date_days_in_month"}
UI = re.compile(r"(?<![A-Za-z0-9_])_?lnv_ui_create(?![A-Za-z0-9_])")


def linked_part(text):
    """The map without what the linker has thrown away: GNU ld and Apple's ld list that too. Apple's also shows the text of strings, such
    as an error message of the backends that names the function."""
    at = text.find("Linker script and memory map")
    if at >= 0:
        text = text[at:]
    at = text.find("# Dead Stripped Symbols:")
    return re.sub(r"\bliteral string: .*", "", text[:at] if at >= 0 else text)


def check(text, expect_present, reads_layouts=False):
    part = linked_part(text)
    if not UI.search(part):
        return ["lnv_ui_create is not in the map: this is not the map of a program with a UI"]
    errors = []
    for what, pattern in (PARTS if expect_present else {**PARTS, **NOT_IN_UI}).items():
        # After an "@" it is the text of a string constant of MSVC (??_C@_0DJ@...@lnv_...), such as an error message.
        names = sorted(set(re.findall(rf"(?<![A-Za-z0-9_@])_?({pattern})", part)))
        if reads_layouts:
            names = [n for n in names if n not in IN_LAYOUTS]
        if expect_present and not names:
            errors.append(f"no name of {what} is in the map of a program that uses it")
        if names and not expect_present:
            more = "" if len(names) <= 5 else f" and {len(names) - 5} more"
            errors.append(f"{what} is linked into a program that does not use it: {', '.join(names[:5])}{more}")
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check that parts are only linked into programs that use them")
    ap.add_argument("map", type=pathlib.Path)
    ap.add_argument("--expect-present", action="store_true")
    ap.add_argument("--reads-layouts", action="store_true")
    args = ap.parse_args(argv)
    try:
        text = args.map.read_text(encoding="utf-8", errors="replace")
    except OSError as e:
        print(f"check_drag_zero_link: {e}", file=sys.stderr)
        return 1
    errors = check(text, args.expect_present, args.reads_layouts)
    for e in errors:
        print(f"{args.map}: {e}", file=sys.stderr)
    if not errors:
        print(f"check_drag_zero_link OK: {args.map.name}")
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
