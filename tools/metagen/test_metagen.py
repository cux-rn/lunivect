#!/usr/bin/env python3
"""Self-tests for tools/metagen/metagen.py (T2-META-01, RFC-0011 §13.3).

Every validation rule has a deliberate-violation negative test, plus:
  - append-only ids.json enforcement (delete, renumber, duplicate, missing without --update-ids);
  - deterministic regeneration across two independent output directories;
  - real repository metadata verification (24 widgets, 3 themes, C17/C++17 header hygiene, no JSON parser);
  - randomized mutation parser smoke test (no unhandled exceptions).

Usage: python tools/metagen/test_metagen.py
SPDX-License-Identifier: MIT
"""
import copy
import json
import pathlib
import random
import shutil
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import metagen  # noqa: E402


def make_minimal_workspace(tmp):
    """Create a valid minimal metadata workspace (Node + Control + Sample + Light theme)."""
    meta = tmp / "metadata"
    (meta / "widgets").mkdir(parents=True)
    (meta / "themes").mkdir(parents=True)
    shutil.copy(ROOT / "metadata" / "metadata.schema.json", meta / "metadata.schema.json")
    shutil.copy(ROOT / "metadata" / "theme.schema.json", meta / "theme.schema.json")

    node = {
        "name": "Node",
        "since": "0.1",
        "stability": "experimental",
        "category": "basic",
        "summary": "Base UI node.",
        "base": None,
        "abstract": True,
        "content": "none",
        "properties": [
            {"name": "opacity", "type": "Float", "default": 1.0, "min": 0.0, "max": 1.0, "animatable": True, "affects": ["render"]},
            {"name": "background", "type": "Brush", "default": "#00000000", "affects": ["render"]},
        ],
    }
    control = {
        "name": "Control",
        "since": "0.1",
        "stability": "experimental",
        "category": "basic",
        "summary": "Base interactive control.",
        "base": "Node",
        "abstract": True,
        "content": "none",
        "properties": [
            {"name": "enabled", "type": "Bool", "default": True, "affects": ["render", "semantics"]},
        ],
        "states": ["hover", "disabled"],
    }
    sample = {
        "name": "Sample",
        "since": "0.1",
        "stability": "experimental",
        "category": "input",
        "summary": "Sample test widget.",
        "base": "Control",
        "content": "none",
        "focusable": True,
        "properties": [
            {"name": "text", "type": "String", "default": "", "affects": ["measure", "render"]},
            {"name": "mode", "type": "Enum", "values": ["normal", "compact"], "default": "normal", "affects": ["measure"]},
            {"name": "flags", "type": "Flags", "values": ["a", "b"], "default": ["a"], "affects": ["render"]},
            {"name": "icon", "type": "ImageRef", "default": None, "affects": ["render"]},
        ],
        "events": [
            {"name": "onClick", "routing": "bubble", "args": "LnvClickEventArgs", "doc": "Fired on click."},
        ],
        "semantics": {"role": "button", "nameFrom": "text"},
    }
    theme = {
        "name": "Test Light",
        "builtin": "light",
        "tokens": [
            {"name": "color.bg", "type": "Color", "value": "#FFFFFFFF"},
            {"name": "size.opacity", "type": "Float", "value": 0.5},
        ],
        "rules": [
            {
                "widget": "Sample",
                "states": ["hover"],
                "setters": [
                    {"property": "background", "token": "color.bg", "transition": "100ms", "easing": "standard"},
                    {"property": "opacity", "value": 0.9},
                ],
            }
        ],
    }
    purposes = {"color.bg": "Behind | everything.", "size.opacity": "How opaque a sample is."}
    for obj in (node, control, sample):
        (meta / "widgets" / f"{obj['name']}.json").write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")
    (meta / "theme_tokens.json").write_text(json.dumps(purposes, indent=2) + "\n", encoding="utf-8")
    (meta / "themes" / "light.json").write_text(json.dumps(theme, indent=2) + "\n", encoding="utf-8")

    # Seed valid ids.json
    metagen.run_generate(tmp, tmp, update_ids=True)
    return tmp


def expect_reject(label, mutator, update_ids=False):
    with tempfile.TemporaryDirectory() as d:
        tmp = make_minimal_workspace(pathlib.Path(d))
        mutator(tmp)
        try:
            metagen.load_and_validate(tmp, update_ids=update_ids)
        except metagen.MetagenError:
            return
        raise AssertionError(f"FAIL [{label}]: expected MetagenError, but validation succeeded")


def edit_json(path, fn):
    obj = json.loads(path.read_text(encoding="utf-8"))
    obj = fn(obj)
    path.write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")


def test_negative_rules():
    # 1. Unknown fields (widget, property, event, semantics, theme)
    expect_reject(
        "unknown widget field",
        lambda t: edit_json(t / "metadata/widgets/Sample.json", lambda o: {**o, "unknownField": 123}),
    )
    expect_reject(
        "unknown property field",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "bogusPropKey": True}] + o["properties"][1:]},
        ),
    )
    expect_reject(
        "unknown theme field",
        lambda t: edit_json(t / "metadata/themes/light.json", lambda o: {**o, "extraKey": 1}),
    )

    # 2. Unknown property type
    expect_reject(
        "unknown property type",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": o["properties"] + [{"name": "weird", "type": "Vector9D", "default": 0}]},
        ),
        update_ids=True,
    )

    # 3. Filename mismatch / duplicate widget name
    expect_reject(
        "widget filename mismatch",
        lambda t: (t / "metadata/widgets/WrongName.json").write_text(
            (t / "metadata/widgets/Sample.json").read_text(encoding="utf-8"), encoding="utf-8"
        ),
        update_ids=True,
    )

    # 4. Duplicate property name in same widget
    expect_reject(
        "duplicate property name",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": o["properties"] + [copy.deepcopy(o["properties"][0])]},
        ),
    )

    # 5. Duplicate event name in same widget
    expect_reject(
        "duplicate event name",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "events": o["events"] + [copy.deepcopy(o["events"][0])]},
        ),
    )

    # 6. Same-name property conflicting type across two widgets
    def add_conflicting_widget(t):
        other = {
            "name": "Other",
            "since": "0.1",
            "stability": "experimental",
            "category": "basic",
            "summary": "Widget with conflicting text property type.",
            "base": "Control",
            "content": "none",
            "properties": [{"name": "text", "type": "Int32", "default": 0}],
        }
        (t / "metadata/widgets/Other.json").write_text(json.dumps(other, indent=2) + "\n", encoding="utf-8")

    expect_reject("same-name property type conflict", add_conflicting_widget, update_ids=True)

    # 7. Numeric min/max violations
    expect_reject(
        "default below min",
        lambda t: edit_json(
            t / "metadata/widgets/Node.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "default": -0.5}] + o["properties"][1:]},
        ),
    )
    expect_reject(
        "default above max",
        lambda t: edit_json(
            t / "metadata/widgets/Node.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "default": 1.5}] + o["properties"][1:]},
        ),
    )
    expect_reject(
        "min > max",
        lambda t: edit_json(
            t / "metadata/widgets/Node.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "min": 2.0, "max": 1.0}] + o["properties"][1:]},
        ),
    )
    expect_reject(
        "min on non-numeric type",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "min": 0}] + o["properties"][1:]},
        ),
    )

    # 8. Enum / Flags violations
    expect_reject(
        "enum default not in values",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": [o["properties"][0], {**o["properties"][1], "default": "missing"}] + o["properties"][2:]},
        ),
    )
    expect_reject(
        "flags > 32 values",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {
                **o,
                "properties": o["properties"][:2]
                + [{"name": "flags", "type": "Flags", "values": [f"f{i}" for i in range(33)], "default": []}]
                + o["properties"][3:],
            },
        ),
    )
    expect_reject(
        "values on non-enum type",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "values": ["a"]}] + o["properties"][1:]},
        ),
    )

    # 9. Ref type non-null default
    expect_reject(
        "ImageRef non-null default",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": o["properties"][:3] + [{"name": "icon", "type": "ImageRef", "default": "foo.png"}]},
        ),
    )

    # 10. Invalid typed literals
    for bad_type, bad_val in (
        ("Length", "12km"),
        ("Color", "#12345"),
        ("Duration", "-5ms"),
        ("Easing", "cubic-bezier(1.5, 0, 0.5, 1)"),
        ("Brush", {"linear": [[0, 0], [1, 1]], "stops": [[0.0, "#FFFFFF"]]}),
        ("Tracks", ["auto", "badunit"]),
        ("Thickness", [1, 2, 3]),
        ("Transform2D", [1, 0, 0, 1]),
        ("Shadows", {"y": 4, "color": "#000000FF"}),
        ("Shadows", [{"y": 4}]),
        ("Shadows", [{"blur": -1, "color": "#000000FF"}]),
        ("Shadows", [{"y": True, "color": "#000000FF"}]),
        ("Shadows", [{"inset": 1, "color": "#000000FF"}]),
        ("Shadows", [{"type": "blur", "color": "#000000FF"}]),
        ("Shadows", [{"glow": 1, "color": "#000000FF"}]),
        ("Shadows", [{"color": "#000000FF"}] * 9),
        ("Filters", [{"sigma": 4}]),
        ("Filters", [{"type": "blurr", "sigma": 4}]),
        ("Filters", [{"type": "blur"}]),
        ("Filters", [{"type": "blur", "sigma": -1}]),
        ("Filters", [{"type": "blur", "sigma": 1, "amount": 1}]),
        ("Filters", [{"type": "noise", "amount": 1.5}]),
        ("Filters", [{"type": "noise", "amount": 1, "seed": -1}]),
        ("Filters", [{"type": "bloom", "intensity": 1}]),
        ("Filters", [{"type": "bloom", "radius": 1, "threshold": 1.5}]),
        ("Filters", [{"type": "bloom", "radius": 1, "tint": "white"}]),
        ("Filters", [{"type": "matrix", "m": [1, 0, 0]}]),
        ("Filters", [{"type": "blur", "sigma": 1}] * 17),
    ):
        expect_reject(
            f"invalid {bad_type} literal",
            lambda t, bt=bad_type, bv=bad_val: edit_json(
                t / "metadata/widgets/Sample.json",
                lambda o: {**o, "properties": o["properties"] + [{"name": "badProp", "type": bt, "default": bv}]},
            ),
            update_ids=True,
        )

    # 10b. Shadows and filters that are fine: missing keys get their defaults
    shadow = metagen.parse_shadows([{"y": 4, "color": "#00000066"}, {"color": "#FFFFFFFF", "inset": True}], "test")
    assert shadow[0]["y"] == 4.0 and shadow[0]["blur"] == 0.0 and shadow[0]["inset"] is False and shadow[1]["inset"] is True
    assert metagen.parse_shadows([], "test") == [] and metagen.parse_filters([], "test") == []
    assert len(metagen.parse_filters([{"type": "blur", "sigma": 1}] * 16, "test")) == 16
    bloom = metagen.parse_filters([{"type": "bloom", "radius": 12}], "test")
    assert bloom == [("bloom", {"radius": 12.0, "intensity": 1.0, "threshold": 0.0, "softKnee": 0.5, "tint": (255, 255, 255, 255)})]
    assert "LNV_FLT_BLOOM_(12.0f, 1.0f, 0.0f, 0.5f, 255u, 255u, 255u, 255u)" in metagen.c_list_decl("Filters", bloom, "sym")

    # 11. animatable on unsupported type
    expect_reject(
        "animatable on String",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "animatable": True}] + o["properties"][1:]},
        ),
    )
    expect_reject(
        "animatable on Bool",
        lambda t: edit_json(
            t / "metadata/widgets/Control.json",
            lambda o: {**o, "properties": [{**o["properties"][0], "animatable": True}]},
        ),
    )

    # 12. Base class missing / inheritance cycle / non-Node null base
    expect_reject(
        "unknown base class",
        lambda t: edit_json(t / "metadata/widgets/Sample.json", lambda o: {**o, "base": "DoesNotExist"}),
    )
    expect_reject(
        "non-Node null base",
        lambda t: edit_json(t / "metadata/widgets/Sample.json", lambda o: {**o, "base": None}),
    )

    def make_cycle(t):
        a = {
            "name": "CycleA", "since": "0.1", "stability": "experimental", "category": "basic",
            "summary": "Cycle A.", "base": "CycleB", "content": "none", "properties": [],
        }
        b = {
            "name": "CycleB", "since": "0.1", "stability": "experimental", "category": "basic",
            "summary": "Cycle B.", "base": "CycleA", "content": "none", "properties": [],
        }
        (t / "metadata/widgets/CycleA.json").write_text(json.dumps(a) + "\n", encoding="utf-8")
        (t / "metadata/widgets/CycleB.json").write_text(json.dumps(b) + "\n", encoding="utf-8")

    expect_reject("inheritance cycle A <-> B", make_cycle, update_ids=True)
    expect_reject(
        "self inheritance cycle",
        lambda t: edit_json(t / "metadata/widgets/Sample.json", lambda o: {**o, "base": "Sample"}),
    )

    # 13. Non-existent examples file
    expect_reject(
        "missing example file",
        lambda t: edit_json(t / "metadata/widgets/Sample.json", lambda o: {**o, "examples": ["examples/nonexistent.c"]}),
    )

    # 14. semantics.nameFrom unknown property
    expect_reject(
        "semantics.nameFrom unknown property",
        lambda t: edit_json(
            t / "metadata/widgets/Sample.json",
            lambda o: {**o, "semantics": {"role": "button", "nameFrom": "noSuchProp"}},
        ),
    )

    # 15. Theme validation errors
    expect_reject(
        "theme unknown widget",
        lambda t: edit_json(
            t / "metadata/themes/light.json",
            lambda o: {**o, "rules": [{**o["rules"][0], "widget": "GhostWidget"}]},
        ),
    )
    expect_reject(
        "theme unknown property",
        lambda t: edit_json(
            t / "metadata/themes/light.json",
            lambda o: {**o, "rules": [{"widget": "Sample", "setters": [{"property": "noSuchProp", "value": 1}]}]},
        ),
    )
    expect_reject(
        "theme unknown token",
        lambda t: edit_json(
            t / "metadata/themes/light.json",
            lambda o: {**o, "rules": [{"widget": "Sample", "setters": [{"property": "background", "token": "missing.tok"}]}]},
        ),
    )
    expect_reject(
        "theme incompatible token type",
        lambda t: edit_json(
            t / "metadata/themes/light.json",
            lambda o: {**o, "rules": [{"widget": "Sample", "setters": [{"property": "opacity", "token": "color.bg"}]}]},
        ),
    )
    expect_reject(
        "theme setter with both token and value",
        lambda t: edit_json(
            t / "metadata/themes/light.json",
            lambda o: {**o, "rules": [{"widget": "Sample", "setters": [{"property": "background", "token": "color.bg", "value": "#FFFFFFFF"}]}]},
        ),
    )

    # 16. ids.json append-only rules
    def add_new_widget(t):
        nw = {
            "name": "Extra", "since": "0.1", "stability": "experimental", "category": "basic",
            "summary": "Newly added widget.", "base": "Control", "content": "none", "properties": [],
        }
        (t / "metadata/widgets/Extra.json").write_text(json.dumps(nw) + "\n", encoding="utf-8")

    expect_reject("ids.json missing entry without --update-ids", add_new_widget, update_ids=False)

    # Direct check_ids_append_only negative tests: delete, renumber, duplicate, out-of-range
    old = {"widgets": {"Node": 1, "Control": 2}, "properties": {"x": 1}, "events": {}, "custom_states": {}}
    for label, mutated in (
        ("deleted ID", {"widgets": {"Node": 1}, "properties": {"x": 1}, "events": {}, "custom_states": {}}),
        ("renumbered ID", {"widgets": {"Node": 1, "Control": 3}, "properties": {"x": 1}, "events": {}, "custom_states": {}}),
        ("duplicate ID", {"widgets": {"Node": 1, "Control": 2, "Dup": 2}, "properties": {"x": 1}, "events": {}, "custom_states": {}}),
        ("out-of-range ID", {"widgets": {"Node": 1, "Control": 2, "Big": 0x10000}, "properties": {"x": 1}, "events": {}, "custom_states": {}}),
    ):
        try:
            metagen.check_ids_append_only(old, mutated)
        except metagen.MetagenError:
            pass
        else:
            raise AssertionError(f"FAIL [ids.json {label}]: expected MetagenError")

    # Positive append-only check: adding Extra with --update-ids keeps all old IDs unchanged
    with tempfile.TemporaryDirectory() as d:
        tmp = make_minimal_workspace(pathlib.Path(d))
        before = json.loads((tmp / "metadata/ids.json").read_text(encoding="utf-8"))
        add_new_widget(tmp)
        metagen.run_generate(tmp, tmp, update_ids=True)
        after = json.loads((tmp / "metadata/ids.json").read_text(encoding="utf-8"))
        for k, v in before["widgets"].items():
            assert after["widgets"][k] == v, f"existing widget ID for {k} changed"
        assert after["widgets"]["Extra"] == max(before["widgets"].values()) + 1

    print("PASS: all negative validation & append-only ID tests")


def test_theme_token_purposes():
    """Each token says what it is for, in metadata/theme_tokens.json, and each theme has all of them."""
    def purposes(fn):
        return lambda t: edit_json(t / "metadata" / "theme_tokens.json", fn)

    expect_reject("token without a purpose", purposes(lambda o: {k: v for k, v in o.items() if k != "size.opacity"}))
    expect_reject("empty purpose", purposes(lambda o: {**o, "color.bg": "  "}))
    expect_reject("purpose that is not a string", purposes(lambda o: {**o, "color.bg": 1}))
    expect_reject("purpose of a token that no theme has", purposes(lambda o: {**o, "color.gone": "Nothing."}))
    expect_reject("no purposes at all", lambda t: (t / "metadata" / "theme_tokens.json").unlink())

    def second_theme(change):
        def fn(t):
            themes = t / "metadata" / "themes"
            obj = json.loads((themes / "light.json").read_text(encoding="utf-8"))
            obj["name"], obj["builtin"] = "Test Dark", "dark"
            change(obj)
            (themes / "dark.json").write_text(json.dumps(obj), encoding="utf-8")
        return fn

    expect_reject("theme without a token of another", second_theme(lambda o: o["tokens"].append(
        {"name": "size.other", "type": "Float", "value": 1.0})))
    expect_reject("token with another type in another theme", second_theme(lambda o: o["tokens"][1].update(
        {"type": "Int32", "value": 1})))

    with tempfile.TemporaryDirectory() as d:
        tmp = make_minimal_workspace(pathlib.Path(d))
        second_theme(lambda o: o["tokens"][0].update({"value": "#11223380"}))(tmp)
        metagen.run_generate(tmp, tmp, update_ids=False)
        row = "| `color.bg` | Color | Behind \\| everything. | `#FFFFFF` | `#11223380` |"
        for name in ("docs/api/theme-tokens.md", "SKILL.md"):
            text = (tmp / name).read_text(encoding="utf-8")
            assert row in text, f"{name}: no row {row!r}"
        assert "| Token | Type | Use it for | Test Light | Test Dark |" in text

    table = (ROOT / "docs" / "api" / "theme-tokens.md").read_text(encoding="utf-8")
    skill = (ROOT / "SKILL.md").read_text(encoding="utf-8")
    model = metagen.load_and_validate(ROOT, update_ids=False)
    for tok in model["themes"][0]["tokens"]:
        assert f"\n| `{tok['name']}` | " in table and f"\n| `{tok['name']}` | " in skill, f"{tok['name']} is not in the tables"
    print("PASS: every theme token says what it is for, and the tables have it")


def test_names():
    for name, snake in (("GlassView", "glass_view"), ("Viewport3D", "viewport3d"), ("Scene3DView", "scene3d_view"), ("UIText", "ui_text"),
                        ("Layer2Data", "layer2_data"), ("ScrollView.axis", "scroll_view_axis")):
        assert metagen.to_snake(name) == snake, (name, metagen.to_snake(name))


def test_registration_groups():
    """The groups come from lnv_ui_register_layout_widgets and the other three, and the comments in ui.h have to say the same."""
    groups = metagen.registration_groups(ROOT)
    assert [len(groups[g]) for g in metagen.REG_GROUP_NAMES] == [7, 14, 8, 13], groups
    assert groups["LNV_WIDGETS_PRO"][-4:] == ["ToolBar", "StatusBar", "CommandPalette", "MenuBar"]
    index = (ROOT / "docs" / "api" / "widgets" / "README.md").read_text(encoding="utf-8")
    assert "| `LNV_WIDGETS_PRO` | 13 | " in index
    skill = (ROOT / "SKILL.md").read_text(encoding="utf-8")
    for w in ("ToolBar", "MenuBar"):
        assert f"| `{w}` | `LNV_WIDGET_" in skill and "`LNV_WIDGETS_PRO`" in skill.split(f"| `{w}` | ")[1].split("\n")[0]
    assert "`lnv_ui_register_widget_calendar`" in skill.split("| `Calendar` | ")[1].split("\n")[0]

    pro, extended, header = "src/ui/widgets/group_pro.c", "src/ui/widgets/group_extended.c", "include/lunivect/ui.h"

    def copy_sources(changed=None, change=None):
        def fn(t):
            for rel in ("src/ui/ui_layout.c", "src/ui/widgets/group_basic.c", extended, pro, header):
                p = t / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                old = (ROOT / rel).read_text(encoding="utf-8")
                p.write_text(change(old) if rel == changed else old, encoding="utf-8")
        return fn

    def swap(a, b):
        def fn(s):
            assert a in s, a
            return s.replace(a, b, 1)
        return fn

    with tempfile.TemporaryDirectory() as d:
        tmp = make_minimal_workspace(pathlib.Path(d))
        copy_sources()(tmp)
        metagen.load_and_validate(tmp, update_ids=False)
    expect_reject("ui.h names a widget that the group does not have", copy_sources(header, swap("MenuBar (13", "MenuBa (13")))
    expect_reject("ui.h has the wrong number", copy_sources(header, swap("MenuBar (13", "MenuBar (12")))
    expect_reject("a widget more in the code", copy_sources(pro, swap(
        "lnv_ui_register_widget_menu_bar,", "lnv_ui_register_widget_menu_bar, lnv_ui_register_widget_calendar,")))
    expect_reject("a widget less in the code", copy_sources(pro, swap("lnv_ui_register_widget_status_bar, ", "")))
    expect_reject("a group that cannot be read", copy_sources(extended, swap(
        "LnvResult lnv_ui_register_extended_widgets(", "LnvResult lnv_ui_register_more_widgets(")))
    print("PASS: registration groups are those of the code, and ui.h says the same")


def test_real_repo_and_determinism():
    model = metagen.load_and_validate(ROOT, update_ids=False)
    expected_widgets = len(list((ROOT / "metadata" / "widgets").glob("*.json")))
    assert len(model["widgets"]) == expected_widgets, (
        f"expected {expected_widgets} built-in widgets, got {len(model['widgets'])}"
    )
    assert len(model["themes"]) == 3, f"expected 3 built-in themes, got {len(model['themes'])}"
    assert model["ids"]["events"]["onClick"] == 14
    assert model["ids"]["events"]["onScroll"] == 20
    assert model["ids"]["events"]["onChange"] >= 256

    with tempfile.TemporaryDirectory() as d1, tempfile.TemporaryDirectory() as d2:
        p1, p2 = pathlib.Path(d1), pathlib.Path(d2)
        w1 = metagen.run_generate(ROOT, p1, update_ids=False)
        w2 = metagen.run_generate(ROOT, p2, update_ids=False)
        rel1 = sorted(p.relative_to(p1).as_posix() for p in w1)
        rel2 = sorted(p.relative_to(p2).as_posix() for p in w2)
        assert rel1 == rel2, "non-deterministic file list"
        checked = json.loads((ROOT / "tools" / "checks" / "generated.json").read_text(encoding="utf-8"))
        checked = {o for g in checked["generators"] for o in g["outputs"]}
        assert not set(rel1) - checked, f"not in tools/checks/generated.json: {sorted(set(rel1) - checked)}"
        for rel in rel1:
            b1 = (p1 / rel).read_bytes()
            b2 = (p2 / rel).read_bytes()
            assert b1 == b2, f"non-deterministic output: {rel}"
            assert b"\r\n" not in b1, f"CRLF emitted in {rel}"
            assert not b1.startswith(b"\xef\xbb\xbf"), f"UTF-8 BOM emitted in {rel}"

        # Verify generated C files never embed or reference a JSON parser
        for c_rel in ("src/ui/generated/widget_tables.c", "src/ui/generated/builtin_themes.c"):
            txt = (p1 / c_rel).read_text(encoding="utf-8")
            assert "json" not in txt.lower() or "metadata/" in txt.lower()
            assert "#include <json" not in txt and "cJSON" not in txt and "yyjson" not in txt

        # Verify schemas/layout.schema.json uses $ref deduplication and enforces unevaluatedProperties
        lschema = json.loads((p1 / "schemas/layout.schema.json").read_text(encoding="utf-8"))
        defs = lschema["$defs"]
        for key in ("CommonNodeFields", "AttachedProps", "Base_Node", "EventHandler", "Val_Length"):
            assert key in defs, f"expected deduplicated $defs/{key} in layout.schema.json"
        w_btn = defs["Widget_Button"]
        assert "allOf" in w_btn and w_btn.get("unevaluatedProperties") is False
        assert "width" not in w_btn["properties"], "inherited Node.width must be referenced via allOf, not duplicated"
        try:
            import jsonschema
            v = jsonschema.Draft202012Validator(lschema)
            v.check_schema(lschema)
            v.validate({"$type": "Button", "text": "Play", "width": "120dp", "Grid.row": 1, "onClick": "play"})
            bad_ok = False
            try:
                v.validate({"$type": "Button", "unknownBogusField": 123})
            except jsonschema.ValidationError:
                bad_ok = True
            assert bad_ok, "layout.schema.json must reject unknown widget properties via unevaluatedProperties"
        except ImportError:
            pass

    print("PASS: real repo metadata (31 widgets, 3 themes) & byte-identical determinism")


def test_mutation_parser_smoke():
    """Seeded randomized mutation smoke test on typed literal parsers and widget/theme validators."""
    rng = random.Random(20261208)
    weird_vals = [
        None, True, False, 0, -1, 1.5, float("nan"), float("inf"), "", " ",
        "0", "12dp", "-3px", "50%", "2*", "auto", "fill", "12km",
        "#FFF", "#FFFFFF", "#FFFFFFFF", "#GGGGGG",
        "0ms", "150ms", "0.5s", "-1ms", "10h",
        "linear", "standard", "cubic-bezier(0.2, 0.0, 0.0, 1.0)", "cubic-bezier(2,0,0,1)", "cubic-bezier(a,b,c,d)",
        [], [1], [1, 2], [1, 2, 3, 4], [1, 2, 3, 4, 5, 6], ["auto", "1*"], ["bad"],
        {}, {"linear": [[0, 0], [1, 1]], "stops": [[0, "#000000"], [1, "#FFFFFF"]]},
        {"linear": "bad", "stops": []}, {"extra": 1},
    ]
    all_types = list(metagen.VALUE_TYPE_C.keys())
    for _ in range(300):
        pt = rng.choice(all_types)
        val = rng.choice(weird_vals)
        vals = ["a", "b"] if pt in ("Enum", "Flags") else None
        try:
            metagen.validate_literal(pt, val, "fuzz", values=vals, min_v=0.0 if pt in metagen.NUMERIC_TYPES else None)
        except metagen.MetagenError:
            pass

    # Mutate widget JSON documents and ensure validate_widget_structure only raises MetagenError
    base_widget = json.loads((ROOT / "metadata/widgets/Button.json").read_text(encoding="utf-8"))
    for _ in range(150):
        doc = copy.deepcopy(base_widget)
        op = rng.randint(0, 5)
        if op == 0:
            doc = rng.choice([None, [], "str", 42])
        elif op == 1:
            k = rng.choice(list(doc.keys()))
            del doc[k]
        elif op == 2:
            k = rng.choice(list(doc.keys()))
            doc[k] = rng.choice(weird_vals)
        elif op == 3:
            doc[f"fuzz_{rng.randint(0, 99)}"] = rng.choice(weird_vals)
        elif op == 4 and isinstance(doc.get("properties"), list) and doc["properties"]:
            p = doc["properties"][rng.randrange(len(doc["properties"]))]
            p[rng.choice(["name", "type", "default", "min", "max", "values", "affects", "animatable"])] = rng.choice(weird_vals)
        elif op == 5 and isinstance(doc.get("events"), list) and doc["events"]:
            doc["events"][0][rng.choice(["name", "routing", "args"])] = rng.choice(weird_vals)
        try:
            metagen.validate_widget_structure(doc, "fuzz.json")
        except metagen.MetagenError:
            pass

    # Mutate theme JSON documents and ensure validate_theme_structure only raises MetagenError
    base_theme = json.loads((ROOT / "metadata/themes/light.json").read_text(encoding="utf-8"))
    for _ in range(150):
        doc = copy.deepcopy(base_theme)
        op = rng.randint(0, 5)
        if op == 0:
            doc = rng.choice([None, [], "str", 42])
        elif op == 1:
            k = rng.choice(list(doc.keys()))
            del doc[k]
        elif op == 2:
            k = rng.choice(list(doc.keys()))
            doc[k] = rng.choice(weird_vals)
        elif op == 3:
            doc[f"fuzz_{rng.randint(0, 99)}"] = rng.choice(weird_vals)
        elif op == 4 and isinstance(doc.get("tokens"), list) and doc["tokens"]:
            tk = doc["tokens"][rng.randrange(len(doc["tokens"]))]
            tk[rng.choice(["name", "type", "value"])] = rng.choice(weird_vals)
        elif op == 5 and isinstance(doc.get("rules"), list) and doc["rules"]:
            r = doc["rules"][rng.randrange(len(doc["rules"]))]
            r[rng.choice(["widget", "styleClass", "states", "setters"])] = rng.choice(weird_vals)
        try:
            metagen.validate_theme_structure(doc, "fuzz-theme.json")
        except metagen.MetagenError:
            pass

    print("PASS: randomized mutation parser smoke test (600 iterations, zero crashes)")


def test_ai_docs_generation():
    import extract_skill_examples

    skill = (ROOT / "SKILL.md").read_text(encoding="utf-8")
    llms = (ROOT / "llms.txt").read_text(encoding="utf-8")
    llms_full = (ROOT / "llms-full.txt").read_text(encoding="utf-8")

    assert "LNV_ERR_STALE_HANDLE" in skill, "SKILL.md missing generated error codes"
    assert "LNV_WIDGET_TEXT_FIELD" in skill, "SKILL.md missing generated widgets table"
    assert "LNV_BUILTIN_THEME_DARK" in skill, "SKILL.md missing generated themes table"
    assert "#define TRY(" in skill, "SKILL.md examples must check LnvResult via TRY macro"
    assert "(void)lnv_" not in skill, "SKILL.md examples must not cast fallible lnv_* calls to (void)"
    blocks = extract_skill_examples.extract_c_blocks(skill)
    assert len(blocks) >= 7, f"expected >= 7 C examples in SKILL.md v1, got {len(blocks)}"
    lnvl_blocks = extract_skill_examples.extract_lnvl_blocks(skill)
    assert len(lnvl_blocks) >= 10, f"expected >= 10 .lnvl patterns in SKILL.md v1, got {len(lnvl_blocks)}"

    assert "SKILL.md" in llms and "llms-full.txt" in llms, "llms.txt missing core links"
    assert "schemas/layout.schema.json" in llms, "llms.txt missing layout.schema.json link"
    assert "docs/api/widgets/TextField.md" in llms, "llms.txt missing widget docs"
    import re
    ref_links = re.findall(r"\((docs/api/reference/[^)#]+\.md)\)", llms)
    assert ref_links, "llms.txt missing docs/api/reference links"
    for rel_link in ref_links:
        assert (ROOT / rel_link).is_file(), f"llms.txt references missing file: {rel_link}"
    assert "## Contents" in llms_full, "llms-full.txt missing Table of Contents"
    assert "### Module ui" in llms_full, "llms-full.txt missing per-module sectioning"
    assert "### Module layout" in llms_full, "llms-full.txt missing layout module signatures"
    assert "### Module audio" in llms_full, "llms-full.txt missing audio module signatures"
    assert "lnv_ui_canvas_set_draw" in llms_full, "llms-full.txt missing public C API signatures"
    assert "lnv_render2d_image_size" in llms_full, "llms-full.txt missing Render2D C API signatures"
    assert "LNV_PROP_DOCK_SIDE" in llms_full, "llms-full.txt missing widget property macros"
    print(f"PASS: AI docs generation (SKILL.md {len(blocks)} C + {len(lnvl_blocks)} .lnvl examples, llms.txt, llms-full.txt)")


def test_multiline_comment_constant_stripping():
    with tempfile.TemporaryDirectory() as d:
        tmp = make_minimal_workspace(pathlib.Path(d))
        hdr = tmp / "include" / "lunivect" / "sample_const.h"
        hdr.parent.mkdir(parents=True, exist_ok=True)
        hdr.write_text(
            "#ifndef SAMPLE_CONST_H\n"
            "#define SAMPLE_CONST_H\n"
            "/** @stability stable */\n"
            "#define LNV_SAMPLE_SINGLE 1u /* closed on same line */\n"
            "/** @stability stable */\n"
            "#define LNV_SAMPLE_MULTI 2u /* opened here\n"
            "                               and closed on next line */\n"
            "/** @stability stable */\n"
            "#define LNV_SAMPLE_SLASH 3u // line comment\n"
            "#endif\n",
            encoding="utf-8",
        )
        metagen.run_generate(tmp, tmp, update_ids=False)
        schema = json.loads((tmp / "schemas" / "api.schema.json").read_text(encoding="utf-8"))
        consts = {
            c["name"]: c["value"]
            for mod in schema["x-modules"].values()
            for c in mod["constants"]
        }
        assert consts["LNV_SAMPLE_SINGLE"] == "1u", consts["LNV_SAMPLE_SINGLE"]
        assert consts["LNV_SAMPLE_MULTI"] == "2u", consts["LNV_SAMPLE_MULTI"]
        assert consts["LNV_SAMPLE_SLASH"] == "3u", consts["LNV_SAMPLE_SLASH"]
    real_schema = json.loads((ROOT / "schemas" / "api.schema.json").read_text(encoding="utf-8"))
    for mod in real_schema["x-modules"].values():
        for c in mod["constants"]:
            val = c.get("value", "")
            assert "/*" not in val and "//" not in val, f"comment leaked in {c['name']}: {val!r}"
            if c["name"] == "LNV_GLYPH_RASTER_COLOR":
                assert val == "1u", f"unexpected LNV_GLYPH_RASTER_COLOR value: {val!r}"
    print("PASS: multiline comment constant stripping")


def main():
    test_negative_rules()
    test_theme_token_purposes()
    test_names()
    test_registration_groups()
    test_real_repo_and_determinism()
    test_mutation_parser_smoke()
    test_ai_docs_generation()
    test_multiline_comment_constant_stripping()
    print("ALL METAGEN TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
