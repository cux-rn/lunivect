/*
 * Lunivect Inspect - read-only UI tree snapshots as text or JSON (T5-DEV-01, RFC-0026 §8.0).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/inspect.h"
#include "lunivect/text.h"
#include "lunivect/ui_machine.h"
#include "../ui/ui_class_list.h"
#include "../ui/ui_inspect_bridge.h"

#include <math.h>
#include <string.h>

#if defined(_MSC_VER)
#  define LNV_INSP_NOINLINE_ __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#  define LNV_INSP_NOINLINE_ __attribute__((noinline))
#else
#  define LNV_INSP_NOINLINE_
#endif

#define LNV_INSP_TEXT_MAX_CLUSTERS_ 80u
#define LNV_INSP_VALID_FLAGS_ \
    (LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_PROPERTIES | LNV_INSPECT_SNAP_SEMANTICS | \
     LNV_INSPECT_SNAP_HIDDEN | LNV_INSPECT_SNAP_JSON)

static const char *const lnv_insp_roles_[] = {
    "Node", "Group", "Window", "Text", "Image", "Button", "CheckBox", "RadioButton",
    "Switch", "Slider", "ProgressBar", "TextField", "ScrollView", "Tooltip", "Link", "ListView",
    "Canvas", "ListItem", "Splitter", "Menu", "MenuItem", "MenuSeparator", "Dialog", "TabList",
    "Tab", "TabPanel", "TextArea", "ComboBox", "Toast", "TreeView", "TreeItem", "TableView",
    "TableRow", "TableCell", "TableHeader", "DockSpace", "Graph", "SpinBox", "MenuBar", "ToolBar",
    "StatusBar"
};

typedef struct LnvInspFlagName_ {
    uint32_t bit;
    const char *name;
} LnvInspFlagName_;

static const LnvInspFlagName_ lnv_insp_state_bits_[] = {
    {LNV_SEM_STATE_CHECKED,            "checked"},
    {LNV_SEM_STATE_MIXED,              "mixed"},
    {LNV_SEM_STATE_EXPANDED,           "expanded"},
    {LNV_SEM_STATE_DISABLED,           "disabled"},
    {LNV_SEM_STATE_READ_ONLY,          "readonly"},
    {LNV_SEM_STATE_REQUIRED,           "required"},
    {LNV_SEM_STATE_INVALID,            "invalid"},
    {LNV_SEM_STATE_SELECTED,           "selected"},
    {LNV_SEM_STATE_FOCUSED,            "focused"},
    {LNV_SEM_STATE_HIDDEN,             "hidden"},
    {LNV_SEM_FLAG_IS_MODAL << 16,      "modal"},
    {LNV_SEM_FLAG_IS_PASSWORD << 16,   "password"},
    {LNV_SEM_FLAG_MULTISELECT << 16,   "multiselect"},
    {LNV_SEM_FLAG_HORIZONTAL << 16,    "horizontal"},
    {LNV_SEM_FLAG_VERTICAL << 16,      "vertical"},
    {LNV_SEM_FLAG_CHECKABLE << 16,     "checkable"}
};

typedef struct LnvInspEmit_ {
    uint32_t depth;
    uint32_t slot;
    uint32_t vcnt;
    const char *cls_name;
    const char *node_name;
    LnvNode node;
    LnvRect bounds;
    bool have_sem;
    bool have_bounds;
    bool is_pwd;
} LnvInspEmit_;

typedef struct LnvInspWriter_ {
    const LnvUi *ui;
    LnvStrBuf *sb;
    LnvInspectSnapshotOpts opts;
    uint32_t node_count;
    bool json;
    uint8_t trunc_kind;      /* 0 = none, 1 = max_depth, 2 = max_nodes */
    LnvResult err;
    LnvVec classes;          /* LnvUiClassView_ */
    LnvVec vids;             /* LnvSemanticId */
    LnvSemanticInfo sem;
    LnvInspEmit_ em;
    char numbuf[24];
} LnvInspWriter_;

/* ---- Compact Bounded Appenders (noinline to keep Release .text <= 8 KB) --------------------- */

static LNV_INSP_NOINLINE_ void lnv_insp_put_n_(LnvInspWriter_ *w, const char *s, size_t n)
{
    if (w->err != LNV_OK || n == 0u) return;
    if (n > w->opts.max_bytes || w->sb->len > w->opts.max_bytes - n) {
        w->err = LNV_ERR_LIMIT_EXCEEDED;
        return;
    }
    if (w->sb->data != NULL && w->sb->capacity > w->sb->len + n) {
        memcpy(w->sb->data + w->sb->len, s, n);
        w->sb->len += n;
        w->sb->data[w->sb->len] = '\0';
        return;
    }
    w->err = lnv_strbuf_append(w->sb, lnv_str_make(s, n));
}

static LNV_INSP_NOINLINE_ bool lnv_insp_str_ok_(const char *s)
{
    return s != NULL && s[0] != '\0';
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_s_(LnvInspWriter_ *w, const char *s)
{
    if (s != NULL) lnv_insp_put_n_(w, s, strlen(s));
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_c_(LnvInspWriter_ *w, char c)
{
    lnv_insp_put_n_(w, &c, 1u);
}

static LNV_INSP_NOINLINE_ void lnv_insp_indent_(LnvInspWriter_ *w, uint32_t spaces)
{
    static const char k_sp[17] = "                ";
    while (spaces > 0u && w->err == LNV_OK) {
        uint32_t chunk = spaces > 16u ? 16u : spaces;
        lnv_insp_put_n_(w, k_sp, chunk);
        spaces -= chunk;
    }
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_u64_(LnvInspWriter_ *w, uint64_t v)
{
    size_t i = sizeof(w->numbuf);
    do {
        w->numbuf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    lnv_insp_put_n_(w, w->numbuf + i, sizeof(w->numbuf) - i);
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_kv_u64_(LnvInspWriter_ *w, const char *k, uint64_t v)
{
    lnv_insp_put_s_(w, k);
    lnv_insp_put_u64_(w, v);
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_i64_(LnvInspWriter_ *w, int64_t v)
{
    uint64_t mag = (uint64_t)v;
    if (v < 0) {
        lnv_insp_put_c_(w, '-');
        mag = (uint64_t)(-(v + 1)) + 1u;
    }
    lnv_insp_put_u64_(w, mag);
}

/* `parts` = 10: one decimal, for places and sizes; 1000: three, for values. No zeros at the end. */
static LNV_INSP_NOINLINE_ void lnv_insp_put_num_(LnvInspWriter_ *w, float v, uint32_t parts)
{
    double x;
    uint64_t mag;
    uint32_t rest;
    if (!(v > -1e14f && v < 1e14f)) {
        lnv_insp_put_s_(w, w->json ? "null" : isnan(v) ? "nan" : v > 0.0f ? "inf" : "-inf");
        return;
    }
    x = floor(fabs((double)v) * (double)parts + 0.5);
    mag = (uint64_t)x;
    if (v < 0.0f && mag != 0u) lnv_insp_put_c_(w, '-');
    lnv_insp_put_u64_(w, mag / parts);
    rest = (uint32_t)(mag % parts);
    if (rest != 0u) lnv_insp_put_c_(w, '.');
    while (rest != 0u) {
        parts /= 10u;
        lnv_insp_put_c_(w, (char)('0' + rest / parts));
        rest %= parts;
    }
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_floats_(LnvInspWriter_ *w, const float *vals, uint32_t cnt, uint32_t parts, bool spaced)
{
    uint32_t k;
    if (w->json) lnv_insp_put_c_(w, '[');
    for (k = 0u; k < cnt; ++k) {
        if (k > 0u) lnv_insp_put_s_(w, spaced ? ", " : ",");
        lnv_insp_put_num_(w, vals[k], parts);
    }
    if (w->json) lnv_insp_put_c_(w, ']');
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_hex_byte_(LnvInspWriter_ *w, uint8_t b, bool upper)
{
    const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    lnv_insp_put_c_(w, hex[(b >> 4) & 0xFu]);
    lnv_insp_put_c_(w, hex[b & 0xFu]);
}

/* JSON-escaped quoted string; len == SIZE_MAX uses strlen(s); trunc truncates to 80 clusters + U+2026. */
static LNV_INSP_NOINLINE_ void lnv_insp_put_escaped_(LnvInspWriter_ *w, const char *s, size_t len, bool trunc)
{
    static const char k_efrom[8] = "\b\f\n\r\t\"\\";
    static const char k_eto[8]   = "bfnrt\"\\";
    size_t limit, i = 0u;
    bool ellip = false;

    if (s == NULL) {
        lnv_insp_put_n_(w, "\"\"", 2u);
        return;
    }
    if (len == SIZE_MAX) len = strlen(s);
    limit = len;
    if (trunc && len > 0u) {
        size_t off = 0u;
        uint32_t clusters = 0u;
        while (off < len && clusters < LNV_INSP_TEXT_MAX_CLUSTERS_) {
            size_t next = lnv_text_next_grapheme(s, len, off);
            if (next <= off) break;
            off = next;
            clusters++;
        }
        if (off < len) {
            limit = off;
            ellip = true;
        }
    }

    lnv_insp_put_c_(w, '"');
    while (i < limit && w->err == LNV_OK) {
        size_t start = i;
        while (i < limit && (unsigned char)s[i] >= 0x20u && s[i] != '"' && s[i] != '\\') i++;
        if (i > start) lnv_insp_put_n_(w, s + start, i - start);
        if (i < limit) {
            unsigned char c = (unsigned char)s[i++];
            const char *hit = c != 0u ? strchr(k_efrom, (int)c) : NULL;
            if (hit != NULL) {
                lnv_insp_put_c_(w, '\\');
                lnv_insp_put_c_(w, k_eto[hit - k_efrom]);
            } else {
                lnv_insp_put_n_(w, "\\u00", 4u);
                lnv_insp_put_hex_byte_(w, (uint8_t)c, false);
            }
        }
    }
    if (ellip) lnv_insp_put_n_(w, "\xE2\x80\xA6", 3u);
    lnv_insp_put_c_(w, '"');
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_qstr_(LnvInspWriter_ *w, const char *s)
{
    if (w->json) lnv_insp_put_escaped_(w, s, SIZE_MAX, false);
    else lnv_insp_put_s_(w, s);
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_enum_(LnvInspWriter_ *w, const LnvPropertyInfo *pi, uint32_t idx)
{
    if (pi->value_names != NULL && idx < pi->value_name_count) lnv_insp_put_qstr_(w, pi->value_names[idx]);
    else lnv_insp_put_u64_(w, (uint64_t)idx);
}

static LNV_INSP_NOINLINE_ void lnv_insp_jcomma_(LnvInspWriter_ *w, uint32_t indent, bool comma)
{
    if (comma) lnv_insp_put_s_(w, w->opts.pretty ? ",\n" : ",");
    if (w->opts.pretty) lnv_insp_indent_(w, indent);
}

static LNV_INSP_NOINLINE_ void lnv_insp_jkey_(LnvInspWriter_ *w, uint32_t indent, const char *key, bool comma)
{
    lnv_insp_jcomma_(w, indent, comma);
    lnv_insp_put_escaped_(w, key, SIZE_MAX, false);
    lnv_insp_put_s_(w, w->opts.pretty ? ": " : ":");
}

static LNV_INSP_NOINLINE_ void lnv_insp_jstr_(LnvInspWriter_ *w, uint32_t indent, const char *key, const char *val,
                                              bool comma)
{
    lnv_insp_jkey_(w, indent, key, comma);
    lnv_insp_put_escaped_(w, val, SIZE_MAX, false);
}

static LNV_INSP_NOINLINE_ void lnv_insp_jopen_(LnvInspWriter_ *w, char ch, bool nl)
{
    lnv_insp_put_c_(w, ch);
    if (w->opts.pretty && nl) lnv_insp_put_c_(w, '\n');
}

static LNV_INSP_NOINLINE_ void lnv_insp_jclose_(LnvInspWriter_ *w, uint32_t indent, char ch, bool nl)
{
    if (w->opts.pretty && nl) {
        lnv_insp_put_c_(w, '\n');
        lnv_insp_indent_(w, indent);
    }
    lnv_insp_put_c_(w, ch);
}

static LNV_INSP_NOINLINE_ bool lnv_insp_sem_info_(LnvInspWriter_ *w, LnvSemanticId sid)
{
    memset(&w->sem, 0, sizeof(w->sem));
    w->sem.size = (uint32_t)sizeof(w->sem);
    return lnv_ui_semantic_info(w->ui, sid, &w->sem) == LNV_OK;
}

static LNV_INSP_NOINLINE_ bool lnv_insp_take_node_(LnvInspWriter_ *w)
{
    if (w->node_count >= w->opts.max_nodes) {
        if (w->trunc_kind == 0u) w->trunc_kind = 2u;
        return false;
    }
    w->node_count++;
    return true;
}

/* ---- Class Cache & Property Formatting ------------------------------------------------------ */

static LNV_INSP_NOINLINE_ LnvResult lnv_insp_load_classes_(LnvInspWriter_ *w)
{
    uint32_t i = 0u;
    LnvUiClassView_ tmp;
    while (lnv_ui_class_at_(w->ui, i++, &tmp)) {
        LnvResult r = lnv_vec_push(&w->classes, &tmp);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LNV_INSP_NOINLINE_ uint32_t lnv_insp_find_class_slot_(const LnvInspWriter_ *w, LnvWidgetClassId id)
{
    const LnvUiClassView_ *cv = (const LnvUiClassView_ *)w->classes.data;
    uint32_t i;
    for (i = 0u; i < (uint32_t)w->classes.count; ++i) {
        if (cv[i].id == id) return i;
    }
    return UINT32_MAX;
}

static LNV_INSP_NOINLINE_ void lnv_insp_put_prop_val_(LnvInspWriter_ *w, const LnvPropertyInfo *pi, const LnvValue *v)
{
    static const char *const k_unit[5] = {"", "px", "%", "em", "*"};
    bool json = w->json;
    switch (v->type) {
    case LNV_VALUE_BOOL:
        lnv_insp_put_s_(w, v->u.b ? "true" : "false");
        break;
    case LNV_VALUE_INT32:
    case LNV_VALUE_DURATION:
        lnv_insp_put_i64_(w, v->type == LNV_VALUE_INT32 ? (int64_t)v->u.i : v->u.duration_ns / 1000000LL);
        if (v->type == LNV_VALUE_DURATION && !json) lnv_insp_put_s_(w, "ms");
        break;
    case LNV_VALUE_FLOAT:
        lnv_insp_put_num_(w, v->u.f, 1000u);
        break;
    case LNV_VALUE_STRING:
        if (w->em.is_pwd) lnv_insp_put_s_(w, "\"[REDACTED]\"");
        else lnv_insp_put_escaped_(w, v->u.str.ptr, v->u.str.len, !json);
        break;
    case LNV_VALUE_ENUM:
        lnv_insp_put_enum_(w, pi, v->u.bits);
        break;
    case LNV_VALUE_FLAGS: {
        uint32_t b;
        bool first = true;
        if (json) lnv_insp_put_c_(w, '[');
        for (b = 0u; b < 32u; ++b) {
            if ((v->u.bits & (1u << b)) == 0u) continue;
            if (!first) lnv_insp_put_c_(w, json ? ',' : '|');
            first = false;
            lnv_insp_put_enum_(w, pi, b);
        }
        if (first && !json) lnv_insp_put_s_(w, "none");
        if (json) lnv_insp_put_c_(w, ']');
        break;
    }
    case LNV_VALUE_COLOR:
    case LNV_VALUE_COLOR_WIDE:
    case LNV_VALUE_LENGTH:
        if (json) lnv_insp_put_c_(w, '"');
        if (v->type != LNV_VALUE_LENGTH) {
            const uint8_t *c4 = v->type == LNV_VALUE_COLOR_WIDE ? &v->u.wide.nearest.r : &v->u.color.r;
            int k;
            lnv_insp_put_c_(w, '#');
            for (k = 0; k < 4; ++k) lnv_insp_put_hex_byte_(w, c4[k], true);
        } else {
            LnvLength l = v->u.length;
            if (l.unit == LNV_UNIT_AUTO) lnv_insp_put_s_(w, "auto");
            else if (l.unit == LNV_UNIT_FILL && l.value == 1.0f) lnv_insp_put_s_(w, "fill");
            else {
                lnv_insp_put_num_(w, l.value, 1000u);
                if ((uint32_t)l.unit < 5u) lnv_insp_put_s_(w, k_unit[l.unit]);
            }
        }
        if (json) lnv_insp_put_c_(w, '"');
        break;
    case LNV_VALUE_THICKNESS:
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        lnv_insp_put_floats_(w, v->type == LNV_VALUE_THICKNESS ? &v->u.thickness.left : &v->u.vec2.x,
                             v->type == LNV_VALUE_THICKNESS ? 4u : 2u, 1000u, false);
        break;
    default:
        lnv_insp_put_qstr_(w, "<complex>");
        break;
    }
}

static LNV_INSP_NOINLINE_ void lnv_insp_emit_prop_list_(LnvInspWriter_ *w, const LnvPropId *ids, uint32_t count,
                                                        bool *io_first)
{
    uint32_t i, indent = (w->em.depth + 1u) * 4u + 2u;
    for (i = 0u; i < count && w->err == LNV_OK; ++i) {
        LnvPropertyInfo pi;
        LnvValue val;
        const char *bpath;
        if (lnv_node_value_source(w->ui, w->em.node, ids[i]) < LNV_SOURCE_STYLE_TYPE ||
            lnv_ui_property_info(w->ui, ids[i], &pi) != LNV_OK ||
            lnv_node_get(w->ui, w->em.node, ids[i], &val) != LNV_OK) {
            continue;
        }
        bpath = lnv_ui_inspect_binding_path_(w->ui, w->em.node, ids[i]);
        if (w->json) {
            if (*io_first) {
                lnv_insp_jkey_(w, indent, "properties", true);
                lnv_insp_jopen_(w, '{', true);
            }
            lnv_insp_jkey_(w, indent + 2u, pi.name, !*io_first);
            *io_first = false;
            lnv_insp_put_prop_val_(w, &pi, &val);
            if (bpath != NULL) {
                lnv_insp_jcomma_(w, indent + 2u, true);
                lnv_insp_put_c_(w, '"');
                lnv_insp_put_s_(w, pi.name);
                lnv_insp_put_s_(w, w->opts.pretty ? "@bind\": " : "@bind\":");
                lnv_insp_put_escaped_(w, bpath, SIZE_MAX, false);
            }
        } else {
            lnv_insp_put_c_(w, ' ');
            lnv_insp_put_s_(w, pi.name);
            lnv_insp_put_c_(w, '=');
            lnv_insp_put_prop_val_(w, &pi, &val);
            if (bpath != NULL) {
                lnv_insp_put_s_(w, "(bind:");
                lnv_insp_put_escaped_(w, bpath, SIZE_MAX, true);
                lnv_insp_put_c_(w, ')');
            }
        }
    }
}

static LNV_INSP_NOINLINE_ void lnv_insp_emit_props_(LnvInspWriter_ *w)
{
    const LnvUiClassView_ *cvs = (const LnvUiClassView_ *)w->classes.data;
    bool first = true;
    int pass;
    for (pass = 0; pass < 2 && w->err == LNV_OK; ++pass) {
        uint32_t cur = w->em.slot, guard = 0u;
        if (pass == 1) {
            LnvNode par = lnv_node_parent(w->ui, w->em.node);
            cur = par.id != 0u ? lnv_insp_find_class_slot_(w, lnv_node_widget(w->ui, par)) : UINT32_MAX;
        }
        while (cur < (uint32_t)w->classes.count && guard++ < 64u && w->err == LNV_OK) {
            const LnvUiClassView_ *cv = &cvs[cur];
            lnv_insp_emit_prop_list_(w, pass == 0 ? cv->props : cv->attached,
                                     pass == 0 ? cv->prop_count : cv->attached_count, &first);
            cur = cv->base;
        }
    }
    if (w->json && !first) lnv_insp_jclose_(w, (w->em.depth + 1u) * 4u + 2u, '}', true);
}

/* ---- Shared State Emitter & Helpers --------------------------------------------------------- */

static LNV_INSP_NOINLINE_ void lnv_insp_emit_states_(LnvInspWriter_ *w)
{
    uint32_t mask = (w->sem.base.states & 0xFFFFu) | ((w->sem.flags & 0xFFFFu) << 16);
    bool first = true;
    size_t i;
    for (i = 0u; i < sizeof(lnv_insp_state_bits_) / sizeof(lnv_insp_state_bits_[0]); ++i) {
        if ((mask & lnv_insp_state_bits_[i].bit) == 0u) continue;
        if (w->json) {
            if (first) {
                lnv_insp_jkey_(w, (w->em.depth + 1u) * 4u + 2u, "states", true);
                lnv_insp_put_c_(w, '[');
                first = false;
            } else {
                lnv_insp_put_s_(w, w->opts.pretty ? ", " : ",");
            }
            lnv_insp_put_escaped_(w, lnv_insp_state_bits_[i].name, SIZE_MAX, false);
        } else {
            lnv_insp_put_c_(w, ' ');
            lnv_insp_put_s_(w, lnv_insp_state_bits_[i].name);
        }
    }
    if (w->json && !first) lnv_insp_put_c_(w, ']');
}

static LNV_INSP_NOINLINE_ uint32_t lnv_insp_vchildren_(LnvInspWriter_ *w, LnvNode node)
{
    LnvSemanticId sid = lnv_semantic_id_node(node);
    LnvSemanticId *arr = (LnvSemanticId *)w->vids.data;
    uint32_t total = lnv_ui_semantic_children_ex(w->ui, sid, arr, (uint32_t)w->vids.capacity);
    uint32_t count = total, vcnt = 0u, i;
    if (total > w->vids.capacity) {
        if (lnv_vec_reserve(&w->vids, total) != LNV_OK) { w->err = LNV_ERR_OUT_OF_MEMORY; return 0u; }
        arr = (LnvSemanticId *)w->vids.data;
        count = lnv_ui_semantic_children_ex(w->ui, sid, arr, total);
        if (count > total) count = total;
    }
    for (i = 0u; i < count; ++i) {
        if (arr[i].node.id == node.id && arr[i].sub_id != 0u) arr[vcnt++] = arr[i];
    }
    return vcnt;
}

static LNV_INSP_NOINLINE_ void lnv_insp_vis_acc_(LnvInspWriter_ *w, LnvSemanticId sid, uint32_t rng[2])
{
    uint32_t raw;
    if (!lnv_insp_sem_info_(w, sid)) return;
    raw = w->sem.row_index > 0u ? w->sem.row_index : w->sem.pos_in_set;
    if (raw == 0u) return;
    if (raw - 1u < rng[0]) rng[0] = raw - 1u;
    if (raw - 1u > rng[1]) rng[1] = raw - 1u;
}

static LNV_INSP_NOINLINE_ void lnv_insp_visible_range_(LnvInspWriter_ *w)
{
    uint32_t rng[2];
    uint32_t i;
    LnvNode ch;
    rng[0] = UINT32_MAX;
    rng[1] = 0u;
    for (ch = lnv_node_first_child(w->ui, w->em.node); ch.id != 0u; ch = lnv_node_next_sibling(w->ui, ch)) {
        lnv_insp_vis_acc_(w, lnv_semantic_id_node(ch), rng);
    }
    if (rng[0] == UINT32_MAX) {
        const LnvSemanticId *arr = (const LnvSemanticId *)w->vids.data;
        for (i = 0u; i < w->em.vcnt; ++i) lnv_insp_vis_acc_(w, arr[i], rng);
    }
    if (rng[0] != UINT32_MAX) {
        lnv_insp_put_kv_u64_(w, " visible=", rng[0]);
        lnv_insp_put_c_(w, '-');
        lnv_insp_put_u64_(w, rng[1]);
    }
}

/* ---- Text & JSON Node Emitters -------------------------------------------------------------- */

/* The state machine of the node, if it has one (RFC-0058 section 11). */
static LNV_INSP_NOINLINE_ void lnv_insp_emit_machine_(LnvInspWriter_ *w)
{
    static const char *const k_by[5] = {"", "condition", "trigger", "time", "go"};
    LnvUiInspectMachine_ m;
    LnvPropertyInfo none;
    uint32_t i, pass, parts, inputs, fi = (w->em.depth + 1u) * 4u + 2u;
    if (!lnv_ui_inspect_machine_(w->ui, w->em.node, 0u, &m)) return;
    memset(&none, 0, sizeof(none));     /* an input has only a type */
    parts = m.part_count;
    inputs = m.input_count;
    if (w->json) {
        lnv_insp_jkey_(w, fi, "machine", true);
        lnv_insp_jopen_(w, '{', true);
        lnv_insp_jstr_(w, fi + 2u, "state", m.state, false);
        lnv_insp_jkey_(w, fi + 2u, "ms", true);
        lnv_insp_put_i64_(w, m.since_ns / 1000000LL);
        if (m.from != NULL) {
            lnv_insp_jstr_(w, fi + 2u, "from", m.from, true);
            lnv_insp_jstr_(w, fi + 2u, "by", k_by[m.how], true);
        }
        if (m.trigger != NULL) lnv_insp_jstr_(w, fi + 2u, "trigger", m.trigger, true);
        if (m.stopped) {
            lnv_insp_jkey_(w, fi + 2u, "stopped", true);
            lnv_insp_put_s_(w, "true");
        }
    } else {
        lnv_insp_put_c_(w, '\n');
        lnv_insp_indent_(w, w->em.depth * 2u + 2u);
        lnv_insp_put_s_(w, "machine: ");
        lnv_insp_put_s_(w, m.state);
        lnv_insp_put_s_(w, ", for ");
        lnv_insp_put_i64_(w, m.since_ns / 1000000LL);
        lnv_insp_put_s_(w, " ms");
        if (m.from != NULL) {
            lnv_insp_put_s_(w, ", from ");
            lnv_insp_put_s_(w, m.from);
            lnv_insp_put_s_(w, " by ");
            lnv_insp_put_s_(w, k_by[m.how]);
        }
        if (m.trigger != NULL) {
            lnv_insp_put_c_(w, ' ');
            lnv_insp_put_s_(w, m.trigger);
        }
        if (m.stopped && m.from != NULL) {
            lnv_insp_put_kv_u64_(w, "; stopped: ", LNV_MACHINE_MAX_HOPS);
            lnv_insp_put_s_(w, " transitions in one update (");
            lnv_insp_put_s_(w, m.from);
            lnv_insp_put_s_(w, " <-> ");
            lnv_insp_put_s_(w, m.state);
            lnv_insp_put_c_(w, ')');
        }
    }
    for (pass = 0u; pass < 2u; ++pass) {
        const char *key = pass == 0u ? "moving" : "inputs";
        bool first = true;
        for (i = 0u; i < (pass == 0u ? parts : inputs) && w->err == LNV_OK; ++i) {
            (void)lnv_ui_inspect_machine_(w->ui, w->em.node, i, &m);
            if ((pass == 0u ? m.property : m.input) == NULL) continue;
            if (w->json) {
                if (first) {
                    lnv_insp_jkey_(w, fi + 2u, key, true);
                    lnv_insp_jopen_(w, pass == 0u ? '[' : '{', true);
                }
                if (pass == 0u) {
                    lnv_insp_jcomma_(w, fi + 4u, !first);
                    lnv_insp_jopen_(w, '{', true);
                    if (m.target != NULL) lnv_insp_jstr_(w, fi + 6u, "target", m.target, false);
                    lnv_insp_jstr_(w, fi + 6u, "property", m.property, m.target != NULL);
                    lnv_insp_jclose_(w, fi + 4u, '}', true);
                } else {
                    lnv_insp_jkey_(w, fi + 4u, m.input, !first);
                }
            } else {
                if (first) {
                    lnv_insp_put_s_(w, "; ");
                    lnv_insp_put_s_(w, key);
                    lnv_insp_put_s_(w, ": ");
                } else {
                    lnv_insp_put_s_(w, ", ");
                }
                if (pass == 0u) {
                    lnv_insp_put_s_(w, m.target != NULL ? m.target : "self");
                    lnv_insp_put_c_(w, '.');
                    lnv_insp_put_s_(w, m.property);
                } else {
                    lnv_insp_put_s_(w, m.input);
                    lnv_insp_put_c_(w, '=');
                }
            }
            if (pass != 0u) lnv_insp_put_prop_val_(w, &none, &m.value);
            first = false;
        }
        if (w->json && !first) lnv_insp_jclose_(w, fi + 2u, pass == 0u ? ']' : '}', true);
    }
    if (w->json) lnv_insp_jclose_(w, fi, '}', true);
}

static LNV_INSP_NOINLINE_ void lnv_insp_emit_text_(LnvInspWriter_ *w)
{
    bool want_sem = (w->opts.flags & LNV_INSPECT_SNAP_SEMANTICS) != 0u && w->em.have_sem;
    lnv_insp_indent_(w, w->em.depth * 2u);
    lnv_insp_put_s_(w, w->em.cls_name);
    if (lnv_insp_str_ok_(w->em.node_name)) {
        lnv_insp_put_s_(w, " #");
        lnv_insp_put_s_(w, w->em.node_name);
    }
    if (want_sem) {
        if (!w->em.is_pwd && lnv_insp_str_ok_(w->sem.base.name)) {
            lnv_insp_put_c_(w, ' ');
            lnv_insp_put_escaped_(w, w->sem.base.name, SIZE_MAX, true);
        }
        if (w->em.is_pwd) {
            lnv_insp_put_s_(w, " = \"[REDACTED]\"");
        } else if (lnv_insp_str_ok_(w->sem.base.value_text)) {
            lnv_insp_put_s_(w, " = ");
            lnv_insp_put_escaped_(w, w->sem.base.value_text, SIZE_MAX, true);
        }
    }
    if ((w->opts.flags & LNV_INSPECT_SNAP_BOUNDS) != 0u && w->em.have_bounds) {
        static const char k_sep[4] = {' ', ',', ' ', 'x'};
        const float *b4 = &w->em.bounds.x;
        int k;
        for (k = 0; k < 4; ++k) {
            lnv_insp_put_c_(w, k_sep[k]);
            lnv_insp_put_num_(w, b4[k], 10u);
        }
    }
    if (want_sem) {
        lnv_insp_emit_states_(w);
        if (w->em.node.id != 0u && (w->sem.base.role == LNV_ROLE_LIST || w->sem.base.role == LNV_ROLE_TREE ||
                                    w->sem.base.role == LNV_ROLE_TABLE)) {
            uint32_t rows = w->sem.row_count > 0u ? w->sem.row_count : w->sem.set_size;
            if (rows > 0u) lnv_insp_put_kv_u64_(w, " rows=", rows);
            if (w->sem.col_count > 0u) lnv_insp_put_kv_u64_(w, " cols=", w->sem.col_count);
            lnv_insp_visible_range_(w);
        } else if (!w->em.is_pwd && isfinite(w->sem.base.value) && !lnv_insp_str_ok_(w->sem.base.value_text)) {
            lnv_insp_put_s_(w, " value=");
            lnv_insp_put_num_(w, w->sem.base.value, 1000u);
        }
    }
    if (w->em.node.id != 0u && (w->opts.flags & LNV_INSPECT_SNAP_PROPERTIES) != 0u) {
        lnv_insp_emit_props_(w);
        lnv_insp_emit_machine_(w);
    }
    lnv_insp_put_c_(w, '\n');
}

static LNV_INSP_NOINLINE_ void lnv_insp_emit_json_(LnvInspWriter_ *w, bool *io_first_sib)
{
    bool want_sem = (w->opts.flags & LNV_INSPECT_SNAP_SEMANTICS) != 0u && w->em.have_sem;
    uint32_t ji = (w->em.depth + 1u) * 4u, fi = ji + 2u;

    lnv_insp_jcomma_(w, ji, !*io_first_sib);
    *io_first_sib = false;
    lnv_insp_jopen_(w, '{', true);
    lnv_insp_jstr_(w, fi, "class", w->em.cls_name, false);
    if (lnv_insp_str_ok_(w->em.node_name)) lnv_insp_jstr_(w, fi, "name", w->em.node_name, true);
    if (want_sem) {
        if (!w->em.is_pwd && lnv_insp_str_ok_(w->sem.base.name)) {
            lnv_insp_jstr_(w, fi, "label", w->sem.base.name, true);
        }
        if (w->em.is_pwd) {
            lnv_insp_jstr_(w, fi, "value", "[REDACTED]", true);
            lnv_insp_jkey_(w, fi, "is_password", true);
            lnv_insp_put_s_(w, "true");
        } else if (lnv_insp_str_ok_(w->sem.base.value_text)) {
            lnv_insp_jstr_(w, fi, "value", w->sem.base.value_text, true);
        }
    }
    if ((w->opts.flags & LNV_INSPECT_SNAP_BOUNDS) != 0u && w->em.have_bounds) {
        lnv_insp_jkey_(w, fi, "bounds", true);
        lnv_insp_put_floats_(w, &w->em.bounds.x, 4u, 10u, w->opts.pretty);
    }
    if (want_sem) lnv_insp_emit_states_(w);
    if (w->em.node.id != 0u && (w->opts.flags & LNV_INSPECT_SNAP_PROPERTIES) != 0u) {
        lnv_insp_emit_props_(w);
        lnv_insp_emit_machine_(w);
    }
}

/* ---- Recursive Tree Walk -------------------------------------------------------------------- */

static LNV_INSP_NOINLINE_ void lnv_insp_walk_virtual_(LnvInspWriter_ *w, LnvSemanticId sid, uint32_t depth,
                                                      bool parent_is_pwd, bool *io_first_sib)
{
    if (w->err != LNV_OK) return;
    if (!lnv_insp_sem_info_(w, sid) ||
        ((w->opts.flags & LNV_INSPECT_SNAP_HIDDEN) == 0u && (w->sem.base.states & LNV_SEM_STATE_HIDDEN) != 0u) ||
        !lnv_insp_take_node_(w)) {
        return;
    }

    memset(&w->em, 0, sizeof(w->em));
    w->em.depth = depth;
    w->em.slot = UINT32_MAX;
    w->em.cls_name = w->sem.base.role < (uint32_t)(sizeof(lnv_insp_roles_) / sizeof(lnv_insp_roles_[0]))
                   ? lnv_insp_roles_[w->sem.base.role] : "Node";
    w->em.bounds = w->sem.bounds_dip;
    w->em.have_sem = w->em.have_bounds = true;
    w->em.is_pwd = parent_is_pwd || (w->sem.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u;

    if (w->json) {
        lnv_insp_emit_json_(w, io_first_sib);
        lnv_insp_jclose_(w, (depth + 1u) * 4u, '}', true);
    } else {
        lnv_insp_emit_text_(w);
    }
}

static LNV_INSP_NOINLINE_ bool lnv_insp_vis_ok_(const LnvInspWriter_ *w, uint8_t fl)
{
    return (fl & LNV_UI_INSP_VALID_) != 0u &&
           ((w->opts.flags & LNV_INSPECT_SNAP_HIDDEN) != 0u || (fl & LNV_UI_INSP_HIDDEN_) == 0u);
}

static LNV_INSP_NOINLINE_ bool lnv_insp_has_vis_child_(const LnvInspWriter_ *w, LnvNode node)
{
    LnvNode ch;
    for (ch = lnv_node_first_child(w->ui, node); ch.id != 0u; ch = lnv_node_next_sibling(w->ui, ch)) {
        if (lnv_insp_vis_ok_(w, lnv_ui_inspect_node_flags_(w->ui, ch))) return true;
    }
    return false;
}

static void lnv_insp_walk_node_(LnvInspWriter_ *w, LnvNode node, uint32_t depth, bool parent_is_pwd, bool *io_first_sib)
{
    uint8_t fl;
    bool is_pwd;
    uint32_t vcnt = 0u, ji = (depth + 1u) * 4u;

    if (w->err != LNV_OK) return;
    fl = lnv_ui_inspect_node_flags_(w->ui, node);
    if (!lnv_insp_vis_ok_(w, fl) || !lnv_insp_take_node_(w)) return;

    memset(&w->em, 0, sizeof(w->em));
    w->em.depth = depth;
    w->em.slot = lnv_insp_find_class_slot_(w, lnv_node_widget(w->ui, node));
    w->em.cls_name = w->em.slot < (uint32_t)w->classes.count
                   ? ((const LnvUiClassView_ *)w->classes.data)[w->em.slot].name : "Node";
    w->em.node_name = lnv_node_name(w->ui, node);
    w->em.node = node;
    w->em.have_bounds = (fl & LNV_UI_INSP_ARRANGED_) != 0u;
    w->em.have_sem = lnv_insp_sem_info_(w, lnv_semantic_id_node(node));
    w->em.is_pwd = is_pwd = parent_is_pwd || (w->em.have_sem && (w->sem.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u);
    if (w->em.have_sem) w->em.bounds = w->sem.bounds_dip;
    else if (w->em.have_bounds) w->em.bounds = lnv_node_window_bounds(w->ui, node);

    if ((fl & LNV_UI_INSP_HAS_VCHILDREN_) != 0u) {
        vcnt = w->em.vcnt = lnv_insp_vchildren_(w, node);
        if (w->err != LNV_OK) return;
    }

    if (w->json) lnv_insp_emit_json_(w, io_first_sib);
    else lnv_insp_emit_text_(w);

    if (w->err == LNV_OK && (vcnt > 0u || lnv_insp_has_vis_child_(w, node))) {
        if (depth >= w->opts.max_depth) {
            if (w->trunc_kind == 0u) w->trunc_kind = 1u;
        } else {
            bool first_child = true;
            uint32_t i;
            LnvNode ch;
            if (w->json) {
                lnv_insp_jkey_(w, ji + 2u, "children", true);
                lnv_insp_jopen_(w, '[', true);
            }
            for (i = 0u; i < vcnt && w->err == LNV_OK && w->trunc_kind != 2u; ++i) {
                lnv_insp_walk_virtual_(w, ((const LnvSemanticId *)w->vids.data)[i], depth + 1u, is_pwd, &first_child);
            }
            for (ch = lnv_node_first_child(w->ui, node); ch.id != 0u && w->err == LNV_OK && w->trunc_kind != 2u;
                 ch = lnv_node_next_sibling(w->ui, ch)) {
                lnv_insp_walk_node_(w, ch, depth + 1u, is_pwd, &first_child);
            }
            if (w->json) lnv_insp_jclose_(w, ji + 2u, ']', !first_child);
        }
    }

    if (w->json && w->err == LNV_OK) lnv_insp_jclose_(w, ji, '}', true);
}

/* ---- Public Entry Point --------------------------------------------------------------------- */

static LNV_INSP_NOINLINE_ LnvResult lnv_insp_norm_opts_(const LnvInspectSnapshotOpts *opts, LnvInspectSnapshotOpts *out)
{
    if (opts != NULL) {
        if (opts->size < (uint32_t)sizeof(*opts) || (opts->flags & ~LNV_INSP_VALID_FLAGS_) != 0u) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        *out = *opts;
    } else {
        out->size = (uint32_t)sizeof(*out);
        out->flags = LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_SEMANTICS;
    }
    if (out->max_depth == 0u || out->max_depth > LNV_INSPECT_MAX_SNAPSHOT_DEPTH) out->max_depth = LNV_INSPECT_MAX_SNAPSHOT_DEPTH;
    if (out->max_nodes == 0u || out->max_nodes > LNV_INSPECT_MAX_SNAPSHOT_NODES) out->max_nodes = LNV_INSPECT_MAX_SNAPSHOT_NODES;
    if (out->max_bytes == 0u || out->max_bytes > LNV_INSPECT_MAX_SNAPSHOT_BYTES) out->max_bytes = LNV_INSPECT_MAX_SNAPSHOT_BYTES;
    return LNV_OK;
}

LnvResult lnv_inspect_snapshot(const LnvUi *ui, LnvViewportId viewport, LnvNode root,
                               const LnvInspectSnapshotOpts *opts, LnvStrBuf *out)
{
    LnvContext *ctx;
    LnvSemanticId vp_root_sem;
    LnvResult r;
    LnvInspWriter_ w;
    LnvStrBuf body, final_sb;
    const LnvAllocator *alloc;
    bool first_root = true;

    if (ui == NULL || out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    ctx = lnv_ui_context(ui);
    if ((r = lnv_context_check_thread(ctx)) != LNV_OK) return r;
    memset(&w, 0, sizeof(w));
    if ((r = lnv_insp_norm_opts_(opts, &w.opts)) != LNV_OK) return r;

    vp_root_sem = lnv_ui_semantic_root_for_viewport(ui, viewport);
    if (vp_root_sem.node.id == 0u) return LNV_ERR_NOT_FOUND;

    {
        LnvNode check = root.id != 0u ? root : vp_root_sem.node;
        uint8_t fl = lnv_ui_inspect_node_flags_(ui, check);
        if (root.id != 0u) {
            if ((fl & LNV_UI_INSP_VALID_) == 0u) return LNV_ERR_STALE_HANDLE;
            if (lnv_ui_semantic_viewport(ui, lnv_semantic_id_node(root)) != viewport) return LNV_ERR_NOT_FOUND;
        }
        if ((fl & LNV_UI_INSP_ARRANGED_) == 0u) return LNV_ERR_PRECONDITION;
    }

    alloc = lnv_context_allocator(ctx);
    lnv_strbuf_init(&body, alloc);
    lnv_strbuf_init(&final_sb, alloc);
    lnv_vec_init(&w.classes, alloc, sizeof(LnvUiClassView_), LNV_ALIGNOF(LnvUiClassView_));
    lnv_vec_init(&w.vids, alloc, sizeof(LnvSemanticId), LNV_ALIGNOF(LnvSemanticId));
    w.ui = ui;
    w.sb = &body;
    w.json = (w.opts.flags & LNV_INSPECT_SNAP_JSON) != 0u;
    w.err = lnv_insp_load_classes_(&w);

    if (w.err == LNV_OK) {
        lnv_insp_walk_node_(&w, root.id != 0u ? root : vp_root_sem.node, 0u, false, &first_root);
        if (root.id == 0u) {
            uint32_t pi;
            for (pi = 0u; w.err == LNV_OK; ++pi) {
                LnvNode pop = lnv_ui_inspect_popup_at_(ui, viewport, pi);
                if (pop.id == 0u) break;
                lnv_insp_walk_node_(&w, pop, 0u, false, &first_root);
            }
        }
    }

    if (!w.json && w.trunc_kind != 0u) {
        lnv_insp_put_s_(&w, w.trunc_kind == 1u ? "(truncated: max_depth)\n" : "(truncated: max_nodes)\n");
    }
    if (w.err == LNV_OK && w.json) {
        w.sb = &final_sb;
        lnv_insp_jopen_(&w, '{', true);
        lnv_insp_jkey_(&w, 2u, "viewport", false);
        lnv_insp_put_u64_(&w, (uint64_t)viewport);
        lnv_insp_jkey_(&w, 2u, "truncated", true);
        lnv_insp_put_s_(&w, w.trunc_kind != 0u ? "true" : "false");
        if (w.trunc_kind != 0u) {
            lnv_insp_jstr_(&w, 2u, "truncate_reason", w.trunc_kind == 1u ? "max_depth" : "max_nodes", true);
        }
        lnv_insp_jkey_(&w, 2u, "children", true);
        lnv_insp_jopen_(&w, '[', body.len > 0u);
        lnv_insp_put_n_(&w, body.data, body.len);
        lnv_insp_jclose_(&w, 2u, ']', body.len > 0u);
        lnv_insp_jclose_(&w, 0u, '}', true);
    }

    if (w.err == LNV_OK) {
        const LnvStrBuf *src = w.json ? &final_sb : &body;
        if (src->len > w.opts.max_bytes) {
            w.err = LNV_ERR_LIMIT_EXCEEDED;
        } else if (src->len > 0u) {
            w.err = lnv_strbuf_append(out, lnv_str_make(src->data, src->len));
        }
    }

    r = w.err;
    lnv_vec_destroy(&w.vids);
    lnv_vec_destroy(&w.classes);
    lnv_strbuf_destroy(&final_sb);
    lnv_strbuf_destroy(&body);
    return r;
}
