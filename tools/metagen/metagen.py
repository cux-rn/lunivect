#!/usr/bin/env python3
"""Lunivect metadata validator and code/schema/doc generator (T2-META-01, RFC-0011 §13).

Usage:
    python tools/metagen/metagen.py --out .
    python tools/metagen/metagen.py --out . --update-ids
    python tools/metagen/metagen.py --root DIR --out OUTDIR

Validates metadata/widgets/*.json and metadata/themes/*.json against metadata/metadata.schema.json
and metadata/theme.schema.json plus all RFC-0011 §13.3 semantic rules, enforces the append-only ID
registry (metadata/ids.json), and deterministically generates:
  - include/lunivect/ui_widgets.h
  - src/ui/generated/widget_tables.c
  - src/ui/generated/builtin_themes.c
  - schemas/widgets.schema.json, schemas/properties.schema.json, schemas/events.schema.json
  - schemas/api.schema.json (reusing tools/docs/api_reference.py header parsing)
  - docs/api/widgets/README.md and docs/api/widgets/<Name>.md
  - metadata/generated/ai_index.json (intermediate data for T2-AI-01)

Runtime code does NOT parse metadata JSON (RFC-0011 §6, §13.3).
SPDX-License-Identifier: MIT
"""
import argparse
import json
import math
import pathlib
import re
import struct
import sys

try:
    import jsonschema
except ImportError:
    jsonschema = None

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "docs"))
import api_reference  # noqa: E402


class MetagenError(Exception):
    """Raised on any schema, semantic, literal, or append-only ID violation."""


ANIMATABLE_TYPES = frozenset({
    "Float", "Color", "Length", "Thickness", "CornerRadii", "Size", "Point", "Transform2D", "Shadows", "Filters",
})
NUMERIC_TYPES = frozenset({"Int32", "Float"})
REF_TYPES = frozenset({"ImageRef", "NodeRef", "CommandRef"})
BUILTIN_STATES = (
    ("hover", "LNV_STATE_HOVER", 0x01),
    ("pressed", "LNV_STATE_PRESSED", 0x02),
    ("focused", "LNV_STATE_FOCUSED", 0x04),
    ("focusVisible", "LNV_STATE_FOCUS_VISIBLE", 0x08),
    ("disabled", "LNV_STATE_DISABLED", 0x10),
    ("checked", "LNV_STATE_CHECKED", 0x20),
    ("selected", "LNV_STATE_SELECTED", 0x40),
    ("invalid", "LNV_STATE_INVALID", 0x80),
    ("dropTarget", "LNV_STATE_DROP_TARGET", 0x100),
    ("dragged", "LNV_STATE_DRAGGED", 0x200),
)
BUILTIN_STATE_MAP = {name: (macro, bit) for name, macro, bit in BUILTIN_STATES}

EASING_PRESETS = {
    "linear": "LNV_EASE_LINEAR",
    "ease": "LNV_EASE_EASE",
    "easeIn": "LNV_EASE_EASE_IN",
    "easeOut": "LNV_EASE_EASE_OUT",
    "easeInOut": "LNV_EASE_EASE_IN_OUT",
    "standard": "LNV_EASE_STANDARD",
    "emphasized": "LNV_EASE_EMPHASIZED",
    "decelerate": "LNV_EASE_DECELERATE",
    "accelerate": "LNV_EASE_ACCELERATE",
}

VALUE_TYPE_C = {
    "Bool": "LNV_VALUE_BOOL",
    "Int32": "LNV_VALUE_INT32",
    "Float": "LNV_VALUE_FLOAT",
    "Length": "LNV_VALUE_LENGTH",
    "Color": "LNV_VALUE_COLOR",
    "String": "LNV_VALUE_STRING",
    "Enum": "LNV_VALUE_ENUM",
    "Flags": "LNV_VALUE_FLAGS",
    "Thickness": "LNV_VALUE_THICKNESS",
    "CornerRadii": "LNV_VALUE_CORNER_RADII",
    "Size": "LNV_VALUE_SIZE",
    "Point": "LNV_VALUE_POINT",
    "Transform2D": "LNV_VALUE_TRANSFORM",
    "ImageRef": "LNV_VALUE_IMAGE",
    "Brush": "LNV_VALUE_BRUSH",
    "Duration": "LNV_VALUE_DURATION",
    "Easing": "LNV_VALUE_EASING",
    "NodeRef": "LNV_VALUE_NODE",
    "CommandRef": "LNV_VALUE_COMMAND",
    "Tracks": "LNV_VALUE_TRACKS",
    "Shadows": "LNV_VALUE_SHADOWS",
    "Filters": "LNV_VALUE_FILTERS",
}

CONTENT_C = {
    "none": "LNV_CONTENT_NONE",
    "single": "LNV_CONTENT_SINGLE",
    "multiple": "LNV_CONTENT_MULTIPLE",
}

ROUTING_C = {
    "direct": "LNV_ROUTING_DIRECT",
    "bubble": "LNV_ROUTING_BUBBLE",
    "tunnelBubble": "LNV_ROUTING_TUNNEL_BUBBLE",
}

# As in the comments of include/lunivect/ui.h (tools/checks/check_repo.py, check 21).
ROUTING_TEXT = {
    "direct": "only the node itself",
    "bubble": "bubbles",
    "tunnelBubble": "preview, bubbles",
}

ROLE_C = {
    "generic": "LNV_ROLE_GENERIC",
    "group": "LNV_ROLE_GROUP",
    "window": "LNV_ROLE_WINDOW",
    "text": "LNV_ROLE_TEXT",
    "image": "LNV_ROLE_IMAGE",
    "button": "LNV_ROLE_BUTTON",
    "checkbox": "LNV_ROLE_CHECKBOX",
    "radio": "LNV_ROLE_RADIO",
    "switch": "LNV_ROLE_SWITCH",
    "slider": "LNV_ROLE_SLIDER",
    "progress": "LNV_ROLE_PROGRESS",
    "text_field": "LNV_ROLE_TEXT_FIELD",
    "scroll_view": "LNV_ROLE_SCROLL_VIEW",
    "tooltip": "LNV_ROLE_TOOLTIP",
    "link": "LNV_ROLE_LINK",
    "list": "LNV_ROLE_LIST",
    "canvas": "LNV_ROLE_CANVAS",
    "list_item": "LNV_ROLE_LIST_ITEM",
    "splitter": "LNV_ROLE_SPLITTER",
    "menu": "LNV_ROLE_MENU",
    "menu_item": "LNV_ROLE_MENU_ITEM",
    "separator": "LNV_ROLE_SEPARATOR",
    "dialog": "LNV_ROLE_DIALOG",
    "tab_list": "LNV_ROLE_TAB_LIST",
    "tab": "LNV_ROLE_TAB",
    "tab_panel": "LNV_ROLE_TAB_PANEL",
    "text_area": "LNV_ROLE_TEXT_AREA",
    "combo_box": "LNV_ROLE_COMBO_BOX",
    "toast": "LNV_ROLE_TOAST",
    "tree": "LNV_ROLE_TREE",
    "tree_item": "LNV_ROLE_TREE_ITEM",
    "table": "LNV_ROLE_TABLE",
    "table_row": "LNV_ROLE_TABLE_ROW",
    "table_cell": "LNV_ROLE_TABLE_CELL",
    "table_header": "LNV_ROLE_TABLE_HEADER",
    "dock_space": "LNV_ROLE_DOCK_SPACE",
    "graph": "LNV_ROLE_GRAPH",
    "spin_button": "LNV_ROLE_SPIN_BUTTON",
    "menu_bar": "LNV_ROLE_MENU_BAR",
    "tool_bar": "LNV_ROLE_TOOL_BAR",
    "status_bar": "LNV_ROLE_STATUS_BAR",
}

LENGTH_RE = re.compile(r"^([+-]?(?:\d+(?:\.\d+)?|\.\d+))(dp|px|%|em|\*)$")
COLOR_RE = re.compile(r"^#([0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$")
DURATION_RE = re.compile(r"^(\d+(?:\.\d+)?)(ms|s)$")
BEZIER_RE = re.compile(
    r"^cubic-bezier\(\s*([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*,\s*"
    r"([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*,\s*"
    r"([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*,\s*"
    r"([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*\)$"
)


def to_snake(name):
    """CamelCase / PascalCase / Dotted.name -> LOWER_SNAKE (or lower_snake). "3D" stays in one piece: Viewport3D -> viewport3d."""
    s = name.replace(".", "_")
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    s = re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", s)
    return s.lower()


def to_upper_snake(name):
    return to_snake(name).upper()


def event_macro_name(event_name):
    """onClick -> LNV_UI_EVENT_CLICK, onValueCommitted -> LNV_UI_EVENT_VALUE_COMMITTED."""
    stem = event_name[2:] if event_name.startswith("on") and len(event_name) > 2 else event_name
    return "LNV_UI_EVENT_" + to_upper_snake(stem)


def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(float(v))


def parse_color(v, ctx):
    if not isinstance(v, str) or not COLOR_RE.match(v):
        raise MetagenError(f"{ctx}: invalid Color literal {v!r} (expected #RRGGBB or #RRGGBBAA)")
    hex_str = v[1:]
    r = int(hex_str[0:2], 16)
    g = int(hex_str[2:4], 16)
    b = int(hex_str[4:6], 16)
    a = int(hex_str[6:8], 16) if len(hex_str) == 8 else 255
    return (r, g, b, a)


def parse_length(v, ctx):
    if is_num(v):
        return (float(v), "LNV_UNIT_DP")
    if isinstance(v, str):
        if v == "auto":
            return (0.0, "LNV_UNIT_AUTO")
        if v == "fill":
            return (1.0, "LNV_UNIT_FILL")
        m = LENGTH_RE.match(v)
        if m:
            num = float(m.group(1))
            if not math.isfinite(num):
                raise MetagenError(f"{ctx}: non-finite Length {v!r}")
            unit_map = {
                "dp": "LNV_UNIT_DP",
                "px": "LNV_UNIT_PX",
                "%": "LNV_UNIT_PERCENT",
                "em": "LNV_UNIT_EM",
                "*": "LNV_UNIT_FILL",
            }
            return (num, unit_map[m.group(2)])
    raise MetagenError(f"{ctx}: invalid Length literal {v!r}")


def parse_quad(v, ctx, kind):
    if is_num(v):
        f = float(v)
        return (f, f, f, f)
    if isinstance(v, list) and len(v) == 4 and all(is_num(x) for x in v):
        return tuple(float(x) for x in v)
    raise MetagenError(f"{ctx}: invalid {kind} literal {v!r} (expected number or [a,b,c,d])")


def parse_vec2(v, ctx, kind):
    if isinstance(v, list) and len(v) == 2 and all(is_num(x) for x in v):
        return (float(v[0]), float(v[1]))
    raise MetagenError(f"{ctx}: invalid {kind} literal {v!r} (expected [x,y])")


def parse_transform(v, ctx):
    if isinstance(v, list) and len(v) == 6 and all(is_num(x) for x in v):
        return tuple(float(x) for x in v)
    raise MetagenError(f"{ctx}: invalid Transform2D literal {v!r} (expected [a,b,c,d,tx,ty])")


def parse_duration_ns(v, ctx):
    if isinstance(v, str):
        m = DURATION_RE.match(v)
        if m:
            num = float(m.group(1))
            if math.isfinite(num) and num >= 0.0:
                mult = 1_000_000.0 if m.group(2) == "ms" else 1_000_000_000.0
                return int(round(num * mult))
    raise MetagenError(f"{ctx}: invalid Duration literal {v!r} (expected '<num>ms' or '<num>s')")


def parse_easing(v, ctx):
    if isinstance(v, str):
        if v in EASING_PRESETS:
            return ("preset", EASING_PRESETS[v])
        m = BEZIER_RE.match(v)
        if m:
            x1, y1, x2, y2 = (float(m.group(i)) for i in range(1, 5))
            if all(math.isfinite(x) for x in (x1, y1, x2, y2)) and 0.0 <= x1 <= 1.0 and 0.0 <= x2 <= 1.0:
                return ("bezier", (x1, y1, x2, y2))
    raise MetagenError(f"{ctx}: invalid Easing literal {v!r}")


def parse_brush(v, ctx):
    if isinstance(v, str):
        return ("solid", parse_color(v, ctx))
    if isinstance(v, dict) and set(v.keys()) == {"linear", "stops"}:
        lin = v["linear"]
        stops = v["stops"]
        if not (isinstance(lin, list) and len(lin) == 2 and all(isinstance(p, list) and len(p) == 2 and all(is_num(c) for c in p) for p in lin)):
            raise MetagenError(f"{ctx}: Brush linear must be [[x0,y0],[x1,y1]]")
        if not (isinstance(stops, list) and len(stops) >= 2):
            raise MetagenError(f"{ctx}: Brush stops must have at least 2 stops")
        parsed_stops = []
        for s in stops:
            if not (isinstance(s, list) and len(s) == 2 and is_num(s[0])):
                raise MetagenError(f"{ctx}: invalid Brush stop {s!r}")
            off = float(s[0])
            if not (0.0 <= off <= 1.0):
                raise MetagenError(f"{ctx}: Brush stop offset {off} out of [0,1]")
            parsed_stops.append((off, parse_color(s[1], ctx)))
        return ("linear", ((float(lin[0][0]), float(lin[0][1])), (float(lin[1][0]), float(lin[1][1])), parsed_stops))
    raise MetagenError(f"{ctx}: invalid Brush literal {v!r}")


def parse_tracks(v, ctx):
    if not isinstance(v, str) or not v.strip():
        raise MetagenError(f"{ctx}: invalid Tracks literal {v!r}")
    out = []
    for tok in v.split():
        if tok == "auto":
            out.append((0.0, "LNV_UNIT_AUTO"))
        elif tok == "fill":
            out.append((1.0, "LNV_UNIT_FILL"))
        else:
            try:
                f = float(tok)
                if math.isfinite(f) and f >= 0.0:
                    out.append((f, "LNV_UNIT_DP"))
                    continue
            except ValueError:
                pass
            m = LENGTH_RE.match(tok)
            if m and m.group(2) in ("dp", "px", "*"):
                num = float(m.group(1))
                if math.isfinite(num) and num >= 0.0:
                    unit = {"dp": "LNV_UNIT_DP", "px": "LNV_UNIT_PX", "*": "LNV_UNIT_FILL"}[m.group(2)]
                    out.append((num, unit))
                    continue
            raise MetagenError(f"{ctx}: invalid Tracks token {tok!r}")
    return out


def _f32(v):
    return struct.unpack("<f", struct.pack("<f", v))[0]


def _list_item(item, ctx, spec):
    """Read one object of a Shadows/Filters list. `spec` maps a key to (kind, default); default None = required.
    Kinds: num, pos (>= 0), unit (0..1), u32, bool, color."""
    out = {}
    for key in item:
        if key != "type" and key not in spec:
            raise MetagenError(f"{ctx}: unknown key '{key}'")
    for key, (kind, default) in spec.items():
        if key not in item:
            if default is None:
                raise MetagenError(f"{ctx}: '{key}' is required")
            out[key] = default
            continue
        v = item[key]
        if kind == "bool":
            ok = isinstance(v, bool)
        elif kind == "u32":
            ok = isinstance(v, int) and not isinstance(v, bool) and 0 <= v <= 0xFFFFFFFF
        elif kind == "color":
            v, ok = parse_color(v, f"{ctx}.{key}"), True
        else:
            ok = is_num(v) and abs(float(v)) <= 3.4e38 and not (kind in ("pos", "unit") and v < 0) \
                 and not (kind == "unit" and v > 1)
            v = float(v) if ok else v
        if not ok:
            raise MetagenError(f"{ctx}: invalid value {v!r} for '{key}'")
        out[key] = v
    return out


SHADOW_KEYS = {
    "x": ("num", 0.0), "y": ("num", 0.0), "blur": ("pos", 0.0), "spread": ("num", 0.0),
    "color": ("color", None), "inset": ("bool", False),
}
_FILTER_SHADOW_KEYS = {
    "x": ("num", 0.0), "y": ("num", 0.0), "sigma": ("pos", 0.0), "spread": ("num", 0.0),
    "color": ("color", None), "intensity": ("pos", 1.0),
}
FILTER_KEYS = {
    "blur": {"sigma": ("pos", None)},
    "saturate": {"amount": ("pos", None)},
    "brightness": {"amount": ("pos", None)},
    "contrast": {"amount": ("pos", None)},
    "matrix": {},
    "dropShadow": _FILTER_SHADOW_KEYS,
    "innerShadow": _FILTER_SHADOW_KEYS,
    "outline": {"outer": ("pos", 0.0), "inner": ("pos", 0.0), "color": ("color", None)},
    "noise": {"amount": ("unit", None), "size": ("pos", 1.0), "seed": ("u32", 0), "color": ("bool", False)},
    "bloom": {"radius": ("pos", None), "intensity": ("pos", 1.0), "threshold": ("unit", 0.0), "softKnee": ("unit", 0.5),
              "tint": ("color", (255, 255, 255, 255))},
}
MAX_SHADOWS = 8
MAX_FILTERS = 16


def parse_shadows(v, ctx):
    """[{x, y, blur, spread, color, inset}, ...]: the first one lies on top (RFC-0029 §6.4.6)."""
    if not isinstance(v, list) or len(v) > MAX_SHADOWS or not all(isinstance(s, dict) for s in v):
        raise MetagenError(f"{ctx}: Shadows must be a list of at most {MAX_SHADOWS} objects")
    if any("type" in s for s in v):
        raise MetagenError(f"{ctx}: unknown key 'type'")
    return [_list_item(s, f"{ctx}[{i}]", SHADOW_KEYS) for i, s in enumerate(v)]


def parse_filters(v, ctx):
    """[{type, ...}, ...], applied in order (RFC-0029 §6.4.6)."""
    if not isinstance(v, list) or len(v) > MAX_FILTERS or not all(isinstance(f, dict) for f in v):
        raise MetagenError(f"{ctx}: Filters must be a list of at most {MAX_FILTERS} objects")
    out = []
    for i, f in enumerate(v):
        kind = f.get("type")
        fctx = f"{ctx}[{i}]"
        if not isinstance(kind, str) or kind not in FILTER_KEYS:
            raise MetagenError(f"{fctx}: unknown filter type {kind!r}")
        if kind == "matrix":
            m = f.get("m")
            if set(f) != {"type", "m"} or not isinstance(m, list) or len(m) != 20 or not all(is_num(x) for x in m):
                raise MetagenError(f"{fctx}: matrix needs 'm', a list of 20 numbers")
            out.append(("matrix", {"m": [_f32(x) for x in m]}))
            continue
        item = _list_item(f, fctx, FILTER_KEYS[kind])
        if kind in ("saturate", "brightness", "contrast"):
            # lnv_filter_saturate and lnv_filter_gain_offset, in the same single precision steps
            a = _f32(item["amount"])
            m = [0.0] * 20
            m[18] = 1.0
            for c in range(3):
                if kind == "saturate":
                    rest = _f32(1.0 - a)
                    for k, w in enumerate((0.213, 0.715, 0.072)):
                        m[c * 5 + k] = _f32(_f32(w) * rest)
                    m[c * 5 + c] = _f32(m[c * 5 + c] + a)
                else:
                    m[c * 5 + c] = a
                    m[c * 5 + 4] = _f32(0.5 - _f32(0.5 * a)) if kind == "contrast" else 0.0
            out.append(("matrix", {"m": m}))
        else:
            out.append((kind, item))
    return out


def validate_literal(ptype, value, ctx, values=None, min_v=None, max_v=None):
    """Validate and parse a typed literal per RFC-0011 §13.2."""
    if ptype == "Bool":
        if not isinstance(value, bool):
            raise MetagenError(f"{ctx}: Bool default must be true/false, got {value!r}")
        return value
    if ptype == "Int32":
        if not isinstance(value, int) or isinstance(value, bool):
            raise MetagenError(f"{ctx}: Int32 default must be an integer, got {value!r}")
        if value < -(1 << 31) or value > (1 << 31) - 1:
            raise MetagenError(f"{ctx}: Int32 default {value} out of 32-bit range")
        if min_v is not None and value < min_v:
            raise MetagenError(f"{ctx}: default {value} < min {min_v}")
        if max_v is not None and value > max_v:
            raise MetagenError(f"{ctx}: default {value} > max {max_v}")
        return value
    if ptype == "Float":
        if not is_num(value):
            raise MetagenError(f"{ctx}: Float default must be a finite number, got {value!r}")
        fv = float(value)
        if min_v is not None and fv < float(min_v):
            raise MetagenError(f"{ctx}: default {fv} < min {min_v}")
        if max_v is not None and fv > float(max_v):
            raise MetagenError(f"{ctx}: default {fv} > max {max_v}")
        return fv
    if ptype == "Length":
        return parse_length(value, ctx)
    if ptype == "Color":
        return parse_color(value, ctx)
    if ptype == "String":
        if not isinstance(value, str):
            raise MetagenError(f"{ctx}: String default must be a string, got {value!r}")
        return value
    if ptype == "Enum":
        if not values or not isinstance(value, str) or value not in values:
            raise MetagenError(f"{ctx}: Enum default {value!r} not in values {values!r}")
        return values.index(value)
    if ptype == "Flags":
        if not values or not isinstance(value, list):
            raise MetagenError(f"{ctx}: Flags default must be a list of flag names, got {value!r}")
        mask = 0
        for item in value:
            if not isinstance(item, str) or item not in values:
                raise MetagenError(f"{ctx}: Flags default item {item!r} not in values {values!r}")
            mask |= 1 << values.index(item)
        return mask
    if ptype == "Thickness":
        return parse_quad(value, ctx, "Thickness")
    if ptype == "CornerRadii":
        return parse_quad(value, ctx, "CornerRadii")
    if ptype == "Size":
        return parse_vec2(value, ctx, "Size")
    if ptype == "Point":
        return parse_vec2(value, ctx, "Point")
    if ptype == "Transform2D":
        return parse_transform(value, ctx)
    if ptype in REF_TYPES:
        if value is not None:
            raise MetagenError(f"{ctx}: {ptype} default must be null, got {value!r}")
        return None
    if ptype == "Brush":
        return parse_brush(value, ctx)
    if ptype == "Duration":
        return parse_duration_ns(value, ctx)
    if ptype == "Easing":
        return parse_easing(value, ctx)
    if ptype == "Tracks":
        return parse_tracks(value, ctx)
    if ptype == "Shadows":
        return parse_shadows(value, ctx)
    if ptype == "Filters":
        return parse_filters(value, ctx)
    raise MetagenError(f"{ctx}: unknown property type {ptype!r}")


PASCAL_RE = re.compile(r"^[A-Z][A-Za-z0-9]*$")
CAMEL_RE = re.compile(r"^[a-z][A-Za-z0-9]*$")
EVENT_NAME_RE = re.compile(r"^on[A-Z][A-Za-z0-9]*$")
VER_RE = re.compile(r"^[0-9]+\.[0-9]+$")
TOKEN_NAME_RE = re.compile(r"^[a-z][A-Za-z0-9._-]*$")
PROP_REF_RE = re.compile(r"^([A-Z][A-Za-z0-9]*\.)?[a-z][A-Za-z0-9]*$")
STYLE_CLASS_RE = re.compile(r"^[a-z][A-Za-z0-9_-]*$")

WIDGET_KEYS = frozenset({
    "name", "since", "stability", "category", "summary", "doc", "base", "abstract",
    "content", "focusable", "properties", "events", "states", "semantics", "studio", "examples",
})
WIDGET_REQUIRED = ("name", "since", "stability", "category", "summary", "content", "properties")
PROP_KEYS = frozenset({
    "name", "type", "default", "values", "min", "max", "affects",
    "inherits", "bindable", "animatable", "attached", "since", "deprecated", "doc",
})
EVENT_KEYS = frozenset({"name", "routing", "args", "doc"})
SEMANTICS_KEYS = frozenset({"role", "nameFrom", "valueFrom"})
STUDIO_KEYS = frozenset({"icon", "group", "defaultSize"})
AFFECTS_ENUM = frozenset({"measure", "arrange", "render", "semantics"})
STABILITY_ENUM = frozenset({"experimental", "stable", "deprecated"})
CATEGORY_ENUM = frozenset({"layout", "basic", "input", "display", "container", "advanced"})
THEME_KEYS = frozenset({"name", "builtin", "summary", "tokens", "densities", "rules"})
TOKEN_KEYS = frozenset({"name", "type", "value"})
RULE_KEYS = frozenset({"widget", "styleClass", "states", "setters"})
SETTER_KEYS = frozenset({"property", "value", "token", "transition", "easing"})
BUILTIN_THEMES_ENUM = frozenset({"light", "dark", "highContrast"})
DENSITY_KEYS = frozenset({"compact", "regular", "comfortable"})


def _check_keys(obj, allowed, required, ctx):
    if not isinstance(obj, dict):
        raise MetagenError(f"{ctx}: expected JSON object")
    unknown = sorted(set(obj.keys()) - allowed)
    if unknown:
        raise MetagenError(f"{ctx}: unknown field(s): {', '.join(unknown)}")
    for k in required:
        if k not in obj:
            raise MetagenError(f"{ctx}: missing required field '{k}'")


def validate_widget_structure(w, label):
    _check_keys(w, WIDGET_KEYS, WIDGET_REQUIRED, label)
    if not isinstance(w["name"], str) or not PASCAL_RE.match(w["name"]):
        raise MetagenError(f"{label}: invalid widget name {w['name']!r}")
    if not isinstance(w["since"], str) or not VER_RE.match(w["since"]):
        raise MetagenError(f"{label}: invalid 'since' version {w['since']!r}")
    if not isinstance(w["stability"], str) or w["stability"] not in STABILITY_ENUM:
        raise MetagenError(f"{label}: invalid stability {w['stability']!r}")
    if not isinstance(w["category"], str) or w["category"] not in CATEGORY_ENUM:
        raise MetagenError(f"{label}: invalid category {w['category']!r}")
    if not isinstance(w["summary"], str) or not (1 <= len(w["summary"]) <= 120):
        raise MetagenError(f"{label}: summary must be a non-empty string <= 120 chars")
    if "doc" in w and not isinstance(w["doc"], str):
        raise MetagenError(f"{label}: 'doc' must be a string")
    if "base" in w and w["base"] is not None:
        if not isinstance(w["base"], str) or not PASCAL_RE.match(w["base"]):
            raise MetagenError(f"{label}: invalid 'base' {w['base']!r}")
    for bfield in ("abstract", "focusable"):
        if bfield in w and not isinstance(w[bfield], bool):
            raise MetagenError(f"{label}: '{bfield}' must be boolean")
    if not isinstance(w["content"], str) or w["content"] not in CONTENT_C:
        raise MetagenError(f"{label}: invalid content {w['content']!r}")
    if not isinstance(w["properties"], list):
        raise MetagenError(f"{label}: 'properties' must be an array")
    for idx, p in enumerate(w["properties"]):
        pctx = f"{label}:properties[{idx}]"
        _check_keys(p, PROP_KEYS, ("name", "type", "default"), pctx)
        if not isinstance(p["name"], str) or not CAMEL_RE.match(p["name"]):
            raise MetagenError(f"{pctx}: invalid property name {p['name']!r}")
        if not isinstance(p["type"], str) or p["type"] not in VALUE_TYPE_C:
            raise MetagenError(f"{pctx}: unknown property type {p['type']!r}")
        if "values" in p:
            vals = p["values"]
            if not isinstance(vals, list) or not vals or any(not isinstance(x, str) or not CAMEL_RE.match(x) for x in vals):
                raise MetagenError(f"{pctx}: invalid 'values' array")
            if len(set(vals)) != len(vals):
                raise MetagenError(f"{pctx}: duplicate entries in 'values'")
        for nf in ("min", "max"):
            if nf in p and not is_num(p[nf]):
                raise MetagenError(f"{pctx}: '{nf}' must be a finite number")
        if "affects" in p:
            aff = p["affects"]
            if not isinstance(aff, list) or any(not isinstance(x, str) or x not in AFFECTS_ENUM for x in aff) or len(set(aff)) != len(aff):
                raise MetagenError(f"{pctx}: invalid 'affects' array")
        for bf in ("inherits", "bindable", "animatable", "attached"):
            if bf in p and not isinstance(p[bf], bool):
                raise MetagenError(f"{pctx}: '{bf}' must be boolean")
        if "since" in p and (not isinstance(p["since"], str) or not VER_RE.match(p["since"])):
            raise MetagenError(f"{pctx}: invalid 'since'")
        if "deprecated" in p and not isinstance(p["deprecated"], (bool, str)):
            raise MetagenError(f"{pctx}: invalid 'deprecated'")
        if "doc" in p and not isinstance(p["doc"], str):
            raise MetagenError(f"{pctx}: 'doc' must be a string")
    if "events" in w:
        if not isinstance(w["events"], list):
            raise MetagenError(f"{label}: 'events' must be an array")
        for idx, ev in enumerate(w["events"]):
            ectx = f"{label}:events[{idx}]"
            _check_keys(ev, EVENT_KEYS, ("name", "routing"), ectx)
            if not isinstance(ev["name"], str) or not EVENT_NAME_RE.match(ev["name"]):
                raise MetagenError(f"{ectx}: invalid event name {ev['name']!r}")
            if not isinstance(ev["routing"], str) or ev["routing"] not in ROUTING_C:
                raise MetagenError(f"{ectx}: invalid routing {ev['routing']!r}")
            if "args" in ev and ev["args"] is not None and not isinstance(ev["args"], str):
                raise MetagenError(f"{ectx}: 'args' must be string or null")
            if "doc" in ev and not isinstance(ev["doc"], str):
                raise MetagenError(f"{ectx}: 'doc' must be string")
    if "states" in w:
        st = w["states"]
        if not isinstance(st, list) or any(not isinstance(x, str) or not CAMEL_RE.match(x) for x in st) or len(set(st)) != len(st):
            raise MetagenError(f"{label}: invalid 'states' array")
    if "semantics" in w:
        sem = w["semantics"]
        _check_keys(sem, SEMANTICS_KEYS, (), f"{label}:semantics")
        if "role" in sem and (not isinstance(sem["role"], str) or sem["role"] not in ROLE_C):
            raise MetagenError(f"{label}:semantics: invalid role {sem['role']!r}")
        for f in ("nameFrom", "valueFrom"):
            if f in sem and (not isinstance(sem[f], str) or not CAMEL_RE.match(sem[f])):
                raise MetagenError(f"{label}:semantics: invalid {f}")
    if "studio" in w:
        st = w["studio"]
        _check_keys(st, STUDIO_KEYS, (), f"{label}:studio")
        for f in ("icon", "group"):
            if f in st and not isinstance(st[f], str):
                raise MetagenError(f"{label}:studio.{f}: must be string")
        if "defaultSize" in st:
            ds = st["defaultSize"]
            if not (isinstance(ds, list) and len(ds) == 2 and all(is_num(x) for x in ds)):
                raise MetagenError(f"{label}:studio.defaultSize: must be [w, h]")
    if "examples" in w:
        exs = w["examples"]
        if not isinstance(exs, list) or any(not isinstance(x, str) or not x for x in exs):
            raise MetagenError(f"{label}: 'examples' must be array of non-empty strings")


def validate_theme_structure(t, label):
    _check_keys(t, THEME_KEYS, ("name", "builtin", "tokens", "rules"), label)
    if not isinstance(t["name"], str) or not t["name"]:
        raise MetagenError(f"{label}: 'name' must be non-empty string")
    if not isinstance(t["builtin"], str) or t["builtin"] not in BUILTIN_THEMES_ENUM:
        raise MetagenError(f"{label}: invalid builtin {t['builtin']!r}")
    if "summary" in t and not isinstance(t["summary"], str):
        raise MetagenError(f"{label}: 'summary' must be string")
    if not isinstance(t["tokens"], list):
        raise MetagenError(f"{label}: 'tokens' must be array")
    for idx, tok in enumerate(t["tokens"]):
        tctx = f"{label}:tokens[{idx}]"
        _check_keys(tok, TOKEN_KEYS, ("name", "type", "value"), tctx)
        if not isinstance(tok["name"], str) or not TOKEN_NAME_RE.match(tok["name"]):
            raise MetagenError(f"{tctx}: invalid token name {tok['name']!r}")
        if not isinstance(tok["type"], str) or tok["type"] not in VALUE_TYPE_C or tok["type"] in REF_TYPES:
            raise MetagenError(f"{tctx}: invalid token type {tok['type']!r}")
    if "densities" in t:
        dens = t["densities"]
        _check_keys(dens, DENSITY_KEYS, (), f"{label}:densities")
        for dname, dlist in dens.items():
            if not isinstance(dlist, list):
                raise MetagenError(f"{label}:densities.{dname}: must be array")
            for idx, tok in enumerate(dlist):
                tctx = f"{label}:densities.{dname}[{idx}]"
                _check_keys(tok, TOKEN_KEYS, ("name", "type", "value"), tctx)
                if not isinstance(tok["name"], str) or not TOKEN_NAME_RE.match(tok["name"]):
                    raise MetagenError(f"{tctx}: invalid token name")
                if not isinstance(tok["type"], str) or tok["type"] not in VALUE_TYPE_C or tok["type"] in REF_TYPES:
                    raise MetagenError(f"{tctx}: invalid token type")
    if not isinstance(t["rules"], list):
        raise MetagenError(f"{label}: 'rules' must be array")
    for ridx, rule in enumerate(t["rules"]):
        rctx = f"{label}:rules[{ridx}]"
        _check_keys(rule, RULE_KEYS, ("setters",), rctx)
        if "widget" in rule and rule["widget"] is not None:
            if not isinstance(rule["widget"], str) or not PASCAL_RE.match(rule["widget"]):
                raise MetagenError(f"{rctx}: invalid widget {rule['widget']!r}")
        if "styleClass" in rule and rule["styleClass"] is not None:
            if not isinstance(rule["styleClass"], str) or not STYLE_CLASS_RE.match(rule["styleClass"]):
                raise MetagenError(f"{rctx}: invalid styleClass {rule['styleClass']!r}")
        if "states" in rule:
            sts = rule["states"]
            if not isinstance(sts, list) or any(not isinstance(s, str) for s in sts) or len(set(sts)) != len(sts):
                raise MetagenError(f"{rctx}: invalid 'states'")
        if not isinstance(rule["setters"], list) or not rule["setters"]:
            raise MetagenError(f"{rctx}: 'setters' must be non-empty array")
        for sidx, setter in enumerate(rule["setters"]):
            sctx = f"{rctx}.setters[{sidx}]"
            _check_keys(setter, SETTER_KEYS, ("property",), sctx)
            if not isinstance(setter["property"], str) or not PROP_REF_RE.match(setter["property"]):
                raise MetagenError(f"{sctx}: invalid property name {setter['property']!r}")
            if "token" in setter and (not isinstance(setter["token"], str) or not TOKEN_NAME_RE.match(setter["token"])):
                raise MetagenError(f"{sctx}: invalid token reference {setter['token']!r}")
            if "transition" in setter and not isinstance(setter["transition"], str):
                raise MetagenError(f"{sctx}: 'transition' must be string")
            if "easing" in setter and not isinstance(setter["easing"], str):
                raise MetagenError(f"{sctx}: 'easing' must be string")


_WARNED_NO_JSONSCHEMA = False


def load_json_checked(path, schema, label):
    global _WARNED_NO_JSONSCHEMA
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise MetagenError(f"{label}: unreadable JSON ({e})") from e
    if schema is not None:
        if jsonschema is not None:
            try:
                jsonschema.validate(data, schema)
            except jsonschema.ValidationError as e:
                loc = ".".join(str(p) for p in e.absolute_path) or "<root>"
                raise MetagenError(f"{label} ({loc}): schema error: {e.message}") from e
        elif not _WARNED_NO_JSONSCHEMA:
            _WARNED_NO_JSONSCHEMA = True
            print(
                "metagen: note: python 'jsonschema' is not installed; skipping JSON Schema validation "
                "(built-in structural and semantic checks still run)",
                file=sys.stderr,
            )
    return data


def check_ids_append_only(old_ids, new_ids):
    """Verify new_ids is strictly append-only vs old_ids (RFC-0011 §13.3)."""
    for section in ("widgets", "properties", "events", "custom_states"):
        old_sec = old_ids.get(section, {})
        new_sec = new_ids.get(section, {})
        for name, old_val in old_sec.items():
            if name not in new_sec:
                raise MetagenError(f"ids.json ({section}): '{name}' (id {old_val}) was deleted; IDs are append-only")
            if new_sec[name] != old_val:
                raise MetagenError(
                    f"ids.json ({section}): '{name}' changed id {old_val} -> {new_sec[name]}; IDs cannot be renumbered"
                )
        seen = {}
        for name, val in new_sec.items():
            if not isinstance(val, int) or isinstance(val, bool) or not (1 <= val <= 0xFFFF):
                raise MetagenError(f"ids.json ({section}): '{name}' has invalid id {val!r} (must be 1..65535)")
            if val in seen:
                raise MetagenError(f"ids.json ({section}): duplicate id {val} for '{seen[val]}' and '{name}'")
            seen[val] = name


# Core UI event IDs reserved in ui.h (1..255; RFC-0011 §7). Widget-specific events from metadata
# allocate from 0x0100 (256..65535); custom runtime events start at 0x10000.
CORE_EVENT_IDS = {
    "onClick": 14,
    "onScroll": 20,
    "onPinch": 27,
    "onRotate": 28,
    "onSwipe": 29,
    "onDragPrepare": 32,
    "onDragOver": 33,
    "onDragLeave": 34,
    "onDrop": 35,
    "onDragFinish": 36,
    "onMachineChanged": 37,
}
WIDGET_EVENT_ID_BASE = 256


def resolve_ids(ids_path, widget_names, prop_names, event_names, custom_state_names, update_ids):
    if ids_path.is_file():
        old_ids = load_json_checked(ids_path, None, str(ids_path.name))
        if not isinstance(old_ids, dict):
            raise MetagenError(f"{ids_path.name}: expected JSON object")
        for sec_name in ("widgets", "properties", "events", "custom_states"):
            if sec_name in old_ids and not isinstance(old_ids[sec_name], dict):
                raise MetagenError(f"{ids_path.name}: section '{sec_name}' must be a JSON object")
    else:
        old_ids = {"widgets": {}, "properties": {}, "events": {}, "custom_states": {}}
    new_ids = {
        "widgets": dict(old_ids.get("widgets", {})),
        "properties": dict(old_ids.get("properties", {})),
        "events": dict(old_ids.get("events", {})),
        "custom_states": dict(old_ids.get("custom_states", {})),
    }
    check_ids_append_only(old_ids, new_ids)

    missing = []
    for section, names in (
        ("widgets", widget_names),
        ("properties", prop_names),
        ("events", event_names),
        ("custom_states", custom_state_names),
    ):
        sec = new_ids[section]
        if section == "events":
            next_id = max([v for v in sec.values() if v >= WIDGET_EVENT_ID_BASE], default=WIDGET_EVENT_ID_BASE - 1) + 1
        else:
            next_id = max(sec.values(), default=0) + 1
        for name in names:
            if name not in sec:
                if not update_ids:
                    missing.append(f"{section}:{name}")
                elif section == "events" and name in CORE_EVENT_IDS:
                    sec[name] = CORE_EVENT_IDS[name]
                else:
                    if next_id > 0xFFFF:
                        raise MetagenError(f"ids.json ({section}): built-in ID space exhausted (> 65535)")
                    sec[name] = next_id
                    next_id += 1
    if missing:
        raise MetagenError(
            "metadata/ids.json is missing new entries (run with --update-ids): " + ", ".join(missing)
        )
    check_ids_append_only(old_ids, new_ids)
    return new_ids


REG_GROUP_NAMES = ("LNV_WIDGETS_LAYOUT", "LNV_WIDGETS_BASIC", "LNV_WIDGETS_EXTENDED", "LNV_WIDGETS_PRO")


def registration_groups(root):
    """{group: [widget, ...]}: what lnv_ui_register_layout_widgets and the other three register, read from their code, so that no
    list has to be kept up to date by hand. The comment of each LNV_WIDGETS_* in ui.h has to name the same widgets. {} without the
    code."""
    if not (root / "src" / "ui" / "ui_layout.c").is_file():
        return {}
    header = (root / "include" / "lunivect" / "ui.h").read_text(encoding="utf-8")
    groups = {}
    for group in REG_GROUP_NAMES:
        short = group[len("LNV_WIDGETS_"):].lower()
        code = root / "src" / "ui" / ("ui_layout.c" if short == "layout" else f"widgets/group_{short}.c")
        body = re.search(rf"^LnvResult lnv_ui_register_{short}_widgets\(.*?^}}", code.read_text(encoding="utf-8") if code.is_file() else "", re.M | re.S)
        if body is None:
            raise MetagenError(f"{code.name}: lnv_ui_register_{short}_widgets not found")
        groups[group] = ["".join(w.capitalize() for w in m.split("_")) for m in re.findall(r"\blnv_ui_register_widget_(\w+)", body.group(0))]
        doc = re.search(rf"^#define {group} \w+\s*/\* (.*?) \((\d+)[;)].*\*/$", header, re.M)
        if doc is None:
            raise MetagenError(f"ui.h: the comment of {group} does not have the form '/* Row, Column (2) */'")
        if doc.group(1).split(", ") != groups[group] or int(doc.group(2)) != len(groups[group]):
            raise MetagenError(f"ui.h: {group} registers {', '.join(groups[group])} ({len(groups[group])}), but its comment says "
                               f"{doc.group(1)} ({doc.group(2)})")
    return groups


def registration_of(model, wname):
    """What registers a widget, for the docs: a group, a function of its own, or nothing for those that are always there."""
    for group, names in model["reg_groups"].items():
        if wname in names:
            return f"`{group}`"
    return "—" if wname in ALWAYS_REGISTERED else f"`lnv_ui_register_widget_{to_snake(wname)}`"


def load_token_purposes(path, themes):
    """metadata/theme_tokens.json: {token: what to use it for}, one sentence for each token of the built-in themes."""
    purposes = load_json_checked(path, None, path.name) if path.is_file() else {}
    if not isinstance(purposes, dict):
        raise MetagenError(f"{path.name}: must be an object")
    types = {}
    for t in themes:
        for tok in t["tokens"]:
            if types.setdefault(tok["name"], tok["type"]) != tok["type"]:
                raise MetagenError(f"theme {t['name']!r}: token {tok['name']!r} has another type in another theme")
    for t in themes:
        missing = sorted(set(types) - {tok["name"] for tok in t["tokens"]})
        if missing:
            raise MetagenError(f"theme {t['name']!r} does not have the tokens {', '.join(missing)}, which another theme has")
    for name in types:
        if not isinstance(purposes.get(name), str) or not purposes[name].strip():
            raise MetagenError(f"{path.name}: say what the token {name!r} is for")
    for name in purposes:
        if name not in types:
            raise MetagenError(f"{path.name}: no theme has the token {name!r}")
    return purposes


def load_and_validate(root, update_ids=False):
    meta_dir = root / "metadata"
    widget_schema = load_json_checked(meta_dir / "metadata.schema.json", None, "metadata.schema.json")
    theme_schema = load_json_checked(meta_dir / "theme.schema.json", None, "theme.schema.json")

    widgets_dir = meta_dir / "widgets"
    widget_files = sorted(widgets_dir.glob("*.json"))
    if not widget_files:
        raise MetagenError(f"no widget metadata files found in {widgets_dir}")

    widgets = {}
    for wf in widget_files:
        w = load_json_checked(wf, widget_schema, wf.name)
        validate_widget_structure(w, wf.name)
        name = w["name"]
        if wf.stem != name:
            raise MetagenError(f"{wf.name}: widget name '{name}' does not match filename stem '{wf.stem}'")
        if name in widgets:
            raise MetagenError(f"{wf.name}: duplicate widget name '{name}'")
        # Check examples exist relative to repo root
        for ex in w.get("examples", []):
            if not (root / ex).is_file():
                raise MetagenError(f"{wf.name}: example file '{ex}' does not exist")
        widgets[name] = w

    # Resolve base classes and detect inheritance cycles
    for name, w in widgets.items():
        if name == "Node":
            if w.get("base") is not None:
                raise MetagenError("Node.json: Node must have base: null")
            w["_base"] = None
        else:
            base = w.get("base", "Control")
            if base is None:
                raise MetagenError(f"{name}.json: only Node may have base: null")
            if base not in widgets:
                raise MetagenError(f"{name}.json: unknown base class '{base}'")
            w["_base"] = base

    for name in widgets:
        visited = []
        cur = name
        while cur is not None:
            if cur in visited:
                cycle = " -> ".join(visited[visited.index(cur):] + [cur])
                raise MetagenError(f"inheritance cycle detected: {cycle}")
            visited.append(cur)
            cur = widgets[cur]["_base"]

    # Validate properties, events, states and cross-widget property consistency
    global_props = {}   # full_name -> canonical property dict (parsed)
    global_events = {}  # name -> event dict
    custom_states = set()

    for wname in sorted(widgets):
        w = widgets[wname]
        seen_props = set()
        seen_events = set()
        for prop in w["properties"]:
            pname = prop["name"]
            attached = bool(prop.get("attached", False))
            full_name = f"{wname}.{pname}" if attached else pname
            ctx = f"{wname}.{pname}"
            if full_name in seen_props:
                raise MetagenError(f"{wname}.json: duplicate property '{full_name}'")
            seen_props.add(full_name)

            ptype = prop["type"]
            values = prop.get("values")
            if ptype in ("Enum", "Flags"):
                if not values:
                    raise MetagenError(f"{ctx}: {ptype} property requires 'values'")
                if ptype == "Flags" and len(values) > 32:
                    raise MetagenError(f"{ctx}: Flags property has {len(values)} values (max 32)")
            elif values is not None:
                raise MetagenError(f"{ctx}: 'values' is only allowed for Enum or Flags")

            min_v = prop.get("min")
            max_v = prop.get("max")
            if (min_v is not None or max_v is not None) and ptype not in NUMERIC_TYPES:
                raise MetagenError(f"{ctx}: min/max is only allowed for numeric types (got {ptype})")
            if min_v is not None and max_v is not None and min_v > max_v:
                raise MetagenError(f"{ctx}: min ({min_v}) > max ({max_v})")

            if prop.get("animatable", False) and ptype not in ANIMATABLE_TYPES:
                raise MetagenError(f"{ctx}: type '{ptype}' does not support animatable: true (RFC-0011 §4.4)")

            parsed_default = validate_literal(ptype, prop["default"], ctx, values=values, min_v=min_v, max_v=max_v)
            prop["_full_name"] = full_name
            prop["_parsed_default"] = parsed_default

            if full_name in global_props:
                prev = global_props[full_name]
                if prev["type"] != ptype or prev.get("values") != values or bool(prev.get("attached", False)) != attached:
                    raise MetagenError(
                        f"{ctx}: property '{full_name}' conflicts with {prev['_owner']}: "
                        f"type/values/attached must match across widgets"
                    )
                prev["_owners"].append(wname)
            else:
                prop_copy = dict(prop)
                prop_copy["_owner"] = wname
                prop_copy["_owners"] = [wname]
                global_props[full_name] = prop_copy

        for ev in w.get("events", []):
            ename = ev["name"]
            if ename in seen_events:
                raise MetagenError(f"{wname}.json: duplicate event '{ename}'")
            seen_events.add(ename)
            if ename in global_events:
                if global_events[ename]["routing"] != ev["routing"]:
                    raise MetagenError(f"{wname}.{ename}: routing '{ev['routing']}' conflicts with earlier definition")
                global_events[ename]["_args_by_widget"][wname] = ev.get("args")
                if global_events[ename].get("args") is None and ev.get("args") is not None:
                    global_events[ename]["args"] = ev.get("args")
            else:
                ev_copy = dict(ev)
                ev_copy["_args_by_widget"] = {wname: ev.get("args")}
                global_events[ename] = ev_copy

        for st in w.get("states", []):
            if st not in BUILTIN_STATE_MAP:
                custom_states.add(st)

        sem = w.get("semantics") or {}
        for field in ("nameFrom", "valueFrom"):
            if field in sem:
                ref_prop = sem[field]
                # Walk inheritance chain to confirm property exists
                found = False
                cur = wname
                while cur is not None:
                    if any(p["name"] == ref_prop and not p.get("attached", False) for p in widgets[cur]["properties"]):
                        found = True
                        break
                    cur = widgets[cur]["_base"]
                if not found:
                    raise MetagenError(f"{wname}.json: semantics.{field} references unknown property '{ref_prop}'")

    # Load and validate themes
    themes_dir = meta_dir / "themes"
    themes = []
    if themes_dir.is_dir():
        for tf in sorted(themes_dir.glob("*.json")):
            t = load_json_checked(tf, theme_schema, tf.name)
            validate_theme_structure(t, tf.name)
            tok_map = {}
            for tok in t["tokens"]:
                tctx = f"{tf.name}:token:{tok['name']}"
                if tok["name"] in tok_map:
                    raise MetagenError(f"{tctx}: duplicate token name")
                tok["_parsed"] = validate_literal(tok["type"], tok["value"], tctx)
                tok_map[tok["name"]] = tok
            for dname, dtoks in (t.get("densities") or {}).items():
                for tok in dtoks:
                    tctx = f"{tf.name}:density:{dname}:{tok['name']}"
                    tok["_parsed"] = validate_literal(tok["type"], tok["value"], tctx)
            for ridx, rule in enumerate(t["rules"]):
                rw = rule.get("widget")
                if rw is not None and rw not in widgets:
                    raise MetagenError(f"{tf.name}:rule[{ridx}]: unknown widget '{rw}'")
                for st in rule.get("states", []):
                    if st not in BUILTIN_STATE_MAP:
                        raise MetagenError(f"{tf.name}:rule[{ridx}]: unknown state '{st}'")
                for sidx, setter in enumerate(rule["setters"]):
                    sctx = f"{tf.name}:rule[{ridx}].setters[{sidx}]"
                    prop_name = setter["property"]
                    if prop_name not in global_props:
                        raise MetagenError(f"{sctx}: unknown property '{prop_name}'")
                    gp = global_props[prop_name]
                    if ("token" in setter) == ("value" in setter):
                        raise MetagenError(f"{sctx}: setter must specify exactly one of 'token' or 'value'")
                    if "token" in setter:
                        if setter["token"] not in tok_map:
                            raise MetagenError(f"{sctx}: unknown token '{setter['token']}'")
                        tok_type = tok_map[setter["token"]]["type"]
                        if tok_type != gp["type"] and not (gp["type"] == "Brush" and tok_type == "Color"):
                            raise MetagenError(
                                f"{sctx}: token '{setter['token']}' has type {tok_type}, incompatible with property '{prop_name}' ({gp['type']})"
                            )
                    else:
                        setter["_parsed"] = validate_literal(
                            gp["type"], setter["value"], sctx,
                            values=gp.get("values"), min_v=gp.get("min"), max_v=gp.get("max"),
                        )
                    if "transition" in setter:
                        setter["_transition_ns"] = parse_duration_ns(setter["transition"], sctx)
                    else:
                        setter["_transition_ns"] = 0
                    if "easing" in setter:
                        setter["_easing"] = parse_easing(setter["easing"], sctx)
                    else:
                        setter["_easing"] = ("preset", "LNV_EASE_STANDARD")
            themes.append(t)

    # Topological order for widgets: inheritance depth ascending, then alphabetical by name
    def depth_of(wname):
        d = 0
        cur = widgets[wname]["_base"]
        while cur is not None:
            d += 1
            cur = widgets[cur]["_base"]
        return d

    ordered_widgets = sorted(widgets, key=lambda n: (depth_of(n), n))

    ids = resolve_ids(
        meta_dir / "ids.json",
        ordered_widgets,
        sorted(global_props),
        sorted(global_events),
        sorted(custom_states),
        update_ids=update_ids,
    )
    return {
        "widgets": widgets,
        "ordered_widgets": ordered_widgets,
        "properties": global_props,
        "events": global_events,
        "custom_states": sorted(custom_states),
        "themes": themes,
        "token_purposes": load_token_purposes(meta_dir / "theme_tokens.json", themes),
        "reg_groups": registration_groups(root),
        "ids": ids,
    }


# ==== C literal formatting helpers ==============================================================

def c_str(s):
    escaped = s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")
    return f'"{escaped}"'


def c_float(v):
    fv = float(v)
    if fv == int(fv) and abs(fv) < 1e7:
        return f"{fv:.1f}f"
    return f"{fv:.6g}f"


def c_list_decl(ptype, parsed, sym):
    """The static array behind a Shadows/Filters value, or None if it needs none."""
    if ptype not in ("Shadows", "Filters") or not parsed:
        return None

    def num(v):
        return f"{float(v):.9g}" + ("f" if any(ch in f"{float(v):.9g}" for ch in ".e") else ".0f")

    def rgba(c):
        return ", ".join(f"{x}u" for x in c)

    items = []
    for it in parsed:
        if ptype == "Shadows":
            items.append(
                f"{{ {{ {num(it['x'])}, {num(it['y'])} }}, {num(it['blur'])}, {num(it['spread'])}, "
                f"{{ {rgba(it['color'])} }}, {'LNV_UI_SHADOW_INSET' if it['inset'] else '0u'} }}"
            )
            continue
        kind, a = it
        if kind == "blur":
            items.append(f"LNV_FLT_BLUR_({num(a['sigma'])})")
        elif kind == "matrix":
            items.append("LNV_FLT_MATRIX_(" + ", ".join(num(x) for x in a["m"]) + ")")
        elif kind in ("dropShadow", "innerShadow"):
            ck = "LNV_FILTER_DROP_SHADOW" if kind == "dropShadow" else "LNV_FILTER_INNER_SHADOW"
            items.append(
                f"LNV_FLT_SHADOW_({ck}, {num(a['x'])}, {num(a['y'])}, {num(a['sigma'])}, {num(a['spread'])}, "
                f"{rgba(a['color'])}, {num(a['intensity'])})"
            )
        elif kind == "outline":
            items.append(f"LNV_FLT_OUTLINE_({num(a['outer'])}, {num(a['inner'])}, {rgba(a['color'])})")
        elif kind == "bloom":
            items.append(
                f"LNV_FLT_BLOOM_({num(a['radius'])}, {num(a['intensity'])}, {num(a['threshold'])}, {num(a['softKnee'])}, "
                f"{rgba(a['tint'])})"
            )
        else:
            items.append(
                f"LNV_FLT_NOISE_({num(a['amount'])}, {num(a['size'])}, {a['seed']}u, "
                f"{'LNV_FILTER_NOISE_COLOR' if a['color'] else '0u'})"
            )
    ctype = "LnvUiShadow" if ptype == "Shadows" else "LnvFilterOp"
    return f"static const {ctype} {sym}[] = {{\n    " + ",\n    ".join(items) + "\n};"


def c_value_expr(ptype, parsed, str_raw=None, tracks_sym=None, stops_sym=None, list_sym=None):
    """Render a C17/C++17-compatible LnvValue initializer expression via helper macros."""
    if ptype == "Bool":
        return f"LNV_VAL_BOOL_({'true' if parsed else 'false'})"
    if ptype == "Int32":
        return f"LNV_VAL_INT32_({parsed})"
    if ptype == "Float":
        return f"LNV_VAL_FLOAT_({c_float(parsed)})"
    if ptype == "Length":
        return f"LNV_VAL_LENGTH_({c_float(parsed[0])}, {parsed[1]})"
    if ptype == "Color":
        r, g, b, a = parsed
        return f"LNV_VAL_COLOR_({r}u, {g}u, {b}u, {a}u)"
    if ptype == "String":
        raw = parsed if str_raw is None else str_raw
        return f"LNV_VAL_STR_({c_str(raw)}, {len(raw.encode('utf-8'))}u)"
    if ptype == "Enum":
        return f"LNV_VAL_ENUM_({parsed}u)"
    if ptype == "Flags":
        return f"LNV_VAL_FLAGS_({parsed}u)"
    if ptype == "Thickness":
        return f"LNV_VAL_THICK_({c_float(parsed[0])}, {c_float(parsed[1])}, {c_float(parsed[2])}, {c_float(parsed[3])})"
    if ptype == "CornerRadii":
        return f"LNV_VAL_RADII_({c_float(parsed[0])}, {c_float(parsed[1])}, {c_float(parsed[2])}, {c_float(parsed[3])})"
    if ptype == "Size":
        return f"LNV_VAL_SIZE_({c_float(parsed[0])}, {c_float(parsed[1])})"
    if ptype == "Point":
        return f"LNV_VAL_POINT_({c_float(parsed[0])}, {c_float(parsed[1])})"
    if ptype == "Transform2D":
        return "LNV_VAL_XFORM_(" + ", ".join(c_float(x) for x in parsed) + ")"
    if ptype in REF_TYPES:
        return f"LNV_VAL_NONE_({VALUE_TYPE_C[ptype]})"
    if ptype == "Brush":
        if parsed[0] == "solid":
            r, g, b, a = parsed[1]
            return f"LNV_VAL_BRUSH_SOLID_({r}u, {g}u, {b}u, {a}u)"
        p0, p1, stops = parsed[1]
        return (
            f"LNV_VAL_BRUSH_LINEAR_({c_float(p0[0])}, {c_float(p0[1])}, "
            f"{c_float(p1[0])}, {c_float(p1[1])}, {stops_sym}, {len(stops)}u)"
        )
    if ptype == "Duration":
        return f"LNV_VAL_DURATION_({parsed}LL)"
    if ptype == "Easing":
        if parsed[0] == "preset":
            return f"LNV_VAL_EASING_PRESET_({parsed[1]})"
        x1, y1, x2, y2 = parsed[1]
        return f"LNV_VAL_EASING_BEZIER_({c_float(x1)}, {c_float(y1)}, {c_float(x2)}, {c_float(y2)})"
    if ptype == "Tracks":
        return f"LNV_VAL_TRACKS_({tracks_sym}, {len(parsed)}u)"
    if ptype in ("Shadows", "Filters"):
        return f"LNV_VAL_{ptype.upper()}_({list_sym if parsed else 'NULL'}, {len(parsed)}u)"
    raise MetagenError(f"cannot emit C value for {ptype}")


VALUE_HELPER_MACROS = """/* C17 & C++17 static LnvValue initializer helpers (metagen generated). */
#ifndef LNV_META_VAL_HELPERS_DEFINED
#define LNV_META_VAL_HELPERS_DEFINED
#if defined(__cplusplus)
static inline LnvValue lnv_mval_none_(LnvValueType t) { LnvValue r = {}; r.type = t; return r; }
static inline LnvValue lnv_mval_bool_(bool v) { LnvValue r = {}; r.type = LNV_VALUE_BOOL; r.u.b = v; return r; }
static inline LnvValue lnv_mval_int32_(int32_t v) { LnvValue r = {}; r.type = LNV_VALUE_INT32; r.u.i = v; return r; }
static inline LnvValue lnv_mval_float_(float v) { LnvValue r = {}; r.type = LNV_VALUE_FLOAT; r.u.f = v; return r; }
static inline LnvValue lnv_mval_length_(float v, LnvLengthUnit u) { LnvValue r = {}; r.type = LNV_VALUE_LENGTH; r.u.length = { v, u }; return r; }
static inline LnvValue lnv_mval_color_(uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) { LnvValue r = {}; r.type = LNV_VALUE_COLOR; r.u.color = { cr, cg, cb, ca }; return r; }
static inline LnvValue lnv_mval_str_(const char *s, size_t n) { LnvValue r = {}; r.type = LNV_VALUE_STRING; r.u.str.ptr = s; r.u.str.len = n; return r; }
static inline LnvValue lnv_mval_enum_(uint32_t v) { LnvValue r = {}; r.type = LNV_VALUE_ENUM; r.u.bits = v; return r; }
static inline LnvValue lnv_mval_flags_(uint32_t v) { LnvValue r = {}; r.type = LNV_VALUE_FLAGS; r.u.bits = v; return r; }
static inline LnvValue lnv_mval_thick_(float l, float t, float ri, float b) { LnvValue r = {}; r.type = LNV_VALUE_THICKNESS; r.u.thickness = { l, t, ri, b }; return r; }
static inline LnvValue lnv_mval_radii_(float tl, float tr, float br, float bl) { LnvValue r = {}; r.type = LNV_VALUE_CORNER_RADII; r.u.radii = { tl, tr, br, bl }; return r; }
static inline LnvValue lnv_mval_size_(float x, float y) { LnvValue r = {}; r.type = LNV_VALUE_SIZE; r.u.vec2 = { x, y }; return r; }
static inline LnvValue lnv_mval_point_(float x, float y) { LnvValue r = {}; r.type = LNV_VALUE_POINT; r.u.vec2 = { x, y }; return r; }
static inline LnvValue lnv_mval_xform_(float a, float b, float c, float d, float tx, float ty) {
    LnvValue r = {}; r.type = LNV_VALUE_TRANSFORM;
    r.u.transform = { { a, b, 0.0f, c, d, 0.0f, tx, ty, 1.0f } };
    return r;
}
static inline LnvValue lnv_mval_brush_solid_(uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    LnvValue r = {}; r.type = LNV_VALUE_BRUSH;
    r.u.brush = { LNV_PAINT_SOLID, { cr, cg, cb, ca }, { 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 0.0f, NULL, 0u, LNV_GRADIENT_PAD };
    return r;
}
static inline LnvValue lnv_mval_brush_linear_(float x0, float y0, float x1, float y1, const LnvGradientStop *st, uint32_t cnt) {
    LnvValue r = {}; r.type = LNV_VALUE_BRUSH;
    r.u.brush = { LNV_PAINT_LINEAR_GRADIENT, { 0u, 0u, 0u, 0u }, { x0, y0 }, { x1, y1 }, 0.0f, 0.0f, st, cnt, LNV_GRADIENT_PAD };
    return r;
}
static inline LnvValue lnv_mval_duration_(int64_t ns) { LnvValue r = {}; r.type = LNV_VALUE_DURATION; r.u.duration_ns = ns; return r; }
static inline LnvValue lnv_mval_easing_preset_(LnvEaseKind p) {
    LnvValue r = {}; r.type = LNV_VALUE_EASING;
    r.u.easing = { p, 0.0f, 0.0f, 0.0f, 0.0f, 0u, LNV_STEP_JUMP_END };
    return r;
}
static inline LnvValue lnv_mval_easing_bezier_(float x1, float y1, float x2, float y2) {
    LnvValue r = {}; r.type = LNV_VALUE_EASING;
    r.u.easing = { LNV_EASE_CUBIC_BEZIER, x1, y1, x2, y2, 0u, LNV_STEP_JUMP_END };
    return r;
}
static inline LnvValue lnv_mval_tracks_(const LnvGridTrack *arr, uint32_t cnt) {
    LnvValue r = {}; r.type = LNV_VALUE_TRACKS; r.u.tracks.items = arr; r.u.tracks.count = cnt; return r;
}
static inline LnvValue lnv_mval_shadows_(const LnvUiShadow *arr, uint32_t cnt) {
    LnvValue r = {}; r.type = LNV_VALUE_SHADOWS; r.u.shadows.items = arr; r.u.shadows.count = cnt; return r;
}
static inline LnvValue lnv_mval_filters_(const LnvFilterOp *arr, uint32_t cnt) {
    LnvValue r = {}; r.type = LNV_VALUE_FILTERS; r.u.filters.items = arr; r.u.filters.count = cnt; return r;
}
static inline LnvFilterOp lnv_mflt_blur_(float s) {
    LnvFilterOp r = {}; r.kind = LNV_FILTER_GAUSSIAN_BLUR; r.u.blur = { s, s, LNV_FILTER_TILE_DECAL }; return r;
}
static inline LnvFilterOp lnv_mflt_shadow_(LnvFilterKind k, float x, float y, float s, float sp, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca, float in) {
    LnvFilterOp r = {}; r.kind = k; r.u.shadow = { { x, y }, s, sp, { cr, cg, cb, ca }, in, 0u }; return r;
}
static inline LnvFilterOp lnv_mflt_matrix_(LnvFilterColorMatrix m) {
    LnvFilterOp r = {}; r.kind = LNV_FILTER_COLOR_MATRIX; r.u.matrix = m; return r;
}
static inline LnvFilterOp lnv_mflt_outline_(float o, float i, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    LnvFilterOp r = {}; r.kind = LNV_FILTER_OUTLINE; r.u.outline = { o, i, { cr, cg, cb, ca }, 0u, lnv_filter_outline_code }; return r;
}
static inline LnvFilterOp lnv_mflt_noise_(float a, float s, uint32_t seed, uint32_t fl) {
    LnvFilterOp r = {}; r.kind = LNV_FILTER_NOISE; r.u.noise = { a, s, seed, fl }; return r;
}
static inline LnvFilterOp lnv_mflt_bloom_(float ra, float in, float th, float kn, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    LnvFilterOp r = {}; r.kind = LNV_FILTER_BLOOM; r.u.bloom = { ra, in, th, kn, { cr, cg, cb, ca }, 0u, lnv_filter_bloom_code }; return r;
}
#define LNV_VAL_NONE_(t_) lnv_mval_none_(t_)
#define LNV_VAL_BOOL_(v_) lnv_mval_bool_(v_)
#define LNV_VAL_INT32_(v_) lnv_mval_int32_(v_)
#define LNV_VAL_FLOAT_(v_) lnv_mval_float_(v_)
#define LNV_VAL_LENGTH_(v_, u_) lnv_mval_length_((v_), (u_))
#define LNV_VAL_COLOR_(r_, g_, b_, a_) lnv_mval_color_((r_), (g_), (b_), (a_))
#define LNV_VAL_STR_(s_, n_) lnv_mval_str_((s_), (n_))
#define LNV_VAL_ENUM_(v_) lnv_mval_enum_(v_)
#define LNV_VAL_FLAGS_(v_) lnv_mval_flags_(v_)
#define LNV_VAL_THICK_(l_, t_, r_, b_) lnv_mval_thick_((l_), (t_), (r_), (b_))
#define LNV_VAL_RADII_(tl_, tr_, br_, bl_) lnv_mval_radii_((tl_), (tr_), (br_), (bl_))
#define LNV_VAL_SIZE_(x_, y_) lnv_mval_size_((x_), (y_))
#define LNV_VAL_POINT_(x_, y_) lnv_mval_point_((x_), (y_))
#define LNV_VAL_XFORM_(a_, b_, c_, d_, tx_, ty_) lnv_mval_xform_((a_), (b_), (c_), (d_), (tx_), (ty_))
#define LNV_VAL_BRUSH_SOLID_(r_, g_, b_, a_) lnv_mval_brush_solid_((r_), (g_), (b_), (a_))
#define LNV_VAL_BRUSH_LINEAR_(x0_, y0_, x1_, y1_, st_, cnt_) lnv_mval_brush_linear_((x0_), (y0_), (x1_), (y1_), (st_), (cnt_))
#define LNV_VAL_DURATION_(ns_) lnv_mval_duration_(ns_)
#define LNV_VAL_EASING_PRESET_(p_) lnv_mval_easing_preset_(p_)
#define LNV_VAL_EASING_BEZIER_(x1_, y1_, x2_, y2_) lnv_mval_easing_bezier_((x1_), (y1_), (x2_), (y2_))
#define LNV_VAL_TRACKS_(arr_, cnt_) lnv_mval_tracks_((arr_), (cnt_))
#define LNV_VAL_SHADOWS_(arr_, cnt_) lnv_mval_shadows_((arr_), (cnt_))
#define LNV_VAL_FILTERS_(arr_, cnt_) lnv_mval_filters_((arr_), (cnt_))
#define LNV_FLT_BLUR_(s_) lnv_mflt_blur_(s_)
#define LNV_FLT_SHADOW_(k_, x_, y_, s_, sp_, r_, g_, b_, a_, in_) lnv_mflt_shadow_((k_), (x_), (y_), (s_), (sp_), (r_), (g_), (b_), (a_), (in_))
#define LNV_FLT_MATRIX_(...) lnv_mflt_matrix_(LnvFilterColorMatrix{ { __VA_ARGS__ } })
#define LNV_FLT_OUTLINE_(o_, i_, r_, g_, b_, a_) lnv_mflt_outline_((o_), (i_), (r_), (g_), (b_), (a_))
#define LNV_FLT_NOISE_(a_, s_, seed_, f_) lnv_mflt_noise_((a_), (s_), (seed_), (f_))
#define LNV_FLT_BLOOM_(ra_, in_, th_, kn_, r_, g_, b_, a_) lnv_mflt_bloom_((ra_), (in_), (th_), (kn_), (r_), (g_), (b_), (a_))
#else
#define LNV_VAL_NONE_(t_) { (t_), { false } }
#define LNV_VAL_BOOL_(v_) { LNV_VALUE_BOOL, { .b = (v_) } }
#define LNV_VAL_INT32_(v_) { LNV_VALUE_INT32, { .i = (v_) } }
#define LNV_VAL_FLOAT_(v_) { LNV_VALUE_FLOAT, { .f = (v_) } }
#define LNV_VAL_LENGTH_(v_, u_) { LNV_VALUE_LENGTH, { .length = { (v_), (u_) } } }
#define LNV_VAL_COLOR_(r_, g_, b_, a_) { LNV_VALUE_COLOR, { .color = { (r_), (g_), (b_), (a_) } } }
#define LNV_VAL_STR_(s_, n_) { LNV_VALUE_STRING, { .str = { (s_), (n_) } } }
#define LNV_VAL_ENUM_(v_) { LNV_VALUE_ENUM, { .bits = (v_) } }
#define LNV_VAL_FLAGS_(v_) { LNV_VALUE_FLAGS, { .bits = (v_) } }
#define LNV_VAL_THICK_(l_, t_, r_, b_) { LNV_VALUE_THICKNESS, { .thickness = { (l_), (t_), (r_), (b_) } } }
#define LNV_VAL_RADII_(tl_, tr_, br_, bl_) { LNV_VALUE_CORNER_RADII, { .radii = { (tl_), (tr_), (br_), (bl_) } } }
#define LNV_VAL_SIZE_(x_, y_) { LNV_VALUE_SIZE, { .vec2 = { (x_), (y_) } } }
#define LNV_VAL_POINT_(x_, y_) { LNV_VALUE_POINT, { .vec2 = { (x_), (y_) } } }
#define LNV_VAL_XFORM_(a_, b_, c_, d_, tx_, ty_) \\
    { LNV_VALUE_TRANSFORM, { .transform = { { (a_), (b_), 0.0f, (c_), (d_), 0.0f, (tx_), (ty_), 1.0f } } } }
#define LNV_VAL_BRUSH_SOLID_(r_, g_, b_, a_) \\
    { LNV_VALUE_BRUSH, { .brush = { LNV_PAINT_SOLID, { (r_), (g_), (b_), (a_) }, { 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 0.0f, NULL, 0u, LNV_GRADIENT_PAD } } }
#define LNV_VAL_BRUSH_LINEAR_(x0_, y0_, x1_, y1_, st_, cnt_) \\
    { LNV_VALUE_BRUSH, { .brush = { LNV_PAINT_LINEAR_GRADIENT, { 0u, 0u, 0u, 0u }, { (x0_), (y0_) }, { (x1_), (y1_) }, 0.0f, 0.0f, (st_), (cnt_), LNV_GRADIENT_PAD } } }
#define LNV_VAL_DURATION_(ns_) { LNV_VALUE_DURATION, { .duration_ns = (ns_) } }
#define LNV_VAL_EASING_PRESET_(p_) \\
    { LNV_VALUE_EASING, { .easing = { (p_), 0.0f, 0.0f, 0.0f, 0.0f, 0u, LNV_STEP_JUMP_END } } }
#define LNV_VAL_EASING_BEZIER_(x1_, y1_, x2_, y2_) \\
    { LNV_VALUE_EASING, { .easing = { LNV_EASE_CUBIC_BEZIER, (x1_), (y1_), (x2_), (y2_), 0u, LNV_STEP_JUMP_END } } }
#define LNV_VAL_TRACKS_(arr_, cnt_) { LNV_VALUE_TRACKS, { .tracks = { (arr_), (cnt_) } } }
#define LNV_VAL_SHADOWS_(arr_, cnt_) { LNV_VALUE_SHADOWS, { .shadows = { (arr_), (cnt_) } } }
#define LNV_VAL_FILTERS_(arr_, cnt_) { LNV_VALUE_FILTERS, { .filters = { (arr_), (cnt_) } } }
#define LNV_FLT_BLUR_(s_) { LNV_FILTER_GAUSSIAN_BLUR, 0u, { .blur = { (s_), (s_), LNV_FILTER_TILE_DECAL } } }
#define LNV_FLT_SHADOW_(k_, x_, y_, s_, sp_, r_, g_, b_, a_, in_) \\
    { (k_), 0u, { .shadow = { { (x_), (y_) }, (s_), (sp_), { (r_), (g_), (b_), (a_) }, (in_), 0u } } }
#define LNV_FLT_MATRIX_(...) { LNV_FILTER_COLOR_MATRIX, 0u, { .matrix = { { __VA_ARGS__ } } } }
#define LNV_FLT_OUTLINE_(o_, i_, r_, g_, b_, a_) \\
    { LNV_FILTER_OUTLINE, 0u, { .outline = { (o_), (i_), { (r_), (g_), (b_), (a_) }, 0u, lnv_filter_outline_code } } }
#define LNV_FLT_NOISE_(a_, s_, seed_, f_) { LNV_FILTER_NOISE, 0u, { .noise = { (a_), (s_), (seed_), (f_) } } }
#define LNV_FLT_BLOOM_(ra_, in_, th_, kn_, r_, g_, b_, a_) \\
    { LNV_FILTER_BLOOM, 0u, { .bloom = { (ra_), (in_), (th_), (kn_), { (r_), (g_), (b_), (a_) }, 0u, lnv_filter_bloom_code } } }
#endif
#endif /* LNV_META_VAL_HELPERS_DEFINED */
"""


# As in src/ui/ui_internal.h, which checks it against LnvWidgetClassDesc.
META_CLASS_DESC = """\
#ifndef LNV_META_CLASS_DESC_DEFINED_
#define LNV_META_CLASS_DESC_DEFINED_
/* The beginning of LnvWidgetClassDesc, up to `flags`: what the built-in widgets need. */
typedef struct LnvMetaClassDesc_ {
    uint32_t size;
    const char *name;
    const char *base;
    LnvWidgetContent content;
    const LnvPropertyDesc *properties;
    uint32_t property_count;
    const LnvEventDesc *events;
    uint32_t event_count;
    uint32_t states;
    uint32_t semantic_role;
    bool focusable;
    const LnvWidgetCallbacks *callbacks;
    size_t state_size, state_align;
} LnvMetaClassDesc_;
#endif
"""


# ==== Generators ================================================================================

ALWAYS_REGISTERED = ("Node", "Control", "Root")

# Enum properties whose ordinals match an existing public C enum; reuse those constants directly
# instead of generating duplicate LNV_PROP_<NAME>_<VALUE> macros (one concept = one constant set).
ENUM_PROP_REUSED_C_TYPES = {
    "accessibleLiveRegion": "LnvLiveRegion",
    "cursor": "LnvSystemCursor",
    "direction": "LnvTextDirection",
    "fontStyle": "LnvFontStyle",
    "sampling": "LnvCanvasSampling",
    "severity": "LnvToastSeverity (ui_pro.h)",
    "textAlign": "LnvTextAlign",
    "textDecorationStyle": "LnvTextDecorationStyle",
    "textOverflow": "LnvTextOverflow",
    "textWrap": "LnvTextWrap",
    "windowChrome": "LnvWindowHit",
}


def gen_ui_widgets_h(model):
    ids = model["ids"]
    lines = [
        "/*",
        " * Lunivect UI - generated built-in widget, property, and event IDs (RFC-0011 §13.3).",
        " * Generated by tools/metagen/metagen.py from metadata/widgets/; do not edit.",
        " * SPDX-License-Identifier: MIT",
        " *",
        " * @stability stable (per-widget registration follows each widget's metadata stability)",
        " */",
        "#ifndef LUNIVECT_UI_WIDGETS_H",
        "#define LUNIVECT_UI_WIDGETS_H",
        "",
        '#include "lunivect/core/base.h"',
        "",
        "LNV_EXTERN_C_BEGIN",
        "",
        "typedef struct LnvUi LnvUi;",
        "",
        "/* ==== Built-in widget class IDs ============================================================= */",
        "",
    ]
    for name in sorted(ids["widgets"], key=lambda k: ids["widgets"][k]):
        lines.append(f"#define LNV_WIDGET_{to_upper_snake(name)} {ids['widgets'][name]}u")
    lines += [
        "",
        "/* ==== Built-in property IDs ================================================================ */",
        "",
    ]
    for name in sorted(ids["properties"], key=lambda k: ids["properties"][k]):
        p = model["properties"].get(name)
        comment = " /* Unused · no widget has it; the number stays taken */"
        if p is not None:
            owners = ", ".join(sorted(set(p.get("_owners") or [p["_owner"]])))
            reused = ENUM_PROP_REUSED_C_TYPES.get(name)
            if reused:
                comment = f" /* {p['type']} · {owners}; values: {reused} */"
            else:
                comment = f" /* {p['type']} · {owners} */"
        lines.append(f"#define LNV_PROP_{to_upper_snake(name)} {ids['properties'][name]}u{comment}")
    enum_props = [
        (name, model["properties"][name])
        for name in sorted(model["properties"])
        if model["properties"][name]["type"] == "Enum" and name not in ENUM_PROP_REUSED_C_TYPES
    ]
    if enum_props:
        lines += [
            "",
            "/* ==== Built-in enum property values ======================================================== */",
            "/* Properties backed by existing C enums (see trailing comment above) reuse those constants. */",
            "",
        ]
        for name, p in enum_props:
            stem = "LNV_PROP_" + to_upper_snake(name)
            for idx, val in enumerate(p["values"]):
                lines.append(f"#define {stem}_{to_upper_snake(val)} {idx}u")
    lines += [
        "",
        "/* ==== Built-in widget event IDs ============================================================ */",
        "",
    ]
    for name in sorted(ids["events"], key=lambda k: ids["events"][k]):
        ev = model["events"][name]
        note = ROUTING_TEXT[ev["routing"]]
        args = sorted({a for a in ev["_args_by_widget"].values() if a})
        if args:
            note += "; args: " + " or ".join(args)
        lines.append(f"#define {event_macro_name(name)} {ids['events'][name]}u /* {note} */")
    if ids["custom_states"]:
        lines += [
            "",
            "/* ==== Built-in custom state bits =========================================================== */",
            "",
        ]
        for idx, name in enumerate(sorted(ids["custom_states"], key=lambda k: ids["custom_states"][k])):
            lines.append(f"#define LNV_STATE_{to_upper_snake(name)} (1u << {16 + idx}u)")
    lines += [
        "",
        "/* ==== Per-widget registration (linker strips unused widgets) ================================ */",
        "",
    ]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        if wname in ALWAYS_REGISTERED:
            continue
        lines += [
            "/**",
            f" * Register the built-in `{wname}` widget class on `ui` (RFC-0011 §6).",
            " * @thread ui-thread",
            " * @ownership Borrows `ui`; static class metadata is owned by the library.",
            " * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, or LNV_ERR_OUT_OF_MEMORY.",
            f" * @stability {w['stability']}",
            " */",
            f"LNV_API LnvResult lnv_ui_register_widget_{to_snake(wname)}(LnvUi *ui);",
        ]
    lines += ["", "LNV_EXTERN_C_END", "", "#endif /* LUNIVECT_UI_WIDGETS_H */", ""]
    return "\n".join(lines)


def gen_widget_tables_c(model):
    ids = model["ids"]
    lines = [
        "/*",
        " * Lunivect UI - generated built-in widget class metadata tables (RFC-0011 §6, §13.3).",
        " * Generated by tools/metagen/metagen.py from metadata/widgets/; do not edit.",
        " * Callbacks are supplied by hand-written widget implementations under src/ui/widgets/.",
        " * SPDX-License-Identifier: MIT",
        " */",
        '#include "lunivect/ui.h"',
        '#include "lunivect/ui_widgets.h"',
        "",
        "#include <math.h>",
        "#include <stddef.h>",
        "",
        META_CLASS_DESC,
        VALUE_HELPER_MACROS,
    ]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        sn = to_snake(wname)
        # Emit value name arrays and grid track default arrays for this widget's properties
        for prop in w["properties"]:
            psn = to_snake(prop["_full_name"])
            if prop.get("values"):
                vlist = ", ".join(c_str(v) for v in prop["values"])
                lines.append(f"static const char *const lnv_meta_{sn}_{psn}_vals_[] = {{ {vlist} }};")
            if prop["type"] == "Tracks":
                tlist = ", ".join(f"{{ {{ {c_float(val)}, {unit} }}, 0.0f, INFINITY, NULL }}" for val, unit in prop["_parsed_default"])
                lines.append(f"static const LnvGridTrack lnv_meta_{sn}_{psn}_tracks_[] = {{ {tlist} }};")
            if prop["type"] == "Brush" and prop["_parsed_default"][0] == "linear":
                stops = prop["_parsed_default"][1][2]
                slist = ", ".join(
                    f"{{ {c_float(off)}, {{ {c[0]}u, {c[1]}u, {c[2]}u, {c[3]}u }} }}" for off, c in stops
                )
                lines.append(f"static const LnvGradientStop lnv_meta_{sn}_{psn}_stops_[] = {{ {slist} }};")
            decl = c_list_decl(prop["type"], prop["_parsed_default"], f"lnv_meta_{sn}_{psn}_list_")
            if decl:
                lines.append(decl)
        if w["properties"]:
            lines.append(f"static const LnvPropertyDesc lnv_meta_{sn}_props_[] = {{")
            for prop in w["properties"]:
                psn = to_snake(prop["_full_name"])
                flags = []
                for aff in prop.get("affects", []):
                    flags.append("LNV_PROP_AFFECTS_" + aff.upper())
                if prop.get("inherits", False):
                    flags.append("LNV_PROP_INHERITS")
                if prop.get("bindable", False):
                    flags.append("LNV_PROP_BINDABLE")
                if prop.get("animatable", False):
                    flags.append("LNV_PROP_ANIMATABLE")
                if prop.get("attached", False):
                    flags.append("LNV_PROP_ATTACHED")
                fexpr = " | ".join(flags) if flags else "0u"
                vnames = f"lnv_meta_{sn}_{psn}_vals_" if prop.get("values") else "NULL"
                vcount = f"{len(prop['values'])}u" if prop.get("values") else "0u"
                min_e = c_float(prop["min"]) if "min" in prop else "-INFINITY"
                max_e = c_float(prop["max"]) if "max" in prop else "INFINITY"
                tsym = f"lnv_meta_{sn}_{psn}_tracks_" if prop["type"] == "Tracks" else None
                ssym = f"lnv_meta_{sn}_{psn}_stops_" if (prop["type"] == "Brush" and prop["_parsed_default"][0] == "linear") else None
                dexpr = c_value_expr(prop["type"], prop["_parsed_default"], tracks_sym=tsym, stops_sym=ssym,
                                     list_sym=f"lnv_meta_{sn}_{psn}_list_")
                lines.append(
                    f"    {{ {c_str(prop['_full_name'])}, {VALUE_TYPE_C[prop['type']]}, {fexpr}, "
                    f"{dexpr}, {vnames}, {vcount}, {min_e}, {max_e} }},"
                )
            lines.append("};")
        state_macros = [BUILTIN_STATE_MAP[s][0] if s in BUILTIN_STATE_MAP else f"LNV_STATE_{to_upper_snake(s)}"
                        for s in w.get("states", [])]
        sexpr = " | ".join(state_macros) if state_macros else "0u"
        role = ROLE_C[(w.get("semantics") or {}).get("role", "generic")]
        base_expr = c_str(w["_base"]) if w["_base"] is not None else "NULL"
        props_ptr = f"lnv_meta_{sn}_props_" if w["properties"] else "NULL"
        lines += [
            f"const LnvMetaClassDesc_ lnv_meta_widget_{sn}_ = {{",
            "    (uint32_t)sizeof(LnvMetaClassDesc_),",
            f"    {c_str(wname)},",
            f"    {base_expr},",
            f"    {CONTENT_C[w['content']]},",
            f"    {props_ptr}, {len(w['properties'])}u,",
            "    NULL, 0u,",   # its events are in lnv_meta_events_
            f"    {sexpr},",
            f"    {role},",
            f"    {'true' if w.get('focusable', False) else 'false'},",
            "    NULL, 0u, 0u",
            "};",
            "",
        ]

    lines += [
        "typedef struct LnvMetaBuiltinEntry_ {",
        "    uint32_t widget_id;",
        "    const LnvMetaClassDesc_ *desc;",
        "} LnvMetaBuiltinEntry_;",
        "",
        "const LnvMetaBuiltinEntry_ lnv_meta_builtin_widgets_[] = {",
    ]
    for wname in model["ordered_widgets"]:
        lines.append(f"    {{ LNV_WIDGET_{to_upper_snake(wname)}, &lnv_meta_widget_{to_snake(wname)}_ }},")
    lines += [
        "};",
        f"const uint32_t lnv_meta_builtin_widget_count_ = {len(model['ordered_widgets'])}u;",
        "",
        "#ifndef LNV_META_EVENT_DEFINED_",
        "#define LNV_META_EVENT_DEFINED_",
        "typedef struct LnvMetaEvent_ {",
        "    const char *name;",
        "    LnvUiEventType id;",
        "    uint32_t routing;",
        "} LnvMetaEvent_;",
        "#endif",
        "",
        "/* The events of all built-in widgets; ui_registry.c registers them with every UI. */",
        "extern const LnvMetaEvent_ lnv_meta_events_[];",
        "extern const uint32_t lnv_meta_event_count_;",
        "const LnvMetaEvent_ lnv_meta_events_[] = {",
    ]
    for name in sorted(ids["events"], key=lambda k: ids["events"][k]):
        lines.append(f"    {{ {c_str(name)}, {event_macro_name(name)}, {ROUTING_C[model['events'][name]['routing']]} }},")
    lines += [
        "};",
        f"const uint32_t lnv_meta_event_count_ = {len(ids['events'])}u;",
        "",
    ]
    return "\n".join(lines)


def gen_builtin_themes_c(model):
    lines = [
        "/*",
        " * Lunivect UI - generated built-in theme tables (Light, Dark, High Contrast; RFC-0011 §8, §13.3).",
        " * Generated by tools/metagen/metagen.py from metadata/themes/; do not edit.",
        " * SPDX-License-Identifier: MIT",
        " */",
        '#include "lunivect/ui.h"',
        "",
        "#include <stddef.h>",
        "",
        VALUE_HELPER_MACROS,
    ]
    props = model["properties"]
    builtin_enum = {
        "light": "LNV_BUILTIN_THEME_LIGHT",
        "dark": "LNV_BUILTIN_THEME_DARK",
        "highContrast": "LNV_BUILTIN_THEME_HIGH_CONTRAST",
    }
    for t in model["themes"]:
        tsn = to_snake(t["builtin"])

        def token_table(sym, toks):
            for i, tok in enumerate(toks):
                decl = c_list_decl(tok["type"], tok["_parsed"], f"{sym}{i}_")
                if decl:
                    lines.append(decl)
            lines.append(f"static const LnvThemeToken {sym}[] = {{")
            for i, tok in enumerate(toks):
                expr = c_value_expr(tok["type"], tok["_parsed"], list_sym=f"{sym}{i}_")
                lines.append(f"    {{ {c_str(tok['name'])}, {expr} }},")
            lines.append("};")

        token_table(f"lnv_theme_{tsn}_tokens_", t["tokens"])
        for dname in ("compact", "regular", "comfortable"):
            dtoks = (t.get("densities") or {}).get(dname, [])
            if dtoks:
                token_table(f"lnv_theme_{tsn}_{dname}_tokens_", dtoks)
        for ridx, rule in enumerate(t["rules"]):
            for sidx, setter in enumerate(rule["setters"]):
                if "value" in setter:
                    pname = setter["property"]
                    if props[pname]["type"] == "Brush" and setter["_parsed"][0] == "linear":
                        stops = setter["_parsed"][1][2]
                        slist = ", ".join(
                            f"{{ {c_float(off)}, {{ {c[0]}u, {c[1]}u, {c[2]}u, {c[3]}u }} }}" for off, c in stops
                        )
                        lines.append(f"static const LnvGradientStop lnv_theme_{tsn}_r{ridx}_s{sidx}_stops_[] = {{ {slist} }};")
                    decl = c_list_decl(props[pname]["type"], setter["_parsed"], f"lnv_theme_{tsn}_r{ridx}_s{sidx}_list_")
                    if decl:
                        lines.append(decl)
            lines.append(f"static const LnvStyleSetter lnv_theme_{tsn}_r{ridx}_setters_[] = {{")
            for sidx, setter in enumerate(rule["setters"]):
                pname = setter["property"]
                if "token" in setter:
                    vexpr = "LNV_VAL_NONE_(LNV_VALUE_NONE)"
                    texpr = c_str(setter["token"])
                else:
                    ssym = (
                        f"lnv_theme_{tsn}_r{ridx}_s{sidx}_stops_"
                        if (props[pname]["type"] == "Brush" and setter["_parsed"][0] == "linear")
                        else None
                    )
                    vexpr = c_value_expr(props[pname]["type"], setter["_parsed"], stops_sym=ssym,
                                         list_sym=f"lnv_theme_{tsn}_r{ridx}_s{sidx}_list_")
                    texpr = "NULL"
                tns = setter["_transition_ns"]
                ekind, eval_ = setter["_easing"]
                if ekind == "preset":
                    eexpr = f"{{ {eval_}, 0.0f, 0.0f, 0.0f, 0.0f, 0u, LNV_STEP_JUMP_END }}"
                else:
                    eexpr = (
                        f"{{ LNV_EASE_CUBIC_BEZIER, {c_float(eval_[0])}, {c_float(eval_[1])}, "
                        f"{c_float(eval_[2])}, {c_float(eval_[3])}, 0u, LNV_STEP_JUMP_END }}"
                    )
                lines.append(f"    {{ {c_str(pname)}, {vexpr}, {texpr}, {tns}LL, {eexpr} }},")
            lines.append("};")
        lines.append(f"static const LnvStyleRule lnv_theme_{tsn}_rules_[] = {{")
        for ridx, rule in enumerate(t["rules"]):
            wexpr = c_str(rule["widget"]) if rule.get("widget") else "NULL"
            cexpr = c_str(rule["styleClass"]) if rule.get("styleClass") else "NULL"
            smacros = [BUILTIN_STATE_MAP[s][0] for s in rule.get("states", [])]
            sexpr = " | ".join(smacros) if smacros else "0u"
            lines.append(
                f"    {{ {wexpr}, {cexpr}, {sexpr}, lnv_theme_{tsn}_r{ridx}_setters_, {len(rule['setters'])}u }},"
            )
        lines.append("};")
        lines.append("")

    lines += [
        "#ifndef LNV_META_BUILTIN_THEME_DEFINED_",
        "#define LNV_META_BUILTIN_THEME_DEFINED_",
        "typedef struct LnvMetaBuiltinTheme_ {",
        "    LnvBuiltinTheme id;",
        "    const char *name;",
        "    const LnvThemeToken *tokens;",
        "    uint32_t token_count;",
        "    const LnvThemeToken *density_tokens[3];",
        "    uint32_t density_token_counts[3];",
        "    const LnvStyleRule *rules;",
        "    uint32_t rule_count;",
        "} LnvMetaBuiltinTheme_;",
        "#endif",
        "",
        "const LnvMetaBuiltinTheme_ lnv_meta_builtin_themes_[] = {",
    ]
    for t in model["themes"]:
        tsn = to_snake(t["builtin"])
        dens = t.get("densities") or {}
        d_ptrs = []
        d_cnts = []
        # Order matches LnvDensity: REGULAR(0), COMPACT(1), COMFORTABLE(2)
        for dname in ("regular", "compact", "comfortable"):
            dtoks = dens.get(dname, [])
            d_ptrs.append(f"lnv_theme_{tsn}_{dname}_tokens_" if dtoks else "NULL")
            d_cnts.append(f"{len(dtoks)}u")
        lines.append(
            f"    {{ {builtin_enum[t['builtin']]}, {c_str(t['name'])}, "
            f"lnv_theme_{tsn}_tokens_, {len(t['tokens'])}u, "
            f"{{ {', '.join(d_ptrs)} }}, {{ {', '.join(d_cnts)} }}, "
            f"lnv_theme_{tsn}_rules_, {len(t['rules'])}u }},"
        )
    lines += [
        "};",
        f"const uint32_t lnv_meta_builtin_theme_count_ = {len(model['themes'])}u;",
        "",
    ]
    return "\n".join(lines)


def compute_layout_metadata_hash(model):
    """Deterministic 64-bit FNV-1a hash of the Layout v1 widget/property/event/token schema (RFC-0015 §1, §4.1)."""
    ids = model["ids"]
    h = 0xCBF29CE484222325
    mask = 0xFFFFFFFFFFFFFFFF

    def feed(s):
        nonlocal h
        for b in s.encode("utf-8"):
            h ^= b
            h = (h * 0x100000001B3) & mask
        h ^= 0x1F
        h = (h * 0x100000001B3) & mask

    feed("lnvl-schema-v1")
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        feed(f"W:{wname}:{ids['widgets'][wname]}:{w['_base'] or ''}:{w['content']}:{int(bool(w.get('abstract', False)))}:{int(bool(w.get('focusable', False)))}")
        for p in w["properties"]:
            vals = ",".join(p.get("values") or [])
            mn = repr(p["min"]) if "min" in p else ""
            mx = repr(p["max"]) if "max" in p else ""
            flags = (
                (1 if p.get("attached") else 0)
                | (2 if p.get("inherits") else 0)
                | (4 if p.get("bindable") else 0)
                | (8 if p.get("animatable") else 0)
                | (16 if p.get("deprecated") else 0)
            )
            feed(f"P:{p['_full_name']}:{ids['properties'][p['_full_name']]}:{p['type']}:{flags}:{mn}:{mx}:{vals}")
        for ev in w.get("events", []):
            feed(f"E:{ev['name']}:{ids['events'][ev['name']]}:{ev['routing']}")
    seen_tokens = {}
    for t in model["themes"]:
        for tk in t["tokens"]:
            seen_tokens.setdefault(tk["name"], tk["type"])
        for dtoks in (t.get("densities") or {}).values():
            for tk in dtoks:
                seen_tokens.setdefault(tk["name"], tk["type"])
    for tname in sorted(seen_tokens):
        feed(f"T:{tname}:{seen_tokens[tname]}")
    return h


def gen_layout_schema_tables_c(model):
    """Core-only widget/property/event/token metadata tables for src/layout/sema (RFC-0015 §1)."""
    ids = model["ids"]
    vtype_macro = {
        "Bool": "LNVL_VTYPE_BOOL",
        "Int32": "LNVL_VTYPE_INT32",
        "Float": "LNVL_VTYPE_FLOAT",
        "Length": "LNVL_VTYPE_LENGTH",
        "Color": "LNVL_VTYPE_COLOR",
        "String": "LNVL_VTYPE_STRING",
        "Enum": "LNVL_VTYPE_ENUM",
        "Flags": "LNVL_VTYPE_FLAGS",
        "Thickness": "LNVL_VTYPE_THICKNESS",
        "CornerRadii": "LNVL_VTYPE_CORNER_RADII",
        "Size": "LNVL_VTYPE_SIZE",
        "Point": "LNVL_VTYPE_POINT",
        "Transform2D": "LNVL_VTYPE_TRANSFORM",
        "ImageRef": "LNVL_VTYPE_IMAGE",
        "Brush": "LNVL_VTYPE_BRUSH",
        "Duration": "LNVL_VTYPE_DURATION",
        "Easing": "LNVL_VTYPE_EASING",
        "NodeRef": "LNVL_VTYPE_NODE",
        "CommandRef": "LNVL_VTYPE_COMMAND",
        "Tracks": "LNVL_VTYPE_TRACKS",
        "Shadows": "LNVL_VTYPE_SHADOWS",
        "Filters": "LNVL_VTYPE_FILTERS",
    }
    content_macro = {
        "none": "LNVL_CONTENT_NONE",
        "single": "LNVL_CONTENT_SINGLE",
        "multiple": "LNVL_CONTENT_MULTIPLE",
    }
    routing_num = {"direct": "0u", "bubble": "1u", "tunnelBubble": "2u"}
    mhash = compute_layout_metadata_hash(model)

    w_index = {wname: idx for idx, wname in enumerate(model["ordered_widgets"])}
    lines = [
        "/*",
        " * Lunivect Layout Sema - generated Core-only metadata tables (T3-LAY-02, RFC-0015 §1).",
        " * Generated by tools/metagen/metagen.py from metadata/; do not edit.",
        " * Depends ONLY on Lunivect::Core (no UI / Render2D / Text / Animation headers).",
        " * SPDX-License-Identifier: MIT",
        " */",
        '#include "../lnvl_schema.h"',
        "",
        "#include <stddef.h>",
        "",
    ]

    # Emit enum name arrays for all ENUM / FLAGS properties
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        sn = to_snake(wname)
        for p in w["properties"]:
            if p.get("values"):
                psn = to_snake(p["_full_name"])
                vlist = ", ".join(c_str(v) for v in p["values"])
                lines.append(f"static const char *const lnvl_enum_{sn}_{psn}_[] = {{ {vlist} }};")
    lines.append("")

    # Flatten properties, events, and custom states in widget order
    prop_rows = []
    event_rows = []
    state_rows = []
    widget_rows = []

    for widx, wname in enumerate(model["ordered_widgets"]):
        w = model["widgets"][wname]
        sn = to_snake(wname)
        p_start = len(prop_rows)
        for p in w["properties"]:
            psn = to_snake(p["_full_name"])
            fl = []
            if p.get("attached"):
                fl.append("LNVL_PROP_FLAG_ATTACHED")
            if p.get("inherits"):
                fl.append("LNVL_PROP_FLAG_INHERITS")
            if p.get("bindable"):
                fl.append("LNVL_PROP_FLAG_BINDABLE")
            if p.get("animatable"):
                fl.append("LNVL_PROP_FLAG_ANIMATABLE")
            if "measure" in (p.get("affects") or []):
                fl.append("LNVL_PROP_FLAG_MEASURE")
            if p.get("deprecated"):
                fl.append("LNVL_PROP_FLAG_DEPRECATED")
            fexpr = " | ".join(fl) if fl else "0u"
            has_min = "true" if "min" in p else "false"
            has_max = "true" if "max" in p else "false"
            min_v = f"{float(p['min']):.17g}" if "min" in p else "0.0"
            max_v = f"{float(p['max']):.17g}" if "max" in p else "0.0"
            enum_ptr = f"lnvl_enum_{sn}_{psn}_" if p.get("values") else "NULL"
            enum_cnt = len(p.get("values") or [])
            prop_rows.append(
                f"    {{ {c_str(p['_full_name'])}, {ids['properties'][p['_full_name']]}u, {widx}u, "
                f"{vtype_macro[p['type']]}, {fexpr}, {has_min}, {has_max}, {min_v}, {max_v}, "
                f"{enum_ptr}, {enum_cnt}u }},"
            )
        p_cnt = len(prop_rows) - p_start

        e_start = len(event_rows)
        for ev in w.get("events", []):
            event_rows.append(
                f"    {{ {c_str(ev['name'])}, {ids['events'][ev['name']]}u, {widx}u, {routing_num[ev['routing']]} }},"
            )
        e_cnt = len(event_rows) - e_start

        s_start = len(state_rows)
        for st in w.get("states", []):
            state_rows.append(f"    {c_str(st)},")
        s_cnt = len(state_rows) - s_start

        base_idx = w_index[w["_base"]] if w["_base"] else -1
        widget_rows.append(
            f"    {{ {c_str(wname)}, {ids['widgets'][wname]}u, {base_idx}, {content_macro[w['content']]}, "
            f"{'true' if w.get('abstract', False) else 'false'}, "
            f"{'true' if w.get('focusable', False) else 'false'}, "
            f"{p_start}u, {p_cnt}u, {e_start}u, {e_cnt}u, {s_start}u, {s_cnt}u }},"
        )

    lines.append("static const LnvlSchemaProp lnvl_schema_props_[] = {")
    lines.extend(prop_rows)
    lines += ["};", ""]

    lines.append("static const LnvlSchemaEvent lnvl_schema_events_[] = {")
    lines.extend(event_rows)
    lines += ["};", ""]

    if state_rows:
        lines.append("static const char *const lnvl_schema_states_[] = {")
        lines.extend(state_rows)
        lines += ["};", ""]

    lines.append("static const LnvlSchemaWidget lnvl_schema_widgets_[] = {")
    lines.extend(widget_rows)
    lines += ["};", ""]

    seen_tokens = {}
    for t in model["themes"]:
        for tk in t["tokens"]:
            seen_tokens.setdefault(tk["name"], tk["type"])
        for dtoks in (t.get("densities") or {}).values():
            for tk in dtoks:
                seen_tokens.setdefault(tk["name"], tk["type"])
    lines.append("static const LnvlSchemaToken lnvl_schema_tokens_[] = {")
    for tname in sorted(seen_tokens):
        lines.append(f"    {{ {c_str(tname)}, {vtype_macro[seen_tokens[tname]]} }},")
    lines += ["};", ""]

    states_ptr = "lnvl_schema_states_" if state_rows else "NULL"
    lines += [
        "static const LnvlSchemaTable lnvl_builtin_schema_table_ = {",
        f"    0x{mhash:016X}ULL,",
        "    lnvl_schema_widgets_,",
        f"    {len(widget_rows)}u,",
        "    lnvl_schema_props_,",
        f"    {len(prop_rows)}u,",
        "    lnvl_schema_events_,",
        f"    {len(event_rows)}u,",
        f"    {states_ptr},",
        f"    {len(state_rows)}u,",
        "    lnvl_schema_tokens_,",
        f"    {len(seen_tokens)}u,",
        "};",
        "",
        "const LnvlSchemaTable *lnvl_builtin_schema(void)",
        "{",
        "    return &lnvl_builtin_schema_table_;",
        "}",
        "",
    ]
    return "\n".join(lines)


def gen_layout_schema_json(model):
    """Generate schemas/layout.schema.json (Draft 2020-12) for .lnvl v1 equivalent JSON (RFC-0015 §8)."""
    mhash = compute_layout_metadata_hash(model)

    simple_val_defs = {
        "Bool": {"anyOf": [{"type": "boolean"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Int32": {"anyOf": [{"type": "integer", "minimum": -2147483648, "maximum": 2147483647}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Float": {"anyOf": [{"type": "number"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Length": {"anyOf": [{"$ref": "#/$defs/Length"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Color": {"anyOf": [{"$ref": "#/$defs/Color"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "String": {"anyOf": [{"type": "string", "maxLength": 65536}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Thickness": {"anyOf": [{"$ref": "#/$defs/Thickness"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "CornerRadii": {"anyOf": [{"$ref": "#/$defs/CornerRadii"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Vec2": {"anyOf": [{"$ref": "#/$defs/Vec2"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Transform2D": {"anyOf": [{"$ref": "#/$defs/Transform2D"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "ImageRef": {"anyOf": [{"$ref": "#/$defs/ResRef"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Brush": {"anyOf": [{"$ref": "#/$defs/Brush"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Duration": {"anyOf": [{"$ref": "#/$defs/Duration"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Easing": {"anyOf": [{"$ref": "#/$defs/Easing"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "NodeRef": {"anyOf": [{"$ref": "#/$defs/AnyNode"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "CommandRef": {"anyOf": [{"$ref": "#/$defs/CmdRef"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Tracks": {"anyOf": [{"$ref": "#/$defs/Tracks"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Shadows": {"anyOf": [{"$ref": "#/$defs/Shadows"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
        "Filters": {"anyOf": [{"$ref": "#/$defs/Filters"}, {"$ref": "#/$defs/Intrinsic"}, {"type": "null"}]},
    }

    def list_item_schema(spec, type_name=None):
        """One object of a Shadows/Filters list, from the tables the parsers use."""
        kinds = {
            "num": {"type": "number"},
            "pos": {"type": "number", "minimum": 0},
            "unit": {"type": "number", "minimum": 0, "maximum": 1},
            "u32": {"type": "integer", "minimum": 0, "maximum": 0xFFFFFFFF},
            "bool": {"type": "boolean"},
            "color": {"$ref": "#/$defs/Color"},
        }
        props = {} if type_name is None else {"type": {"const": type_name}}
        for key, (kind, default) in spec.items():
            if isinstance(default, tuple):
                default = "#" + "".join(f"{c:02X}" for c in default)
            props[key] = kinds[kind] if default is None else {**kinds[kind], "default": default}
        required = ([] if type_name is None else ["type"]) + [k for k, (_, d) in spec.items() if d is None]
        if type_name == "matrix":
            props["m"] = {"type": "array", "items": {"type": "number"}, "minItems": 20, "maxItems": 20}
            required.append("m")
        return {"type": "object", "required": required, "properties": props, "additionalProperties": False}

    def prop_json_schema(p):
        t = p["type"]
        intrinsic_ref = {"$ref": "#/$defs/Intrinsic"}
        nil_schema = {"type": "null"}
        if t == "Int32":
            if "min" not in p and "max" not in p:
                return {"$ref": "#/$defs/Val_Int32"}
            base = {"type": "integer", "minimum": p.get("min", -2147483648), "maximum": p.get("max", 2147483647)}
            return {"anyOf": [base, intrinsic_ref, nil_schema]}
        if t == "Float":
            if "min" not in p and "max" not in p:
                return {"$ref": "#/$defs/Val_Float"}
            base = {"type": "number"}
            if "min" in p:
                base["minimum"] = p["min"]
            if "max" in p:
                base["maximum"] = p["max"]
            return {"anyOf": [base, intrinsic_ref, nil_schema]}
        if t in ("Size", "Point"):
            return {"$ref": "#/$defs/Val_Vec2"}
        if t in simple_val_defs:
            return {"$ref": f"#/$defs/Val_{t}"}
        if t == "Enum":
            base = {"type": "string", "enum": p["values"]}
        elif t == "Flags":
            base = {
                "oneOf": [
                    {"type": "string", "enum": p["values"]},
                    {"type": "array", "items": {"type": "string", "enum": p["values"]}},
                ]
            }
        else:
            base = {}
        return {"anyOf": [base, intrinsic_ref, nil_schema]}

    # Collect all attached properties once under #/$defs/AttachedProps
    attached_props = {}
    for pname, p in sorted(model["properties"].items()):
        if p.get("attached"):
            attached_props[pname] = prop_json_schema(p)

    # Helper to gather ONLY own (non-inherited, non-attached) properties & events for a widget
    def own_widget_fields(wname):
        out = {}
        w = model["widgets"][wname]
        for p in w["properties"]:
            if not p.get("attached"):
                out[p["_full_name"]] = prop_json_schema(p)
        for ev in w.get("events", []):
            out[ev["name"]] = {"$ref": "#/$defs/EventHandler"}
        return out

    # Identify all widgets referenced as a base class so their shared fields live once in #/$defs/Base_<Name>
    base_widgets = set()
    for wname in model["ordered_widgets"]:
        cur = model["widgets"][wname]["_base"]
        while cur:
            base_widgets.add(cur)
            cur = model["widgets"][cur]["_base"]

    defs = {
        "Intrinsic": {
            "type": "object",
            "required": ["$intrinsic"],
            "properties": {
                "$intrinsic": {"enum": ["bind", "res", "theme", "tr", "cmd", "param", "style"]},
                "expr": {"type": "string", "maxLength": 4096},
                "mode": {"enum": ["oneway", "twoway", "onetime"]},
                "fallback": {},
                "uri": {"type": "string", "pattern": "^res://"},
                "token": {"type": "string"},
                "key": {"type": "string"},
                "args": {"type": "array"},
                "name": {"type": "string"},
                "style": {"type": "object"},
            },
        },
        "ResRef": {
            "type": "object",
            "required": ["$intrinsic", "uri"],
            "properties": {
                "$intrinsic": {"const": "res"},
                "uri": {"type": "string", "pattern": "^res://"},
            },
        },
        "CmdRef": {
            "type": "object",
            "required": ["$intrinsic", "name"],
            "properties": {
                "$intrinsic": {"const": "cmd"},
                "name": {"type": "string", "minLength": 1},
            },
        },
        "Length": {
            "oneOf": [
                {"type": "number"},
                {"type": "string", "enum": ["auto", "wrap", "fill"]},
                {"type": "string", "pattern": "^[+-]?(?:\\d+(?:\\.\\d+)?|\\.\\d+)(dp|px|%|em|\\*)$"},
            ]
        },
        "Color": {
            "oneOf": [
                {"type": "string", "pattern": "^#([0-9A-Fa-f]{3}|[0-9A-Fa-f]{4}|[0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$"},
                {"type": "array", "items": {"type": "integer", "minimum": 0, "maximum": 255}, "minItems": 3, "maxItems": 4},
            ]
        },
        "Thickness": {
            "oneOf": [
                {"type": "number"},
                {"type": "array", "items": {"type": "number"}, "minItems": 2, "maxItems": 2},
                {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4},
                {
                    "type": "object",
                    "properties": {
                        "left": {"type": "number"},
                        "top": {"type": "number"},
                        "right": {"type": "number"},
                        "bottom": {"type": "number"},
                    },
                    "additionalProperties": False,
                },
            ]
        },
        "CornerRadii": {
            "oneOf": [
                {"type": "number", "minimum": 0},
                {"type": "array", "items": {"type": "number", "minimum": 0}, "minItems": 4, "maxItems": 4},
                {
                    "type": "object",
                    "properties": {
                        "topLeft": {"type": "number", "minimum": 0},
                        "topRight": {"type": "number", "minimum": 0},
                        "bottomRight": {"type": "number", "minimum": 0},
                        "bottomLeft": {"type": "number", "minimum": 0},
                    },
                    "additionalProperties": False,
                },
            ]
        },
        "Vec2": {
            "oneOf": [
                {"type": "array", "items": {"type": "number"}, "minItems": 2, "maxItems": 2},
                {
                    "type": "object",
                    "properties": {
                        "x": {"type": "number"},
                        "y": {"type": "number"},
                        "width": {"type": "number"},
                        "height": {"type": "number"},
                    },
                    "additionalProperties": False,
                },
            ]
        },
        "Transform2D": {
            "oneOf": [
                {"type": "array", "items": {"type": "number"}, "minItems": 6, "maxItems": 6},
                {
                    "type": "object",
                    "properties": {
                        "translate": {"$ref": "#/$defs/Vec2"},
                        "scale": {"$ref": "#/$defs/Vec2"},
                        "rotate": {"type": "number"},
                    },
                    "additionalProperties": False,
                },
            ]
        },
        "Brush": {
            "oneOf": [
                {"$ref": "#/$defs/Color"},
                {
                    "type": "object",
                    "required": ["type", "stops"],
                    "properties": {
                        "type": {"enum": ["linear", "radial"]},
                        "from": {"$ref": "#/$defs/Vec2"},
                        "to": {"$ref": "#/$defs/Vec2"},
                        "center": {"$ref": "#/$defs/Vec2"},
                        "radius": {"type": "number", "minimum": 0},
                        "spread": {"enum": ["pad", "repeat", "reflect"]},
                        "stops": {
                            "type": "array",
                            "minItems": 2,
                            "maxItems": 64,
                            "items": {
                                "type": "array",
                                "prefixItems": [
                                    {"type": "number", "minimum": 0, "maximum": 1},
                                    {"$ref": "#/$defs/Color"},
                                ],
                                "minItems": 2,
                                "maxItems": 2,
                            },
                        },
                    },
                },
            ]
        },
        "Duration": {
            "oneOf": [
                {"type": "number", "minimum": 0},
                {"type": "string", "pattern": "^\\d+(?:\\.\\d+)?(ms|s)$"},
            ]
        },
        "Easing": {
            "oneOf": [
                {"type": "string", "enum": sorted(EASING_PRESETS)},
                {
                    "type": "object",
                    "properties": {
                        "cubicBezier": {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4},
                        "steps": {"type": "integer", "minimum": 1},
                        "jump": {"enum": ["end", "start", "both", "none"]},
                    },
                    "additionalProperties": False,
                },
            ]
        },
        "Tracks": {
            "type": "array",
            "maxItems": 256,
            "items": {
                "oneOf": [
                    {"$ref": "#/$defs/Length"},
                    {
                        "type": "object",
                        "required": ["size"],
                        "properties": {
                            "size": {"$ref": "#/$defs/Length"},
                            "min": {"type": "number", "minimum": 0},
                            "max": {"type": "number", "minimum": 0},
                            "group": {"type": "string"},
                        },
                        "additionalProperties": False,
                    },
                ]
            },
        },
        "Shadows": {"type": "array", "maxItems": MAX_SHADOWS, "items": list_item_schema(SHADOW_KEYS)},
        "Filters": {
            "type": "array",
            "maxItems": MAX_FILTERS,
            "items": {"oneOf": [list_item_schema(spec, name) for name, spec in FILTER_KEYS.items()]},
        },
        "Repeat": {
            "type": "object",
            "required": ["$type", "items", "children"],
            "properties": {
                "$type": {"const": "Repeat"},
                "items": {"$ref": "#/$defs/Intrinsic"},
                "key": {"type": "string", "minLength": 1},
                "children": {"type": "array", "minItems": 1, "maxItems": 1, "items": {"$ref": "#/$defs/AnyNode"}},
            },
            "additionalProperties": False,
        },
        "Slot": {
            "type": "object",
            "required": ["$type"],
            "properties": {
                "$type": {"const": "Slot"},
                "name": {"type": "string", "minLength": 1},
            },
            "additionalProperties": False,
        },
        "Component": {
            "type": "object",
            "required": ["$type", "name", "children"],
            "properties": {
                "$type": {"const": "Component"},
                "name": {"type": "string", "pattern": "^[A-Z][A-Za-z0-9_]*$"},
                "params": {"type": "object"},
                "children": {"type": "array", "minItems": 1, "maxItems": 1, "items": {"$ref": "#/$defs/AnyNode"}},
            },
            "additionalProperties": False,
        },
        "StyleSheet": {
            "type": "object",
            "required": ["$type", "rules"],
            "properties": {
                "$type": {"const": "StyleSheet"},
                "rules": {"type": "object"},
            },
            "additionalProperties": False,
        },
        "Theme": {
            "type": "object",
            "required": ["$type", "name"],
            "properties": {
                "$type": {"const": "Theme"},
                "name": {"type": "string", "minLength": 1},
                "base": {"enum": ["light", "dark", "high_contrast", None]},
                "tokens": {"type": "object"},
                "rules": {"type": "object"},
            },
            "additionalProperties": False,
        },
        "Library": {
            "type": "object",
            "required": ["$type"],
            "properties": {
                "$type": {"const": "Library"},
                "uses": {"type": "array", "items": {"type": "string", "pattern": "^res://"}},
                "children": {
                    "type": "array",
                    "items": {
                        "oneOf": [
                            {"$ref": "#/$defs/Component"},
                            {"$ref": "#/$defs/StyleSheet"},
                            {"$ref": "#/$defs/Theme"},
                        ]
                    },
                },
            },
            "additionalProperties": False,
        },
    }

    defs["EventHandler"] = {"anyOf": [{"type": "string"}, {"$ref": "#/$defs/CmdRef"}]}
    for vname, vschema in simple_val_defs.items():
        defs[f"Val_{vname}"] = vschema
    defs["CommonNodeFields"] = {
        "properties": {
            "id": {"type": "string", "minLength": 1, "pattern": "^[^/\\s]+$"},
            "class": {"oneOf": [{"type": "string"}, {"type": "array", "maxItems": 32, "items": {"type": "string"}}]},
            "when": {"anyOf": [{"type": "boolean"}, {"$ref": "#/$defs/Intrinsic"}]},
            "dataContext": {"type": "string"},
            "style": {"$ref": "#/$defs/Intrinsic"},
            "machine": {"type": "object", "required": ["states"], "additionalProperties": False, "properties": {
                "initial": {"type": "string"},
                "states": {"type": "object", "minProperties": 1},
                "transitions": {"type": "array", "items": {"type": "object", "required": ["to"]}},
                "timing": {"type": "object"},
            }},
            "uses": {"type": "array", "items": {"type": "string", "pattern": "^res://"}},
            "model": {"type": "string", "pattern": "^res://"},
        }
    }
    defs["AttachedProps"] = {"properties": attached_props}
    for bname in model["ordered_widgets"]:
        if bname in base_widgets:
            bfields = own_widget_fields(bname)
            if bfields:
                defs[f"Base_{bname}"] = {"properties": bfields}

    widget_refs = [{"$ref": "#/$defs/Repeat"}, {"$ref": "#/$defs/Slot"}]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        if w.get("abstract", False) or wname == "Root":
            continue
        all_of = [
            {"$ref": "#/$defs/CommonNodeFields"},
            {"$ref": "#/$defs/AttachedProps"},
        ]
        ancestors = []
        cur = w["_base"]
        while cur:
            ancestors.append(cur)
            cur = model["widgets"][cur]["_base"]
        for anc in reversed(ancestors):
            if f"Base_{anc}" in defs:
                all_of.append({"$ref": f"#/$defs/Base_{anc}"})
        props = {"$type": {"const": wname}}
        if f"Base_{wname}" in defs:
            all_of.append({"$ref": f"#/$defs/Base_{wname}"})
        else:
            props.update(own_widget_fields(wname))
        cm = w["content"]
        if cm == "none":
            props["children"] = {"type": "array", "maxItems": 0}
        elif cm == "single":
            props["children"] = {"type": "array", "maxItems": 1, "items": {"$ref": "#/$defs/AnyNode"}}
        else:
            props["children"] = {"type": "array", "items": {"$ref": "#/$defs/AnyNode"}}
        defs[f"Widget_{wname}"] = {
            "type": "object",
            "required": ["$type"],
            "allOf": all_of,
            "properties": props,
            "unevaluatedProperties": False,
            "x-content-model": cm,
        }
        widget_refs.append({"$ref": f"#/$defs/Widget_{wname}"})

    defs["AnyNode"] = {"anyOf": widget_refs}

    return {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://lunivect.dev/schemas/layout.schema.json",
        "title": "Lunivect Layout v1 Document Schema (.lnvl equivalent JSON)",
        "description": "Generated by tools/metagen/metagen.py (RFC-0015 §8); do not edit. SPDX-License-Identifier: MIT",
        "x-layout-version": 1,
        "x-metadata-hash": f"0x{mhash:016x}",
        "anyOf": [
            {"$ref": "#/$defs/AnyNode"},
            {"$ref": "#/$defs/Library"},
            {"$ref": "#/$defs/Component"},
            {"$ref": "#/$defs/StyleSheet"},
            {"$ref": "#/$defs/Theme"},
        ],
        "$defs": defs,
    }


def gen_schemas(model, root, out_root):
    ids = model["ids"]
    widgets_schema = {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://lunivect.dev/schemas/widgets.schema.json",
        "title": "Lunivect Built-in Widgets",
        "description": "Generated by tools/metagen/metagen.py; do not edit. SPDX-License-Identifier: MIT",
        "type": "string",
        "enum": model["ordered_widgets"],
        "x-widgets": {
            wname: {
                "id": ids["widgets"][wname],
                "base": model["widgets"][wname]["_base"],
                "abstract": bool(model["widgets"][wname].get("abstract", False)),
                "category": model["widgets"][wname]["category"],
                "content": model["widgets"][wname]["content"],
                "focusable": bool(model["widgets"][wname].get("focusable", False)),
                "summary": model["widgets"][wname]["summary"],
                "properties": [p["_full_name"] for p in model["widgets"][wname]["properties"]],
                "events": [e["name"] for e in model["widgets"][wname].get("events", [])],
                "states": model["widgets"][wname].get("states", []),
            }
            for wname in model["ordered_widgets"]
        },
    }

    properties_schema = {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://lunivect.dev/schemas/properties.schema.json",
        "title": "Lunivect Built-in Widget Properties",
        "description": "Generated by tools/metagen/metagen.py; do not edit. SPDX-License-Identifier: MIT",
        "type": "string",
        "enum": sorted(model["properties"]),
        "x-properties": {
            pname: {
                "id": ids["properties"][pname],
                "owner": p["_owner"],
                "type": p["type"],
                "default": p["default"],
                "attached": bool(p.get("attached", False)),
                "inherits": bool(p.get("inherits", False)),
                "bindable": bool(p.get("bindable", False)),
                "animatable": bool(p.get("animatable", False)),
                "affects": p.get("affects", []),
                **({"values": p["values"]} if p.get("values") else {}),
                **({"min": p["min"]} if "min" in p else {}),
                **({"max": p["max"]} if "max" in p else {}),
            }
            for pname, p in sorted(model["properties"].items())
        },
    }

    events_schema = {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://lunivect.dev/schemas/events.schema.json",
        "title": "Lunivect Built-in Widget Events",
        "description": "Generated by tools/metagen/metagen.py; do not edit. SPDX-License-Identifier: MIT",
        "type": "string",
        "enum": sorted(model["events"]),
        "x-events": {
            ename: {
                "id": ids["events"][ename],
                "macro": event_macro_name(ename),
                "routing": ev["routing"],
                "args": ev.get("args"),
                **({"argsByWidget": dict(sorted(ev["_args_by_widget"].items()))}
                   if ev.get("_args_by_widget") else {}),
                "doc": ev.get("doc", ""),
            }
            for ename, ev in sorted(model["events"].items())
        },
    }

    # schemas/api.schema.json from public headers reusing tools/docs/api_reference.py
    inc_dir = root / "include" / "lunivect"
    header_paths = {}
    if inc_dir.is_dir():
        for p in inc_dir.rglob("*.h"):
            header_paths[p.relative_to(inc_dir).as_posix()] = p
    fresh_ui_widgets = out_root / "include" / "lunivect" / "ui_widgets.h"
    if fresh_ui_widgets.is_file():
        header_paths["ui_widgets.h"] = fresh_ui_widgets

    api_modules = {}
    define_re = re.compile(r"^#define\s+(LNV_[A-Z0-9_]+)\s+(.+)$")
    comment_tail_re = re.compile(r"(?:/\*.*?(?:\*/|$)|//.*$)")
    for rel in sorted(header_paths):
        mod = api_reference.module_of(rel)
        entry = api_modules.setdefault(mod, {"headers": [], "functions": [], "types": [], "constants": []})
        entry["headers"].append(f"lunivect/{rel}")
        seen_consts = set()
        for it, eff_stab in api_reference.resolve_stability(api_reference.parse(header_paths[rel])):
            if it[0] != "item":
                continue
            _, name, code, comment = it
            flat = " ".join(code.split())
            tokens = flat.split()
            if "LNV_API" in tokens and name:
                if eff_stab not in ("stable", "experimental"):
                    raise MetagenError(f"lunivect/{rel}: LNV_API '{name}' is missing @stability annotation")
                entry["functions"].append({
                    "name": name,
                    "header": f"lunivect/{rel}",
                    "signature": flat,
                    "stability": eff_stab,
                })
            elif flat.startswith("typedef") and name:
                if eff_stab not in ("stable", "experimental"):
                    raise MetagenError(f"lunivect/{rel}: typedef '{name}' is missing @stability annotation")
                entry["types"].append({"name": name, "header": f"lunivect/{rel}", "stability": eff_stab})
            elif flat.startswith("#define"):
                for raw_line in code.split("\n"):
                    m_def = define_re.match(raw_line.strip())
                    if not m_def:
                        continue
                    cname = m_def.group(1)
                    if cname.endswith("_") or cname in seen_consts:
                        continue
                    raw_val = comment_tail_re.sub("", m_def.group(2)).strip()
                    if not raw_val:
                        continue
                    # Skip non-value keyword shims in config.h (e.g. LNV_INLINE).
                    if rel == "config.h" and not re.match(r"^[0-9(\"'+-]", raw_val):
                        continue
                    if eff_stab not in ("stable", "experimental"):
                        raise MetagenError(f"lunivect/{rel}: constant '{cname}' is missing @stability annotation")
                    seen_consts.add(cname)
                    entry["constants"].append({
                        "name": cname,
                        "header": f"lunivect/{rel}",
                        "value": raw_val,
                        "stability": eff_stab,
                    })
        if rel == "core/base.h":
            for rname, rval, _rdesc in parse_result_codes(root):
                if rname not in seen_consts:
                    seen_consts.add(rname)
                    entry["constants"].append({
                        "name": rname,
                        "header": "lunivect/core/base.h",
                        "value": str(rval),
                        "stability": "stable",
                    })
    api_schema = {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://lunivect.dev/schemas/api.schema.json",
        "title": "Lunivect Public C API Index",
        "description": "Generated by tools/metagen/metagen.py via tools/docs/api_reference.py; do not edit. SPDX-License-Identifier: MIT",
        "type": "object",
        "x-modules": {k: api_modules[k] for k in sorted(api_modules)},
    }
    return {
        "widgets.schema.json": widgets_schema,
        "properties.schema.json": properties_schema,
        "events.schema.json": events_schema,
        "api.schema.json": api_schema,
        "layout.schema.json": gen_layout_schema_json(model),
    }


def gen_widget_docs(model):
    ids = model["ids"]
    files = {}
    idx = [
        "# Lunivect Built-in Widgets",
        "",
        "Generated by `tools/metagen/metagen.py` from `metadata/widgets/*.json`; do not edit.",
        "",
        "A widget can be used after it has been registered: with its group (`lnv_ui_register_builtin_widgets`) or with a function of "
        "its own.",
        "",
        "| Group | Widgets | |",
        "|---|---|---|",
        *(f"| `{g}` | {len(names)} | {', '.join(names)} |" for g, names in model["reg_groups"].items()),
        "",
        "| Widget | ID | Base | Registered by | Category | Content | Summary |",
        "|---|---|---|---|---|---|---|",
    ]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        base = f"`{w['_base']}`" if w["_base"] else "—"
        grp = registration_of(model, wname)
        idx.append(
            f"| [{wname}]({wname}.md) | `{ids['widgets'][wname]}` | {base} | {grp} | `{w['category']}` | "
            f"`{w['content']}` | {w['summary']} |"
        )
        md = [
            f"# `{wname}`",
            "",
            w["summary"],
            "",
            f"- **ID**: `LNV_WIDGET_{to_upper_snake(wname)}` (`{ids['widgets'][wname]}`)",
            f"- **Base**: {base} · **Registered by**: {grp}",
            f"- **Category**: `{w['category']}` · **Content**: `{w['content']}` · **Focusable**: `{str(bool(w.get('focusable', False))).lower()}` · **Stability**: `{w['stability']}` (since `{w['since']}`)",
        ]
        if w.get("doc"):
            md += ["", w["doc"]]
        md += ["", "## Properties", ""]
        if w["properties"]:
            md += ["| Name | Macro | Type | Default | Flags | Description |", "|---|---|---|---|---|---|"]
            for p in w["properties"]:
                flags = []
                if p.get("attached"):
                    flags.append("attached")
                if p.get("inherits"):
                    flags.append("inherits")
                if p.get("bindable"):
                    flags.append("bindable")
                if p.get("animatable"):
                    flags.append("animatable")
                md.append(
                    f"| `{p['_full_name']}` | `LNV_PROP_{to_upper_snake(p['_full_name'])}` | `{p['type']}` | "
                    f"`{json.dumps(p['default'])}` | {', '.join(flags) or '—'} | {p.get('doc', '')} |"
                )
        else:
            md.append("*(No own properties; inherits all properties from base class.)*")
        if w.get("events"):
            md += ["", "## Events", "", "| Name | Macro | Routing | Args | Description |", "|---|---|---|---|---|"]
            for ev in w["events"]:
                ev_args = f"`{ev['args']}`" if ev.get("args") else "—"
                md.append(
                    f"| `{ev['name']}` | `{event_macro_name(ev['name'])}` | `{ev['routing']}` | {ev_args} | {ev.get('doc', '')} |"
                )
        if w.get("states"):
            md += ["", "## States", "", ", ".join(f"`{s}`" for s in w["states"])]
        files[f"{wname}.md"] = "\n".join(md) + "\n"
    files["README.md"] = "\n".join(idx) + "\n"
    return files


def token_value_text(vtype, value):
    """A token value as short as it can be read; "" for an empty list."""
    def color(c):
        return c[:7] if len(c) == 9 and c.upper().endswith("FF") else c

    if vtype == "Color":
        return color(value)
    if vtype in ("Shadows", "Filters"):
        return "; ".join(" ".join(color(v) if k == "color" else str(v) if k == "type" else f"{k} {v}" for k, v in item.items())
                         for item in value)
    if isinstance(value, list):
        return " ".join(str(v) for v in value)
    if vtype == "Bool":
        return "true" if value else "false"
    return str(value)


TOKEN_USE = (
    "Tokens: `lnv_node_theme_token(ui, node, \"color.accent\", &value)` in `draw`, `LnvStyleSetter.token` in a style rule, "
    "`theme \"color.accent\"` in a layout. A theme can have more of them; one that does not have the token gives "
    "`LNV_ERR_NOT_FOUND`, so have a value of your own ready."
)


def themes_in_order(model):
    """As in LnvBuiltinTheme."""
    return sorted(model["themes"], key=lambda t: ("light", "dark", "highContrast").index(t["builtin"]))


def token_table(model):
    themes = themes_in_order(model)
    lines = [
        "| Token | Type | Use it for | " + " | ".join(t["name"] for t in themes) + " |",
        "|---" * (3 + len(themes)) + "|",
    ]
    for tok in themes[0]["tokens"] if themes else []:
        name, vtype = tok["name"], tok["type"]
        values = [next(k["value"] for k in t["tokens"] if k["name"] == name) for t in themes]
        purpose = model["token_purposes"][name].strip().replace("|", "\\|")
        texts = [token_value_text(vtype, v) for v in values]
        lines.append(f"| `{name}` | {vtype} | {purpose} | " + " | ".join(f"`{t}`" if t else "—" for t in texts) + " |")
    return lines


def gen_token_docs(model):
    themes = themes_in_order(model)
    lines = [
        "# Theme Tokens",
        "",
        "Generated by `tools/metagen/metagen.py` from `metadata/themes/*.json` and `metadata/theme_tokens.json`; do not edit.",
        "",
        TOKEN_USE,
        "",
        "Lengths are in DIP; four numbers are left, top, right, bottom. — is an empty list: no shadow, no filter.",
        "",
        *token_table(model),
    ]
    rows = []
    for dname in ("compact", "regular", "comfortable"):
        for tok in (themes[0].get("densities") or {}).get(dname, []) if themes else []:
            values = [next((k["value"] for k in (t.get("densities") or {}).get(dname, []) if k["name"] == tok["name"]), None) for t in themes]
            rows.append(f"| `{tok['name']}` | {dname} | " + " | ".join(
                "—" if v is None else f"`{token_value_text(tok['type'], v)}`" for v in values) + " |")
    if rows:
        lines += [
            "",
            "## Density",
            "",
            "These tokens depend on `LnvBuiltinThemeOptions.density`; the table above has the regular ones.",
            "",
            "| Token | Density | " + " | ".join(t["name"] for t in themes) + " |",
            "|---" * (2 + len(themes)) + "|",
            *rows,
        ]
    return "\n".join(lines) + "\n"


def gen_ai_index(model):
    return {
        "schema_version": 1,
        "generator": "tools/metagen/metagen.py",
        "widgets": [
            {
                "name": wname,
                "id": model["ids"]["widgets"][wname],
                "base": model["widgets"][wname]["_base"],
                "abstract": bool(model["widgets"][wname].get("abstract", False)),
                "category": model["widgets"][wname]["category"],
                "content": model["widgets"][wname]["content"],
                "summary": model["widgets"][wname]["summary"],
                "properties": [p["_full_name"] for p in model["widgets"][wname]["properties"]],
                "events": [e["name"] for e in model["widgets"][wname].get("events", [])],
            }
            for wname in model["ordered_widgets"]
        ],
        "themes": [
            {"name": t["name"], "builtin": t["builtin"], "tokens": [tk["name"] for tk in t["tokens"]]}
            for t in model["themes"]
        ],
    }


RESULT_ENTRY_RE = re.compile(r'X\(\s*(LNV_[A-Z0-9_]+)\s*,\s*(-?\d+)\s*,\s*"([^"]*)"\s*\)')


def parse_result_codes(root):
    base_h = root / "include" / "lunivect" / "core" / "base.h"
    if not base_h.is_file():
        return []
    text = base_h.read_text(encoding="utf-8")
    return [(m.group(1), int(m.group(2)), m.group(3)) for m in RESULT_ENTRY_RE.finditer(text)]


def gen_skill_md(model, api_schema, result_codes):
    rules_path = pathlib.Path(__file__).resolve().parent / "skill_rules.md"
    rules = rules_path.read_text(encoding="utf-8").rstrip() if rules_path.is_file() else "# SKILL.md"
    ids = model["ids"]
    lines = [rules, ""]

    lines += [
        "## 7. Error Codes Reference (Generated)",
        "",
        "| Code | Value | Description |",
        "|---|---|---|",
    ]
    for name, val, desc in result_codes:
        lines.append(f"| `{name}` | `{val}` | {desc} |")

    lines += [
        "",
        "## 8. Layout v1 Diagnostic Codes (Generated)",
        "",
        "| Code | Category | Meaning |",
        "|---|---|---|",
        "| `LNVL1001`–`LNVL1005` | Lexer | Invalid UTF-8/escape, unterminated string/comment, bad number, unexpected character |",
        "| `LNVL2001`–`LNVL2008` | Parser | Missing type name/brace/separator, depth > 256, node cap > 65536, unsupported version pragma |",
        "| `LNVL3001`–`LNVL3009` | Semantics | Unknown widget/property/enum/event, type/range mismatch, content-model violation, duplicate `id`, cyclic `Component` |",
        "| `LNVL4001`–`LNVL4005` | Bindings | Invalid bind syntax/mode, unknown pure function, `twoway` non-static path or >1 dynamic subscript, bytecode/path limit (>16 segs / 256 B), model schema mismatch |",
        "| `LNVL5001`–`LNVL5003` | Resources | Invalid/unsafe `res://` URI, cyclic/`>16` `uses` import, missing imported file |",
        "| `LNVL6001`–`LNVL6004` | Lint | Trailing separator info, missing accessible name (`Image`/`Button`), `fill` inside `auto` parent, `Repeat` inside `ScrollView` |",
        "",
        "## 9. Built-in Widgets Quick Reference (Generated)",
        "",
        "| Widget | Macro | Base | Registered by | Category | Content | Focusable | Summary |",
        "|---|---|---|---|---|---|---|---|",
    ]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        base = f"`{w['_base']}`" if w["_base"] else "—"
        grp = registration_of(model, wname)
        foc = "yes" if w.get("focusable") else "no"
        lines.append(
            f"| `{wname}` | `LNV_WIDGET_{to_upper_snake(wname)}` | {base} | {grp} | `{w['category']}` | "
            f"`{w['content']}` | {foc} | {w['summary']} |"
        )

    lines += [
        "",
        "## 10. Built-in Themes & Density (Generated)",
        "",
        "| Theme | Enum | Tokens | Rules |",
        "|---|---|---|---|",
    ]
    builtin_macro = {
        "light": "LNV_BUILTIN_THEME_LIGHT",
        "dark": "LNV_BUILTIN_THEME_DARK",
        "highContrast": "LNV_BUILTIN_THEME_HIGH_CONTRAST",
    }
    for t in model["themes"]:
        lines.append(
            f"| {t['name']} | `{builtin_macro[t['builtin']]}` | {len(t['tokens'])} | {len(t['rules'])} |"
        )
    lines += ["", TOKEN_USE, ""] + token_table(model)

    lines += [
        "",
        "## 11. Public C API Module Index (Generated)",
        "",
        "Full signatures live in `llms-full.txt`, `schemas/api.schema.json`, and `docs/api/reference/`.",
        "",
        "| Module | Headers | Functions | Types |",
        "|---|---|---|---|",
    ]
    for mod, info in sorted(api_schema.get("x-modules", {}).items()):
        hdrs = ", ".join(f"`{h}`" for h in info["headers"])
        lines.append(f"| `{mod}` | {hdrs} | {len(info['functions'])} | {len(info['types'])} |")

    lines.append("")
    return "\n".join(lines)


def gen_llms_txt(model, api_schema):
    lines = [
        "# Lunivect",
        "",
        "> Native C17/C++17 cross-platform UI & graphics framework (MIT). Generated by `tools/metagen/metagen.py`; do not edit.",
        "",
        "## Primary AI Guides",
        "- [SKILL.md](SKILL.md): Mandatory rules, minimal runnable C17 app, Layout v1 `.lnvl` syntax & 11 UI patterns, Audio/Media/Layout C17 patterns, error & diagnostic codes, and widget quick reference.",
        "- [llms-full.txt](llms-full.txt): Complete single-file reference of all Phase 3 widgets, properties, events, themes, error codes, Layout v1 diagnostics, and public C API signatures.",
        "- [Feature Matrix](docs/status/feature-matrix.md): Ground-truth implementation status per module (check before using an API).",
        "",
        "## Machine-Readable Schemas & Layout Specs",
        "- [schemas/api.schema.json](schemas/api.schema.json): Public C API functions and types across all headers.",
        "- [schemas/widgets.schema.json](schemas/widgets.schema.json): Built-in widgets, hierarchy, content models, and states.",
        "- [schemas/properties.schema.json](schemas/properties.schema.json): Built-in widget properties, types, defaults, and flags.",
        "- [schemas/events.schema.json](schemas/events.schema.json): Built-in widget events, macros, and routing.",
        "- [schemas/layout.schema.json](schemas/layout.schema.json): Layout v1 `.lnvl` JSON-equivalent Draft 2020-12 schema.",
        "- [specs/layout.ebnf](specs/layout.ebnf): Frozen Normative Layout v1 grammar.",
        "- [specs/lnvlb-format.md](specs/lnvlb-format.md): Compiled `.lnvlb` binary format specification.",
        "",
        "## API Reference by Module",
    ]
    for mod in sorted(api_schema.get("x-modules", {})):
        lines.append(f"- [{mod}](docs/api/reference/{mod}.md): Public C API reference for `{mod}`.")
    lines += [
        "",
        "## Built-in Widgets",
        "- [Widget Index](docs/api/widgets/README.md): Overview of all built-in widgets.",
    ]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        lines.append(f"- [{wname}](docs/api/widgets/{wname}.md): {w['summary']}")
    lines += [
        "",
        "## Examples & Cross-Cutting Architecture",
        "- [apps/player-demo/ui/player.lnvl](apps/player-demo/ui/player.lnvl): Phase 3 player demo combining `.lnvl`/`.lnvlb`, virtualized 20k `ListView`, `SplitView`, Media decoding, Audio DSP/BITPERFECT, waveform & FFT `Canvas`.",
        "- [examples/layout-demo/main.c](examples/layout-demo/main.c): Layout v1 `.lnvl`/`.lnvlb` dual-path loader and live hot reload demo.",
        "- [apps/gallery/main.c](apps/gallery/main.c): Widget Gallery with the built-in widgets, themes, densities, and multi-window support.",
        "- [examples/custom-widget/log_view.c](examples/custom-widget/log_view.c): A complete widget of an application: ten million lines, selection, keys, touch, screen readers, themes, used in `.lnvl`.",
        "- [examples/widget-test-host/host.h](examples/widget-test-host/host.h): Tests widgets without a window: input, frames, pictures. Copy the two files.",
        "- [examples/hello-ui/main.c](examples/hello-ui/main.c): Standalone App + UI window with custom title bar and commands.",
        "- [examples/embed-ui/main.c](examples/embed-ui/main.c): Host-driven offscreen UI loop without Platform/App.",
        "- [docs/api/01-c-api-conventions.md](docs/api/01-c-api-conventions.md): Naming, error codes, ownership, and thread conventions.",
        "- [docs/architecture/07-memory-and-lifetime.md](docs/architecture/07-memory-and-lifetime.md): Handle tables, allocators, and object lifetimes.",
        "- [docs/architecture/08-threading.md](docs/architecture/08-threading.md): Owner-thread and cross-thread posting rules.",
        "",
    ]
    return "\n".join(lines)


def gen_llms_full_txt(model, api_schema, result_codes):
    ids = model["ids"]
    modules = sorted(api_schema.get("x-modules", {}).items())
    lines = [
        "# Lunivect Complete Reference (llms-full.txt v1, Phase 3)",
        "",
        "> Generated by `tools/metagen/metagen.py` from `metadata/`, `include/lunivect/`, and `schemas/api.schema.json`. Do not edit.",
        "> For mandatory rules and runnable examples, read `SKILL.md` first.",
        "",
        "## Contents",
        "",
        "- [Error Codes](#error-codes)",
        "- [Built-in Widgets](#built-in-widgets)",
        "- [Built-in Themes & Tokens](#built-in-themes--tokens)",
        "- [Public C API Signatures](#public-c-api-signatures)",
    ]
    for mod, info in modules:
        lines.append(f"  - [Module {mod}](#module-{mod}) ({len(info['functions'])} functions, {len(info['types'])} types)")
    lines += [
        "",
        "## Error Codes",
        "",
        "Source: `include/lunivect/core/base.h`",
        "",
    ]
    for name, val, desc in result_codes:
        lines.append(f"- `{name}` = `{val}`: {desc}")

    lines += ["", "## Built-in Widgets", ""]
    for wname in model["ordered_widgets"]:
        w = model["widgets"][wname]
        base = w["_base"] or "none"
        lines.append(
            f"### {wname} (`LNV_WIDGET_{to_upper_snake(wname)}` = {ids['widgets'][wname]})"
        )
        lines.append(
            f"- Base: `{base}` | Category: `{w['category']}` | Content: `{w['content']}` | "
            f"Focusable: `{str(bool(w.get('focusable', False))).lower()}` | Abstract: `{str(bool(w.get('abstract', False))).lower()}`"
        )
        lines.append(f"- Summary: {w['summary']}")
        if w["properties"]:
            lines.append("- Own properties:")
            for p in w["properties"]:
                flags = [k for k in ("attached", "inherits", "bindable", "animatable") if p.get(k)]
                extra = []
                if p.get("values"):
                    extra.append("values=" + "/".join(p["values"]))
                if "min" in p:
                    extra.append(f"min={p['min']}")
                if "max" in p:
                    extra.append(f"max={p['max']}")
                if flags:
                    extra.append("flags=" + ",".join(flags))
                ext_s = f" [{'; '.join(extra)}]" if extra else ""
                lines.append(
                    f"  - `{p['_full_name']}` (`LNV_PROP_{to_upper_snake(p['_full_name'])}`): "
                    f"`{p['type']}` default=`{json.dumps(p['default'])}`{ext_s} — {p.get('doc', '')}"
                )
        if w.get("events"):
            lines.append("- Events:")
            for ev in w["events"]:
                lines.append(
                    f"  - `{ev['name']}` (`{event_macro_name(ev['name'])}`, routing=`{ev['routing']}`): {ev.get('doc', '')}"
                )
        if w.get("states"):
            lines.append("- States: " + ", ".join(f"`{s}`" for s in w["states"]))
        lines.append("")

    lines += ["## Built-in Themes & Tokens", ""]
    for t in model["themes"]:
        lines.append(f"### {t['name']} (`{t['builtin']}`)")
        for tk in t["tokens"]:
            lines.append(f"- `{tk['name']}` (`{tk['type']}`): `{json.dumps(tk['value'])}` — {model['token_purposes'][tk['name']].strip()}")
        lines.append("")

    lines += ["## Public C API Signatures", ""]
    for mod, info in modules:
        lines.append(f"### Module {mod}")
        lines.append("")
        lines.append("Headers: " + ", ".join(f"`{h}`" for h in info["headers"]))
        lines.append("")
        if info["types"]:
            lines.append("Types: " + ", ".join(f"`{t['name']}`" for t in info["types"]))
            lines.append("")
        if info["functions"]:
            lines.append("```c")
            for fn in info["functions"]:
                lines.append(fn["signature"] + ";")
            lines.append("```")
            lines.append("")

    return "\n".join(lines)


def write_text_lf(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)


def run_generate(root, out_root, update_ids=False):
    model = load_and_validate(root, update_ids=update_ids)
    written = []

    if update_ids:
        ids_path = out_root / "metadata" / "ids.json"
        write_text_lf(ids_path, json.dumps(model["ids"], indent=2) + "\n")
        written.append(ids_path)

    # 1. Public widget IDs header (write first so api.schema.json sees the current header if out_root == root)
    ui_widgets_h = out_root / "include" / "lunivect" / "ui_widgets.h"
    write_text_lf(ui_widgets_h, gen_ui_widgets_h(model))
    written.append(ui_widgets_h)

    # 2. C tables
    wt_c = out_root / "src" / "ui" / "generated" / "widget_tables.c"
    write_text_lf(wt_c, gen_widget_tables_c(model))
    written.append(wt_c)

    bt_c = out_root / "src" / "ui" / "generated" / "builtin_themes.c"
    write_text_lf(bt_c, gen_builtin_themes_c(model))
    written.append(bt_c)

    ls_c = out_root / "src" / "layout" / "sema" / "generated" / "layout_schema_tables.c"
    write_text_lf(ls_c, gen_layout_schema_tables_c(model))
    written.append(ls_c)

    # 3. JSON Schemas
    schemas = gen_schemas(model, root, out_root)
    for fname, obj in schemas.items():
        p = out_root / "schemas" / fname
        write_text_lf(p, json.dumps(obj, indent=2, ensure_ascii=False) + "\n")
        written.append(p)

    # 4. Widget reference docs
    docs = gen_widget_docs(model)
    for fname, md in docs.items():
        p = out_root / "docs" / "api" / "widgets" / fname
        write_text_lf(p, md)
        written.append(p)

    tokens_md = out_root / "docs" / "api" / "theme-tokens.md"
    write_text_lf(tokens_md, gen_token_docs(model))
    written.append(tokens_md)

    # 5. AI intermediate index & top-level AI documentation (T2-AI-01)
    ai_p = out_root / "metadata" / "generated" / "ai_index.json"
    write_text_lf(ai_p, json.dumps(gen_ai_index(model), indent=2, ensure_ascii=False) + "\n")
    written.append(ai_p)

    result_codes = parse_result_codes(root)
    api_schema = schemas["api.schema.json"]
    for fname, content in (
        ("SKILL.md", gen_skill_md(model, api_schema, result_codes)),
        ("llms.txt", gen_llms_txt(model, api_schema)),
        ("llms-full.txt", gen_llms_full_txt(model, api_schema, result_codes)),
    ):
        p = out_root / fname
        write_text_lf(p, content)
        written.append(p)

    return written


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=pathlib.Path, default=ROOT, help="Repository root containing metadata/")
    ap.add_argument("--out", type=pathlib.Path, required=True, help="Output root directory")
    ap.add_argument("--update-ids", action="store_true", help="Append new names to metadata/ids.json")
    a = ap.parse_args(argv)
    try:
        written = run_generate(a.root.resolve(), a.out.resolve(), update_ids=a.update_ids)
    except MetagenError as e:
        print(f"metagen: error: {e}", file=sys.stderr)
        return 1
    print(f"metagen: generated {len(written)} files under {a.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
