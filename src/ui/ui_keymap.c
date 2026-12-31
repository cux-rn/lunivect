/*
 * Lunivect UI - Multi-chord keymap, O(1) first-stroke index, conflict detection,
 * two-chord state machine & versioned JSON I/O (RFC-0028 §4, T5-WB-01).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <string.h>

typedef struct LnvKmOverride_ {
    char *command_name;
    size_t name_len;
    LnvKeyChord chords[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
    uint32_t chord_count; /* 0 = explicit user unbind */
} LnvKmOverride_;

typedef struct LnvKmIndexEntry_ {
    LnvCommand cmd;
    LnvNode scope;
    LnvKeyChord chord;
} LnvKmIndexEntry_;

typedef struct LnvKmBucket_ {
    LnvKey key;
    LnvKeyMods mods;
    uint32_t start; /* offset into state->index_entries */
    uint32_t count;
    bool used;
} LnvKmBucket_;

typedef struct LnvUiKeymapState_ {
    LnvVec overrides;     /* LnvKmOverride_ */
    LnvVec index_entries; /* LnvKmIndexEntry_ */
    LnvKmBucket_ *buckets;
    uint32_t bucket_cap;
    uint64_t keymap_gen;  /* incremented on any keymap/command-binding invalidation */
    bool index_dirty;
} LnvUiKeymapState_;

static uint64_t km_hash_stroke_(LnvKey key, LnvKeyMods mods)
{
    uint64_t h = ((uint64_t)key << 32) ^ (uint64_t)mods;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    return h;
}

static bool km_shortcut_eq_(LnvShortcut a, LnvShortcut b)
{
    if (a.key == LNV_KEY_UNKNOWN && b.key == LNV_KEY_UNKNOWN) return true;
    return a.key == b.key && lnv_uiev_normalize_mods_(a.mods) == lnv_uiev_normalize_mods_(b.mods);
}

static bool km_chord_eq_(LnvKeyChord a, LnvKeyChord b)
{
    return km_shortcut_eq_(a.first, b.first) && km_shortcut_eq_(a.second, b.second);
}

static bool km_is_named_ctrl_key_(LnvKey key)
{
    return key == LNV_KEY_RETURN || key == LNV_KEY_ESCAPE || key == LNV_KEY_BACKSPACE ||
           key == LNV_KEY_TAB || key == LNV_KEY_SPACE || key == LNV_KEY_DELETE;
}

static bool km_shortcut_valid_(LnvShortcut sc)
{
    if (sc.key == LNV_KEY_UNKNOWN) return false;
    if ((sc.key & LNV_KEY_SCANCODE_MASK) != 0u) {
        return (sc.key & ~LNV_KEY_SCANCODE_MASK) <= 512u;
    }
    if (km_is_named_ctrl_key_(sc.key)) return true;
    if (sc.key >= 0x21u && sc.key <= 0x7Eu) return true;
    if (sc.key >= 0x80u && sc.key <= 0x10FFFFu && !(sc.key >= 0xD800u && sc.key <= 0xDFFFu)) {
        return true;
    }
    return false;
}

static bool km_chord_valid_(LnvKeyChord c)
{
    if (!km_shortcut_valid_(c.first)) return false;
    if (c.second.key != LNV_KEY_UNKNOWN && !km_shortcut_valid_(c.second)) return false;
    return true;
}

static bool km_is_pure_modifier_(LnvKey key, uint32_t scancode)
{
    uint32_t sc = scancode;
    if (sc == 0u && (key & LNV_KEY_SCANCODE_MASK) != 0u) {
        sc = key & ~LNV_KEY_SCANCODE_MASK;
    }
    return sc == LNV_SCANCODE_LCTRL || sc == LNV_SCANCODE_RCTRL ||
           sc == LNV_SCANCODE_LSHIFT || sc == LNV_SCANCODE_RSHIFT ||
           sc == LNV_SCANCODE_LALT || sc == LNV_SCANCODE_RALT ||
           sc == LNV_SCANCODE_LSUPER || sc == LNV_SCANCODE_RSUPER ||
           sc == 57u /* CapsLock */ || sc == 71u /* ScrollLock */ || sc == 83u /* NumLock */;
}

bool lnv_ui_keymap_is_pure_modifier_(LnvKey key, uint32_t scancode)
{
    return km_is_pure_modifier_(key, scancode);
}

static void km_free_overrides_(LnvUi *ui, LnvVec *vec)
{
    size_t i;
    for (i = 0u; i < vec->count; ++i) {
        LnvKmOverride_ *ov = LNV_VEC_AT(vec, LnvKmOverride_, i);
        if (ov->command_name != NULL) lnv_uival_strfree_(ui->alloc, ov->command_name);
    }
    vec->count = 0u;
}

static void km_free_buckets_(LnvUi *ui, LnvUiKeymapState_ *st)
{
    if (st->buckets != NULL) {
        lnv_free(ui->alloc, st->buckets, (size_t)st->bucket_cap * sizeof(LnvKmBucket_),
                 LNV_ALIGNOF(LnvKmBucket_));
        st->buckets = NULL;
        st->bucket_cap = 0u;
    }
}

LnvResult lnv_ui_keymap_init_(LnvUi *ui)
{
    LnvUiKeymapState_ *st = (LnvUiKeymapState_ *)lnv_alloc(ui->alloc, sizeof(*st), LNV_ALIGNOF(LnvUiKeymapState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));
    lnv_vec_init(&st->overrides, ui->alloc, sizeof(LnvKmOverride_), LNV_ALIGNOF(LnvKmOverride_));
    lnv_vec_init(&st->index_entries, ui->alloc, sizeof(LnvKmIndexEntry_), LNV_ALIGNOF(LnvKmIndexEntry_));
    st->index_dirty = true;
    ui->keymap_state = st;
    ui->chord_timeout_ms = 1500u;
    ui->chord_pending = false;
    ui->chord_first.key = LNV_KEY_UNKNOWN;
    ui->chord_first.mods = 0u;
    ui->chord_deadline_ns = INT64_MAX;
    ui->ime_composing = false;
    ui->ime_composing_gen = 0u;
    ui->ime_composing_node.id = 0u;
    ui->suppress_text_active = false;
    ui->suppress_text_key = LNV_KEY_UNKNOWN;
    ui->suppress_text_time_ns = 0;
    ui->suppress_repeat_key_active = false;
    ui->suppress_repeat_key = LNV_KEY_UNKNOWN;
    ui->cur_altgr_produces_text = false;
    return LNV_OK;
}

void lnv_ui_keymap_destroy_(LnvUi *ui)
{
    LnvUiKeymapState_ *st = (LnvUiKeymapState_ *)ui->keymap_state;
    if (st == NULL) return;
    km_free_overrides_(ui, &st->overrides);
    lnv_vec_destroy(&st->overrides);
    lnv_vec_destroy(&st->index_entries);
    km_free_buckets_(ui, st);
    lnv_free(ui->alloc, st, sizeof(*st), LNV_ALIGNOF(LnvUiKeymapState_));
    ui->keymap_state = NULL;
}

void lnv_ui_keymap_mark_dirty_(LnvUi *ui)
{
    LnvUiKeymapState_ *st = (LnvUiKeymapState_ *)ui->keymap_state;
    if (st != NULL) {
        st->index_dirty = true;
        st->keymap_gen++;
    }
}

bool lnv_ui_keymap_is_dirty_(const LnvUi *ui)
{
    const LnvUiKeymapState_ *st = (const LnvUiKeymapState_ *)ui->keymap_state;
    return st != NULL && st->index_dirty;
}

uint64_t lnv_ui_keymap_gen_(const LnvUi *ui)
{
    const LnvUiKeymapState_ *st = (ui != NULL) ? (const LnvUiKeymapState_ *)ui->keymap_state : NULL;
    return st != NULL ? st->keymap_gen : 0u;
}

static LnvKmOverride_ *km_find_override_(const LnvUiKeymapState_ *st, const char *name, size_t len, size_t *out_idx)
{
    size_t i;
    if (st == NULL) return NULL;
    for (i = 0u; i < st->overrides.count; ++i) {
        LnvKmOverride_ *ov = LNV_VEC_AT(&st->overrides, LnvKmOverride_, i);
        if (ov->name_len == len && memcmp(ov->command_name, name, len) == 0) {
            if (out_idx != NULL) *out_idx = i;
            return ov;
        }
    }
    return NULL;
}

static uint64_t km_hash_name_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct LnvKmOvSlot_ {
    const LnvKmOverride_ *ov;
    bool used;
} LnvKmOvSlot_;

static const LnvKmOverride_ *km_ov_map_get_(const LnvKmOvSlot_ *slots, uint32_t cap,
                                            const char *name, size_t len)
{
    uint32_t idx;
    if (slots == NULL || cap == 0u) return NULL;
    idx = (uint32_t)km_hash_name_(name, len) & (cap - 1u);
    while (slots[idx].used) {
        if (slots[idx].ov->name_len == len && memcmp(slots[idx].ov->command_name, name, len) == 0) {
            return slots[idx].ov;
        }
        idx = (idx + 1u) & (cap - 1u);
    }
    return NULL;
}

static uint32_t km_effective_with_ov_(const LnvKmOverride_ *ov, const LnvUiCmdSnap_ *sn,
                                      LnvKeyChord out[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND],
                                      LnvKeybindingOrigin *out_origin)
{
    if (ov != NULL) {
        if (ov->chord_count == 0u) {
            if (out_origin != NULL) *out_origin = LNV_KEYBINDING_USER_UNBIND;
            return 0u;
        }
        memcpy(out, ov->chords, (size_t)ov->chord_count * sizeof(LnvKeyChord));
        if (out_origin != NULL) *out_origin = LNV_KEYBINDING_USER_OVERRIDE;
        return ov->chord_count;
    }
    if (out_origin != NULL) *out_origin = LNV_KEYBINDING_DEFAULT;
    if (sn->default_first.key == LNV_KEY_UNKNOWN) return 0u;
    out[0].first = sn->default_first;
    out[0].second = sn->default_second;
    return 1u;
}

static uint32_t km_effective_for_snap_(const LnvUiKeymapState_ *st, const LnvUiCmdSnap_ *sn,
                                       LnvKeyChord out[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND],
                                       LnvKeybindingOrigin *out_origin)
{
    return km_effective_with_ov_(km_find_override_(st, sn->name, strlen(sn->name), NULL),
                                 sn, out, out_origin);
}

static bool km_chord_lists_eq_(const LnvKeyChord *a, uint32_t na, const LnvKeyChord *b, uint32_t nb)
{
    uint32_t i;
    if (na != nb) return false;
    for (i = 0u; i < na; ++i) {
        if (!km_chord_eq_(a[i], b[i])) return false;
    }
    return true;
}

static void km_rebuild_index_(LnvUi *ui, LnvUiKeymapState_ *st)
{
    LnvVec snaps;
    LnvVec temp_entries;
    LnvVec new_entries;
    LnvKmOvSlot_ *ov_map = NULL;
    uint32_t ov_cap = 0u;
    uint32_t cap = 64u;
    size_t i, j;
    LnvKmBucket_ *nb = NULL;
    bool ok = false;

    lnv_vec_init(&snaps, ui->alloc, sizeof(LnvUiCmdSnap_), LNV_ALIGNOF(LnvUiCmdSnap_));
    lnv_vec_init(&temp_entries, ui->alloc, sizeof(LnvKmIndexEntry_), LNV_ALIGNOF(LnvKmIndexEntry_));
    lnv_vec_init(&new_entries, ui->alloc, sizeof(LnvKmIndexEntry_), LNV_ALIGNOF(LnvKmIndexEntry_));
    if (lnv_uiev_snapshot_commands_(ui, &snaps) != LNV_OK) goto out;

    /* Build O(1) override lookup table to avoid O(commands * overrides). */
    if (st->overrides.count > 0u) {
        ov_cap = 16u;
        while (ov_cap < st->overrides.count * 2u + 8u && ov_cap < (1u << 20)) ov_cap <<= 1;
        ov_map = (LnvKmOvSlot_ *)lnv_alloc(ui->alloc, (size_t)ov_cap * sizeof(LnvKmOvSlot_),
                                           LNV_ALIGNOF(LnvKmOvSlot_));
        if (ov_map == NULL) goto out;
        memset(ov_map, 0, (size_t)ov_cap * sizeof(LnvKmOvSlot_));
        for (i = 0u; i < st->overrides.count; ++i) {
            const LnvKmOverride_ *ov = LNV_VEC_AT(&st->overrides, LnvKmOverride_, i);
            uint32_t slot = (uint32_t)km_hash_name_(ov->command_name, ov->name_len) & (ov_cap - 1u);
            while (ov_map[slot].used) slot = (slot + 1u) & (ov_cap - 1u);
            ov_map[slot].used = true;
            ov_map[slot].ov = ov;
        }
    }

    for (i = 0u; i < snaps.count; ++i) {
        const LnvUiCmdSnap_ *sn = LNV_VEC_AT(&snaps, LnvUiCmdSnap_, i);
        const LnvKmOverride_ *ov = km_ov_map_get_(ov_map, ov_cap, sn->name, strlen(sn->name));
        LnvKeyChord chords[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
        uint32_t n = km_effective_with_ov_(ov, sn, chords, NULL);
        for (j = 0u; j < n; ++j) {
            LnvKmIndexEntry_ ie;
            ie.cmd = sn->handle;
            ie.scope = sn->scope;
            ie.chord = chords[j];
            ie.chord.first.mods = lnv_uiev_normalize_mods_(ie.chord.first.mods);
            if (ie.chord.second.key != LNV_KEY_UNKNOWN) {
                ie.chord.second.mods = lnv_uiev_normalize_mods_(ie.chord.second.mods);
            } else {
                ie.chord.second.mods = 0u;
            }
            if (lnv_vec_push(&temp_entries, &ie) != LNV_OK) goto out;
        }
    }
    if (temp_entries.count == 0u) {
        ok = true;
        goto out;
    }

    while (cap < temp_entries.count * 2u + 16u && cap < (1u << 20)) cap <<= 1;
    nb = (LnvKmBucket_ *)lnv_alloc(ui->alloc, (size_t)cap * sizeof(LnvKmBucket_), LNV_ALIGNOF(LnvKmBucket_));
    if (nb == NULL) goto out;
    memset(nb, 0, (size_t)cap * sizeof(LnvKmBucket_));

    for (i = 0u; i < temp_entries.count; ++i) {
        const LnvKmIndexEntry_ *ie = LNV_VEC_AT(&temp_entries, LnvKmIndexEntry_, i);
        uint32_t slot = (uint32_t)km_hash_stroke_(ie->chord.first.key, ie->chord.first.mods) & (cap - 1u);
        while (nb[slot].used && !(nb[slot].key == ie->chord.first.key && nb[slot].mods == ie->chord.first.mods)) {
            slot = (slot + 1u) & (cap - 1u);
        }
        if (!nb[slot].used) {
            nb[slot].used = true;
            nb[slot].key = ie->chord.first.key;
            nb[slot].mods = ie->chord.first.mods;
            nb[slot].count = 1u;
        } else {
            nb[slot].count++;
        }
    }
    {
        uint32_t off = 0u, bi;
        for (bi = 0u; bi < cap; ++bi) {
            if (nb[bi].used) {
                nb[bi].start = off;
                off += nb[bi].count;
                nb[bi].count = 0u;
            }
        }
        if (lnv_vec_reserve(&new_entries, off) != LNV_OK) goto out;
        new_entries.count = off;
    }
    for (i = 0u; i < temp_entries.count; ++i) {
        const LnvKmIndexEntry_ *ie = LNV_VEC_AT(&temp_entries, LnvKmIndexEntry_, i);
        uint32_t slot = (uint32_t)km_hash_stroke_(ie->chord.first.key, ie->chord.first.mods) & (cap - 1u);
        while (!(nb[slot].key == ie->chord.first.key && nb[slot].mods == ie->chord.first.mods)) {
            slot = (slot + 1u) & (cap - 1u);
        }
        *LNV_VEC_AT(&new_entries, LnvKmIndexEntry_, nb[slot].start + nb[slot].count) = *ie;
        nb[slot].count++;
    }
    ok = true;

out:
    if (ok) {
        km_free_buckets_(ui, st);
        lnv_vec_destroy(&st->index_entries);
        st->index_entries = new_entries;
        st->buckets = nb;
        st->bucket_cap = (nb != NULL) ? cap : 0u;
        st->index_dirty = false;
    } else {
        /* Preserve index_dirty and existing index so shortcuts recover after OOM. */
        if (nb != NULL) lnv_free(ui->alloc, nb, (size_t)cap * sizeof(LnvKmBucket_), LNV_ALIGNOF(LnvKmBucket_));
        lnv_vec_destroy(&new_entries);
    }
    if (ov_map != NULL) lnv_free(ui->alloc, ov_map, (size_t)ov_cap * sizeof(LnvKmOvSlot_), LNV_ALIGNOF(LnvKmOvSlot_));
    lnv_vec_destroy(&temp_entries);
    lnv_vec_destroy(&snaps);
}

static const LnvKmBucket_ *km_lookup_bucket_(const LnvUiKeymapState_ *st, LnvKey key, LnvKeyMods mods)
{
    uint32_t slot;
    if (st->buckets == NULL || st->bucket_cap == 0u) return NULL;
    slot = (uint32_t)km_hash_stroke_(key, mods) & (st->bucket_cap - 1u);
    while (st->buckets[slot].used) {
        if (st->buckets[slot].key == key && st->buckets[slot].mods == mods) {
            return &st->buckets[slot];
        }
        slot = (slot + 1u) & (st->bucket_cap - 1u);
    }
    return NULL;
}

static void km_emit_chord_event_(LnvUi *ui, LnvUiEventType ev_type, LnvShortcut first,
                                 LnvKeyChordCancelReason reason)
{
    LnvKeyChordEventArgs args;
    memset(&args, 0, sizeof(args));
    args.pending.first = first;
    args.pending.second.key = LNV_KEY_UNKNOWN;
    args.pending.second.mods = 0u;
    args.reason = reason;
    (void)lnv_uiev_dispatch_ext_(ui, ui->root, ev_type, LNV_ROUTING_DIRECT, &args);
}

void lnv_ui_keymap_cancel_pending_(LnvUi *ui, uint32_t reason)
{
    LnvShortcut prev;
    if (!ui->chord_pending) return;
    prev = ui->chord_first;
    ui->chord_pending = false;
    ui->chord_first.key = LNV_KEY_UNKNOWN;
    ui->chord_first.mods = 0u;
    ui->chord_deadline_ns = INT64_MAX;
    km_emit_chord_event_(ui, LNV_UI_EVENT_KEY_CHORD_CANCELLED, prev, reason);
}

void lnv_ui_keymap_flush_timeout_(LnvUi *ui, int64_t now_ns)
{
    if (ui->chord_pending && ui->chord_deadline_ns <= now_ns) {
        lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_TIMEOUT);
    }
}

void lnv_ui_keymap_on_key_up_(LnvUi *ui, LnvKey key)
{
    if (ui == NULL) return;
    if (ui->suppress_repeat_key_active && key == ui->suppress_repeat_key) {
        ui->suppress_repeat_key_active = false;
        ui->suppress_repeat_key = LNV_KEY_UNKNOWN;
    }
    if (ui->suppress_text_active && key == ui->suppress_text_key) {
        ui->suppress_text_active = false;
        ui->suppress_text_key = LNV_KEY_UNKNOWN;
        ui->suppress_text_time_ns = 0;
    }
}

static uint32_t km_build_scope_chain_(const LnvUi *ui, LnvNode focus,
                                      LnvNode scope_chain[LNV_UI_MAX_DEPTH + 3u])
{
    uint32_t slen = 0u;
    LnvNode cur_h = (focus.id != 0u) ? focus : lnv_ui_viewport_root_(ui, ui->active_viewport);
    while (cur_h.id != 0u && slen < LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        if (cn == NULL) break;
        scope_chain[slen++] = cur_h;
        cur_h = cn->parent;
    }
    scope_chain[slen++].id = 0u;
    return slen;
}

/* Single source of truth shared by key-down dispatch and native menu shortcut resolution. */
uint32_t lnv_ui_keymap_resolve_first_stroke_(LnvUi *ui, LnvNode focus, LnvKey key, LnvKeyMods mods,
                                             LnvCommand *out_command)
{
    LnvUiKeymapState_ *st;
    LnvKeyMods norm_mods;
    LnvNode scope_chain[LNV_UI_MAX_DEPTH + 3u];
    uint32_t slen, s, bi;
    const LnvKmBucket_ *bk;

    if (out_command != NULL) out_command->id = 0u;
    if (ui == NULL || ui->keymap_state == NULL || key == LNV_KEY_UNKNOWN) {
        return LNV_KEYMAP_RESOLVE_NONE;
    }
    st = (LnvUiKeymapState_ *)ui->keymap_state;
    if (st->index_dirty) km_rebuild_index_(ui, st);

    norm_mods = lnv_uiev_normalize_mods_(mods);
    bk = km_lookup_bucket_(st, key, norm_mods);
    if (bk == NULL) return LNV_KEYMAP_RESOLVE_NONE;

    slen = km_build_scope_chain_(ui, focus, scope_chain);
    for (s = 0u; s < slen; ++s) {
        bool has_prefix = false;
        LnvCommand single_cmd = {0u};
        for (bi = 0u; bi < bk->count; ++bi) {
            const LnvKmIndexEntry_ *ie = LNV_VEC_AT(&st->index_entries, LnvKmIndexEntry_, bk->start + bi);
            if (ie->scope.id != scope_chain[s].id || !lnv_ui_command_is_enabled(ui, ie->cmd)) continue;
            if (ie->chord.second.key != LNV_KEY_UNKNOWN) {
                has_prefix = true;
            } else if (single_cmd.id == 0u) {
                single_cmd = ie->cmd;
            }
        }
        if (has_prefix) return LNV_KEYMAP_RESOLVE_PREFIX;
        if (single_cmd.id != 0u) {
            if (out_command != NULL) *out_command = single_cmd;
            return LNV_KEYMAP_RESOLVE_COMMAND;
        }
    }
    return LNV_KEYMAP_RESOLVE_NONE;
}

bool lnv_ui_keymap_on_key_down_(LnvUi *ui, const LnvEvent *ev, bool altgr_produces_text)
{
    LnvUiKeymapState_ *st = (LnvUiKeymapState_ *)ui->keymap_state;
    LnvKey key = ev->u.key.key;
    LnvKeyMods norm_mods = lnv_uiev_normalize_mods_(ev->u.key.mods);
    LnvNode scope_chain[LNV_UI_MAX_DEPTH + 3u];
    uint32_t slen = 0u, s, bi;
    const LnvKmBucket_ *bk;

    if (st == NULL || key == LNV_KEY_UNKNOWN) return false;

    /* Validate IME composition state against session gen & focused node so abandoned
     * compositions (focus change / node destroy) never permanently disable shortcuts. */
    if (ui->ime_composing) {
        if (ui->ime_composing_gen != ui->ime_session_gen ||
            ui->ime_composing_node.id == 0u ||
            ui->ime_composing_node.id != ui->focused_node.id ||
            lnv_ui_get_node_(ui, ui->ime_composing_node) == NULL) {
            ui->ime_composing = false;
            ui->ime_composing_gen = 0u;
            ui->ime_composing_node.id = 0u;
        } else {
            if (ui->chord_pending) {
                lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_IME);
            }
            return false;
        }
    }

    /* Check chord timeout using event timestamp (beats late frame pump timestamps). */
    if (ui->chord_pending && ev->timestamp_ns > 0 && ui->chord_deadline_ns <= ev->timestamp_ns) {
        lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_TIMEOUT);
    }

    /* Handle key auto-repeat for chord sequences and consumed second strokes. */
    if (ev->u.key.repeat) {
        if (ui->chord_pending) {
            /* Swallow held repeats of the first stroke (or any key) while pending. */
            return true;
        }
        if (ui->suppress_repeat_key_active && key == ui->suppress_repeat_key) {
            ui->suppress_text_active = true;
            ui->suppress_text_key = key;
            ui->suppress_text_time_ns = ev->timestamp_ns;
            return true;
        }
    }

    /* AltGr (synthesized Ctrl+Alt producing text) is bypassed ONLY when IDLE;
     * when awaiting a second chord stroke, RFC-0028 §4.1 requires cancelling & consuming it. */
    if (!ui->chord_pending && altgr_produces_text &&
        (norm_mods & (LNV_MOD_CTRL | LNV_MOD_ALT)) == (LNV_MOD_CTRL | LNV_MOD_ALT) &&
        (norm_mods & LNV_MOD_SUPER) == 0u) {
        return false;
    }

    if (ui->chord_pending && km_is_pure_modifier_(key, ev->u.key.scancode)) {
        return false;
    }

    if (ui->chord_pending) {
        if (key == LNV_KEY_ESCAPE && norm_mods == 0u) {
            ui->suppress_repeat_key_active = true;
            ui->suppress_repeat_key = key;
            lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_ESCAPE);
            return true;
        }
        if (st->index_dirty) km_rebuild_index_(ui, st);
        slen = km_build_scope_chain_(ui, ui->focused_node, scope_chain);
        bk = km_lookup_bucket_(st, ui->chord_first.key, ui->chord_first.mods);
        if (bk != NULL) {
            for (s = 0u; s < slen; ++s) {
                for (bi = 0u; bi < bk->count; ++bi) {
                    const LnvKmIndexEntry_ *ie = LNV_VEC_AT(&st->index_entries, LnvKmIndexEntry_, bk->start + bi);
                    if (ie->scope.id != scope_chain[s].id || !lnv_ui_command_is_enabled(ui, ie->cmd)) continue;
                    if (ie->chord.second.key == key && ie->chord.second.mods == norm_mods) {
                        LnvCommand h = ie->cmd;
                        ui->chord_pending = false;
                        ui->chord_first.key = LNV_KEY_UNKNOWN;
                        ui->chord_first.mods = 0u;
                        ui->chord_deadline_ns = INT64_MAX;
                        ui->suppress_text_active = true;
                        ui->suppress_text_key = key;
                        ui->suppress_text_time_ns = ev->timestamp_ns;
                        ui->suppress_repeat_key_active = true;
                        ui->suppress_repeat_key = key;
                        (void)lnv_ui_command_execute(ui, h);
                        return true;
                    }
                }
            }
        }
        /* Non-modifier mismatch (including AltGr chars): cancel pending chord and suppress key/text. */
        ui->suppress_text_active = true;
        ui->suppress_text_key = key;
        ui->suppress_text_time_ns = ev->timestamp_ns;
        ui->suppress_repeat_key_active = true;
        ui->suppress_repeat_key = key;
        lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_MISMATCH);
        return true;
    }

    {
        LnvCommand hit = {0u};
        uint32_t res = lnv_ui_keymap_resolve_first_stroke_(ui, ui->focused_node, key, norm_mods, &hit);
        if (res == LNV_KEYMAP_RESOLVE_PREFIX) {
            int64_t now_ns = (ev->timestamp_ns > 0) ? ev->timestamp_ns
                             : (ui->has_frame ? ui->frame.time_ns : lnv_time_now_ns());
            int64_t dur_ns = (int64_t)ui->chord_timeout_ms * LNV_NS_PER_MS;
            ui->chord_pending = true;
            ui->chord_first.key = key;
            ui->chord_first.mods = norm_mods;
            ui->chord_deadline_ns = (now_ns <= INT64_MAX - dur_ns) ? (now_ns + dur_ns) : INT64_MAX;
            km_emit_chord_event_(ui, LNV_UI_EVENT_KEY_CHORD_PENDING, ui->chord_first, LNV_KEY_CHORD_CANCEL_NONE);
            return true;
        }
        if (res == LNV_KEYMAP_RESOLVE_COMMAND && hit.id != 0u) {
            (void)lnv_ui_command_execute(ui, hit);
            return true;
        }
    }
    return false;
}

static bool km_scopes_overlap_(const LnvUi *ui, LnvNode a, LnvNode b)
{
    if (a.id == 0u || b.id == 0u || a.id == b.id) return true;
    return lnv_uiev_is_ancestor_ext_(ui, a, b) || lnv_uiev_is_ancestor_ext_(ui, b, a);
}

static void km_mark_menus_dirty_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvNode child;
    if (n == NULL) return;
    if (n->widget_id == LNV_WIDGET_MENU || n->widget_id == LNV_WIDGET_MENU_ITEM) {
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    }
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        km_mark_menus_dirty_(ui, child);
        child = cn->next_sibling;
    }
}

static void km_mark_all_menus_dirty_(LnvUi *ui)
{
    size_t i;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    km_mark_menus_dirty_(ui, ui->root);
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (pe->content.id != 0u) {
            lnv_uistyle_mark_subtree_dirty_(ui, pe->content);
            km_mark_menus_dirty_(ui, pe->content);
        }
    }
}

static void km_notify_all_named_(LnvUi *ui, const char *name)
{
    LnvVec handles;
    size_t i;
    /* Mark style and Menu measure dirty (including open popups) so shortcut labels & widths update. */
    km_mark_all_menus_dirty_(ui);
    if (ui->cmd_listeners.count == 0u && ui->internal_cmd_listeners.count == 0u) return;
    lnv_vec_init(&handles, ui->alloc, sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
    if (name != NULL) {
        (void)lnv_uiev_collect_commands_by_name_(ui, name, &handles);
    } else {
        LnvVec snaps;
        lnv_vec_init(&snaps, ui->alloc, sizeof(LnvUiCmdSnap_), LNV_ALIGNOF(LnvUiCmdSnap_));
        if (lnv_uiev_snapshot_commands_(ui, &snaps) == LNV_OK) {
            for (i = 0u; i < snaps.count; ++i) {
                const LnvUiCmdSnap_ *sn = LNV_VEC_AT(&snaps, LnvUiCmdSnap_, i);
                (void)lnv_vec_push(&handles, &sn->handle);
            }
        }
        lnv_vec_destroy(&snaps);
    }
    for (i = 0u; i < handles.count; ++i) {
        LnvCommand h = *LNV_VEC_AT(&handles, LnvCommand, i);
        lnv_uiev_notify_cmd_change_(ui, h, LNV_COMMAND_CHANGE_SHORTCUT);
    }
    lnv_vec_destroy(&handles);
}

static void km_notify_changed_overrides_(LnvUi *ui, const LnvVec *old_ovs, const LnvVec *new_ovs)
{
    LnvVec snaps;
    LnvVec handles;
    size_t i, j;
    km_mark_all_menus_dirty_(ui);
    if (ui->cmd_listeners.count == 0u && ui->internal_cmd_listeners.count == 0u) return;
    lnv_vec_init(&snaps, ui->alloc, sizeof(LnvUiCmdSnap_), LNV_ALIGNOF(LnvUiCmdSnap_));
    lnv_vec_init(&handles, ui->alloc, sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
    if (lnv_uiev_snapshot_commands_(ui, &snaps) == LNV_OK) {
        for (i = 0u; i < snaps.count; ++i) {
            const LnvUiCmdSnap_ *sn = LNV_VEC_AT(&snaps, LnvUiCmdSnap_, i);
            size_t nlen = strlen(sn->name);
            const LnvKmOverride_ *old_ov = NULL, *new_ov = NULL;
            LnvKeyChord old_ch[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
            LnvKeyChord new_ch[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
            uint32_t old_n, new_n;
            for (j = 0u; j < old_ovs->count; ++j) {
                const LnvKmOverride_ *o = LNV_VEC_AT(old_ovs, LnvKmOverride_, j);
                if (o->name_len == nlen && memcmp(o->command_name, sn->name, nlen) == 0) {
                    old_ov = o; break;
                }
            }
            for (j = 0u; j < new_ovs->count; ++j) {
                const LnvKmOverride_ *o = LNV_VEC_AT(new_ovs, LnvKmOverride_, j);
                if (o->name_len == nlen && memcmp(o->command_name, sn->name, nlen) == 0) {
                    new_ov = o; break;
                }
            }
            old_n = km_effective_with_ov_(old_ov, sn, old_ch, NULL);
            new_n = km_effective_with_ov_(new_ov, sn, new_ch, NULL);
            if (!km_chord_lists_eq_(old_ch, old_n, new_ch, new_n)) {
                (void)lnv_vec_push(&handles, &sn->handle);
            }
        }
    }
    lnv_vec_destroy(&snaps);
    for (i = 0u; i < handles.count; ++i) {
        LnvCommand h = *LNV_VEC_AT(&handles, LnvCommand, i);
        lnv_uiev_notify_cmd_change_(ui, h, LNV_COMMAND_CHANGE_SHORTCUT);
    }
    lnv_vec_destroy(&handles);
}

LnvResult lnv_ui_keymap_set_chord_timeout_ms(LnvUi *ui, uint32_t timeout_ms)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_keymap_set_chord_timeout_ms");
    if (r != LNV_OK) return r;
    if (timeout_ms < 200u || timeout_ms > 10000u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_keymap_set_chord_timeout_ms: timeout must be in [200, 10000]");
    }
    ui->chord_timeout_ms = timeout_ms;
    return LNV_OK;
}

LnvResult lnv_ui_keymap_set_user(LnvUi *ui, const char *command_name,
                                 const LnvKeyChord *chords, uint32_t count)
{
    LnvUiKeymapState_ *st;
    LnvKmOverride_ *existing;
    size_t nlen, i;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && command_name != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_keymap_set_user");
    if (r != LNV_OK) return r;
    st = (LnvUiKeymapState_ *)ui->keymap_state;
    nlen = strlen(command_name);
    if (!lnv_uiev_clean_str_ok_(command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_set_user: invalid command_name");
    }
    if (count > LNV_KEYMAP_MAX_CHORDS_PER_COMMAND) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_keymap_set_user: too many chords (%u > %u)",
                            (unsigned)count, (unsigned)LNV_KEYMAP_MAX_CHORDS_PER_COMMAND);
    }
    if (count > 0u && chords == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_set_user: chords is NULL");
    }
    for (i = 0u; i < count; ++i) {
        if (!km_chord_valid_(chords[i])) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_set_user: invalid chord");
        }
    }

    existing = km_find_override_(st, command_name, nlen, NULL);
    if (existing != NULL) {
        existing->chord_count = count;
        if (count > 0u) memcpy(existing->chords, chords, (size_t)count * sizeof(LnvKeyChord));
    } else {
        LnvKmOverride_ ov;
        if (st->overrides.count >= LNV_KEYMAP_MAX_BINDINGS) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_keymap_set_user: max bindings reached");
        }
        memset(&ov, 0, sizeof(ov));
        ov.command_name = lnv_uival_strdup_(ui->alloc, command_name, nlen);
        if (ov.command_name == NULL) return LNV_ERR_OUT_OF_MEMORY;
        ov.name_len = nlen;
        ov.chord_count = count;
        if (count > 0u) memcpy(ov.chords, chords, (size_t)count * sizeof(LnvKeyChord));
        r = lnv_vec_push(&st->overrides, &ov);
        if (r != LNV_OK) {
            lnv_uival_strfree_(ui->alloc, ov.command_name);
            return r;
        }
    }
    st->index_dirty = true;
    st->keymap_gen++;
    km_notify_all_named_(ui, command_name);
    return LNV_OK;
}

LnvResult lnv_ui_keymap_reset_user(LnvUi *ui, const char *command_name)
{
    LnvUiKeymapState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_keymap_reset_user");
    if (r != LNV_OK) return r;
    st = (LnvUiKeymapState_ *)ui->keymap_state;
    if (command_name == NULL) {
        km_free_overrides_(ui, &st->overrides);
        st->index_dirty = true;
        st->keymap_gen++;
        km_notify_all_named_(ui, NULL);
        return LNV_OK;
    }
    {
        size_t idx = 0u;
        size_t nlen = strlen(command_name);
        LnvKmOverride_ *ov;
        if (!lnv_uiev_clean_str_ok_(command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_reset_user: invalid command_name");
        }
        ov = km_find_override_(st, command_name, nlen, &idx);
        if (ov != NULL) {
            lnv_uival_strfree_(ui->alloc, ov->command_name);
            if (idx + 1u < st->overrides.count) {
                *ov = *LNV_VEC_AT(&st->overrides, LnvKmOverride_, st->overrides.count - 1u);
            }
            st->overrides.count--;
            st->index_dirty = true;
            st->keymap_gen++;
            km_notify_all_named_(ui, command_name);
        }
    }
    return LNV_OK;
}

LnvResult lnv_ui_keymap_get_effective(const LnvUi *ui, const char *command_name, LnvNode scope,
                                      LnvKeyChord *out_chords, uint32_t cap, uint32_t *out_count,
                                      LnvKeybindingOrigin *out_origin)
{
    const LnvUiKeymapState_ *st;
    LnvCommand cmd = {0u};
    LnvKeyChord chords[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
    uint32_t n = 0u;
    LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && command_name != NULL && out_count != NULL);
    *out_count = 0u;
    if (out_origin != NULL) *out_origin = LNV_KEYBINDING_DEFAULT;
    r = lnv_ui_enter_(ui, "lnv_ui_keymap_get_effective");
    if (r != LNV_OK) return r;
    if (!lnv_uiev_clean_str_ok_(command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_get_effective: invalid command_name");
    }
    if (scope.id != 0u && lnv_ui_get_node_(ui, scope) == NULL) return LNV_ERR_STALE_HANDLE;
    st = (const LnvUiKeymapState_ *)ui->keymap_state;

    /* Check user override first (even if command is not registered yet). */
    {
        const LnvKmOverride_ *ov = km_find_override_(st, command_name, strlen(command_name), NULL);
        if (ov != NULL) {
            n = ov->chord_count;
            if (n > 0u) memcpy(chords, ov->chords, (size_t)n * sizeof(LnvKeyChord));
            orig = (n == 0u) ? LNV_KEYBINDING_USER_UNBIND : LNV_KEYBINDING_USER_OVERRIDE;
        } else if (lnv_ui_find_command(ui, command_name, scope, &cmd) == LNV_OK) {
            LnvCommandInfo ci = lnv_command_info_default();
            if (lnv_ui_command_get_info(ui, cmd, &ci) == LNV_OK && ci.default_first.key != LNV_KEY_UNKNOWN) {
                chords[0].first = ci.default_first;
                chords[0].second = ci.default_second;
                n = 1u;
            }
        }
    }

    *out_count = n;
    if (out_origin != NULL) *out_origin = orig;
    if (out_chords != NULL && cap > 0u && n > 0u) {
        uint32_t take = (n < cap) ? n : cap;
        memcpy(out_chords, chords, (size_t)take * sizeof(LnvKeyChord));
    }
    return LNV_OK;
}

LnvResult lnv_ui_keymap_find_conflicts(const LnvUi *ui, LnvKeyChord chord, LnvNode scope,
                                       LnvKeybindingConflict *out, uint32_t cap, uint32_t *out_total)
{
    const LnvUiKeymapState_ *st;
    LnvVec snaps;
    uint32_t total = 0u;
    size_t i, j;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out_total != NULL);
    *out_total = 0u;
    r = lnv_ui_enter_(ui, "lnv_ui_keymap_find_conflicts");
    if (r != LNV_OK) return r;
    if (!km_chord_valid_(chord)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_keymap_find_conflicts: invalid chord");
    }
    if (scope.id != 0u && lnv_ui_get_node_(ui, scope) == NULL) return LNV_ERR_STALE_HANDLE;

    st = (const LnvUiKeymapState_ *)ui->keymap_state;
    lnv_vec_init(&snaps, ui->alloc, sizeof(LnvUiCmdSnap_), LNV_ALIGNOF(LnvUiCmdSnap_));
    r = lnv_uiev_snapshot_commands_(ui, &snaps);
    if (r != LNV_OK) {
        lnv_vec_destroy(&snaps);
        return r;
    }

    for (i = 0u; i < snaps.count; ++i) {
        const LnvUiCmdSnap_ *sn = LNV_VEC_AT(&snaps, LnvUiCmdSnap_, i);
        LnvKeyChord eff[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
        uint32_t n;
        if (!km_scopes_overlap_(ui, scope, sn->scope)) continue;
        n = km_effective_for_snap_(st, sn, eff, NULL);
        for (j = 0u; j < n; ++j) {
            LnvKeyConflictKind kind = 0u;
            if (km_chord_eq_(chord, eff[j])) {
                kind = LNV_KEY_CONFLICT_EXACT;
            } else if (km_shortcut_eq_(chord.first, eff[j].first) &&
                       ((chord.second.key == LNV_KEY_UNKNOWN) != (eff[j].second.key == LNV_KEY_UNKNOWN))) {
                kind = LNV_KEY_CONFLICT_PREFIX;
            }
            if (kind != 0u) {
                if (out != NULL && total < cap) {
                    LnvKeybindingConflict *cf = &out[total];
                    size_t nl = strlen(sn->name);
                    if (nl >= sizeof(cf->command_name)) nl = sizeof(cf->command_name) - 1u;
                    memset(cf, 0, sizeof(*cf));
                    cf->kind = kind;
                    cf->existing_chord = eff[j];
                    cf->existing_scope = sn->scope;
                    memcpy(cf->command_name, sn->name, nl);
                    cf->command_name[nl] = '\0';
                }
                total++;
            }
        }
    }

    lnv_vec_destroy(&snaps);
    *out_total = total;
    return LNV_OK;
}

static bool km_format_shortcut_portable_(LnvShortcut sc, bool portable_primary, char out[64])
{
    size_t pos = 0u;
    LnvKeyMods mods = sc.mods;
    char tmp[16];
    const char *kname;
    out[0] = '\0';
    if (sc.key == LNV_KEY_UNKNOWN) return false;
    if (portable_primary) {
        if ((mods & LNV_MOD_PRIMARY) != 0u) {
            int n = snprintf(out + pos, 64u - pos, "Primary+");
            if (n > 0) pos += (size_t)n;
        }
        mods &= ~LNV_MOD_PRIMARY;
    } else {
        mods = lnv_uiev_normalize_mods_(mods);
    }
    if ((mods & LNV_MOD_CTRL) != 0u) {
        int n = snprintf(out + pos, 64u - pos, "Ctrl+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_ALT) != 0u) {
        int n = snprintf(out + pos, 64u - pos, "Alt+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_SHIFT) != 0u) {
        int n = snprintf(out + pos, 64u - pos, "Shift+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_SUPER) != 0u) {
#if defined(__APPLE__)
        int n = snprintf(out + pos, 64u - pos, portable_primary ? "Super+" : "Cmd+");
#else
        int n = snprintf(out + pos, 64u - pos, "Super+");
#endif
        if (n > 0) pos += (size_t)n;
    }
    if (portable_primary && sc.key == (LnvKey)',') {
        (void)snprintf(out + pos, 64u - pos, "Comma");
        return true;
    }
    kname = lnv_uiev_key_name_(sc.key, tmp);
    if (kname != NULL) {
        (void)snprintf(out + pos, 64u - pos, "%s", kname);
        return true;
    }
    if ((sc.key & LNV_KEY_SCANCODE_MASK) != 0u) {
        uint32_t sc_num = (uint32_t)(sc.key & ~LNV_KEY_SCANCODE_MASK);
        if (sc_num <= 512u) {
            (void)snprintf(out + pos, 64u - pos, "Sc%u", (unsigned)sc_num);
            return true;
        }
        return false;
    }
    if (sc.key >= 0x80u && sc.key <= 0x10FFFFu && !(sc.key >= 0xD800u && sc.key <= 0xDFFFu)) {
        (void)snprintf(out + pos, 64u - pos, "U%04X", (unsigned)sc.key);
        return true;
    }
    return false;
}

LnvResult lnv_ui_keymap_format_chord(const LnvUi *ui, LnvKeyChord chord,
                                     char *buf, size_t cap, size_t *out_len)
{
    char s1[64], s2[64], built[140];
    size_t len;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    if (chord.first.key == LNV_KEY_UNKNOWN) {
        if (out_len != NULL) *out_len = 0u;
        if (buf != NULL && cap > 0u) buf[0] = '\0';
        return LNV_OK;
    }
    if (!km_format_shortcut_portable_(chord.first, false, s1)) {
        return lnv_context_fail(ui->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_ui_keymap_format_chord: unsupported first key");
    }
    if (chord.second.key != LNV_KEY_UNKNOWN) {
        if (!km_format_shortcut_portable_(chord.second, false, s2)) {
            return lnv_context_fail(ui->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_ui_keymap_format_chord: unsupported second key");
        }
        (void)snprintf(built, sizeof(built), "%s, %s", s1, s2);
    } else {
        (void)snprintf(built, sizeof(built), "%s", s1);
    }
    len = strlen(built);
    if (out_len != NULL) *out_len = len;
    if (buf == NULL || cap == 0u) return LNV_OK;
    if (cap <= len) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(buf, built, len + 1u);
    return LNV_OK;
}

static bool km_parse_key_token_(const char *tok, size_t len, LnvKey *out_key)
{
    char low[24];
    size_t i;
    if (len == 0u || len >= sizeof(low)) return false;
    for (i = 0u; i < len; ++i) {
        char c = tok[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        low[i] = c;
    }
    low[len] = '\0';
    if (len == 1u && (unsigned char)low[0] >= 0x21u && (unsigned char)low[0] <= 0x7Eu) {
        *out_key = (LnvKey)(unsigned char)low[0];
        return true;
    }
    if (strcmp(low, "enter") == 0 || strcmp(low, "return") == 0) { *out_key = LNV_KEY_RETURN; return true; }
    if (strcmp(low, "esc") == 0 || strcmp(low, "escape") == 0) { *out_key = LNV_KEY_ESCAPE; return true; }
    if (strcmp(low, "backspace") == 0) { *out_key = LNV_KEY_BACKSPACE; return true; }
    if (strcmp(low, "tab") == 0) { *out_key = LNV_KEY_TAB; return true; }
    if (strcmp(low, "space") == 0) { *out_key = LNV_KEY_SPACE; return true; }
    if (strcmp(low, "delete") == 0 || strcmp(low, "del") == 0) { *out_key = LNV_KEY_DELETE; return true; }
    if (strcmp(low, "insert") == 0) { *out_key = LNV_KEY_INSERT; return true; }
    if (strcmp(low, "home") == 0) { *out_key = LNV_KEY_HOME; return true; }
    if (strcmp(low, "end") == 0) { *out_key = LNV_KEY_END; return true; }
    if (strcmp(low, "pageup") == 0) { *out_key = LNV_KEY_PAGEUP; return true; }
    if (strcmp(low, "pagedown") == 0) { *out_key = LNV_KEY_PAGEDOWN; return true; }
    if (strcmp(low, "left") == 0) { *out_key = LNV_KEY_LEFT; return true; }
    if (strcmp(low, "right") == 0) { *out_key = LNV_KEY_RIGHT; return true; }
    if (strcmp(low, "up") == 0) { *out_key = LNV_KEY_UP; return true; }
    if (strcmp(low, "down") == 0) { *out_key = LNV_KEY_DOWN; return true; }
    if (strcmp(low, "comma") == 0) { *out_key = (LnvKey)','; return true; }
    if (low[0] == 's' && low[1] == 'c' && len >= 3u && len <= 6u) {
        uint32_t sc_num = 0u;
        for (i = 2u; i < len; ++i) {
            if (low[i] < '0' || low[i] > '9') return false;
            sc_num = sc_num * 10u + (uint32_t)(low[i] - '0');
        }
        if (sc_num > 0u && sc_num <= 512u) {
            *out_key = LNV_KEY_FROM_SCANCODE(sc_num);
            return true;
        }
        return false;
    }
    if (low[0] == 'u' && len >= 5u && len <= 7u) {
        uint32_t cp = 0u;
        bool all_hex = true;
        for (i = 1u; i < len; ++i) {
            char c = low[i];
            uint32_t d;
            if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
            else { all_hex = false; break; }
            cp = (cp << 4) | d;
        }
        if (all_hex && cp >= 0x80u && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
            *out_key = (LnvKey)cp;
            return true;
        }
    }
    if (low[0] == 'f' && (len == 2u || len == 3u)) {
        uint32_t num = 0u;
        for (i = 1u; i < len; ++i) {
            if (low[i] < '0' || low[i] > '9') return false;
            num = num * 10u + (uint32_t)(low[i] - '0');
        }
        if (num >= 1u && num <= 12u) {
            *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + (num - 1u));
            return true;
        }
    }
    return false;
}

static bool km_parse_shortcut_str_(const char *s, size_t len, LnvShortcut *out)
{
    LnvKeyMods mods = 0u;
    LnvKey key = LNV_KEY_UNKNOWN;
    size_t pos = 0u;
    while (pos < len && (s[pos] == ' ' || s[pos] == '\t')) pos++;
    while (len > pos && (s[len - 1u] == ' ' || s[len - 1u] == '\t')) len--;
    if (pos >= len) return false;

    for (;;) {
        size_t start = pos;
        size_t tlen;
        bool has_more = false;
        /* Handle literal '+' key at end like "Ctrl++". */
        if (s[pos] == '+' && pos + 1u == len) {
            if (key != LNV_KEY_UNKNOWN) return false;
            key = (LnvKey)'+';
            break;
        }
        while (pos < len && s[pos] != '+') pos++;
        tlen = pos - start;
        if (pos < len && s[pos] == '+') {
            has_more = true;
            pos++;
        }
        if (has_more) {
            if (tlen == 7u && memcmp(s + start, "Primary", 7u) == 0) mods |= LNV_MOD_PRIMARY;
            else if (tlen == 4u && memcmp(s + start, "Ctrl", 4u) == 0) mods |= LNV_MOD_CTRL;
            else if (tlen == 3u && memcmp(s + start, "Alt", 3u) == 0) mods |= LNV_MOD_ALT;
            else if (tlen == 5u && memcmp(s + start, "Shift", 5u) == 0) mods |= LNV_MOD_SHIFT;
            else if ((tlen == 5u && memcmp(s + start, "Super", 5u) == 0) ||
                     (tlen == 3u && memcmp(s + start, "Cmd", 3u) == 0)) mods |= LNV_MOD_SUPER;
            else return false;
        } else {
            if (!km_parse_key_token_(s + start, tlen, &key)) return false;
            break;
        }
    }
    if (key == LNV_KEY_UNKNOWN) return false;
    out->key = key;
    out->mods = mods;
    return true;
}

static bool km_parse_chord_str_(const char *s, size_t len, LnvKeyChord *out)
{
    const char *sep = NULL;
    size_t i;
    memset(out, 0, sizeof(*out));
    if (len == 0u || len > LNV_KEYMAP_MAX_KEY_STR_BYTES) return false;
    if (memchr(s, '\0', len) != NULL) return false;
    /* Find a chord-separating comma:
     * - A comma directly after a modifier '+' (e.g. "Ctrl+,") is a literal comma key.
     * - When the preceding '+' is itself the literal key (at segment start or after another '+',
     *   e.g. "Ctrl++, A" or "+, A"), the comma IS the chord separator.
     * - A bare trailing comma as the entire second segment (e.g. "Ctrl+K, ,") is a literal comma. */
    for (i = 0u; i < len; ++i) {
        if (s[i] == ',') {
            bool is_literal_key = false;
            if (i > 0u && s[i - 1u] == '+') {
                size_t seg_start = (sep != NULL) ? (size_t)(sep + 1 - s) : 0u;
                size_t p = i - 1u;
                bool plus_is_key = (p == seg_start) || (p > seg_start && s[p - 1u] == '+');
                if (!plus_is_key) {
                    is_literal_key = true;
                }
            } else if (sep != NULL && i + 1u == len) {
                size_t k = (size_t)(sep + 1 - s);
                while (k < i && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k == i) {
                    is_literal_key = true;
                }
            }
            if (is_literal_key) continue;
            if (sep != NULL) return false; /* Reject a third segment or trailing comma. */
            sep = s + i;
        }
    }
    if (sep == NULL) {
        return km_parse_shortcut_str_(s, len, &out->first);
    }
    if (!km_parse_shortcut_str_(s, (size_t)(sep - s), &out->first)) return false;
    return km_parse_shortcut_str_(sep + 1, len - (size_t)(sep + 1 - s), &out->second);
}

LnvResult lnv_ui_keymap_save_json(const LnvUi *ui, LnvStrBuf *out_json)
{
    const LnvUiKeymapState_ *st;
    LnvStrBuf tmp;
    LnvJsonWriter w;
    size_t i, j;
    LnvResult r = LNV_OK;

    LNV_VERIFY_ARG(ui != NULL && out_json != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_keymap_save_json");
    if (r != LNV_OK) return r;
    st = (const LnvUiKeymapState_ *)ui->keymap_state;
    lnv_strbuf_init(&tmp, ui->alloc);

    (void)lnv_json_writer_init(&w, &tmp, 0u);
    (void)lnv_json_begin_object(&w);
    (void)lnv_json_write_key(&w, "version");
    (void)lnv_json_write_u64(&w, 1u);
    (void)lnv_json_write_key(&w, "bindings");
    (void)lnv_json_begin_array(&w);
    for (i = 0u; r == LNV_OK && i < st->overrides.count; ++i) {
        const LnvKmOverride_ *ov = LNV_VEC_AT(&st->overrides, LnvKmOverride_, i);
        (void)lnv_json_begin_object(&w);
        (void)lnv_json_write_key(&w, "command");
        (void)lnv_json_write_string_n(&w, lnv_str_make(ov->command_name, ov->name_len));
        (void)lnv_json_write_key(&w, "keys");
        (void)lnv_json_begin_array(&w);
        for (j = 0u; r == LNV_OK && j < ov->chord_count; ++j) {
            char s1[64], s2[64], full[140];
            if (!km_format_shortcut_portable_(ov->chords[j].first, true, s1)) {
                r = LNV_ERR_INVALID_ARGUMENT;
                break;
            }
            if (ov->chords[j].second.key != LNV_KEY_UNKNOWN) {
                if (!km_format_shortcut_portable_(ov->chords[j].second, true, s2)) {
                    r = LNV_ERR_INVALID_ARGUMENT;
                    break;
                }
                (void)snprintf(full, sizeof(full), "%s, %s", s1, s2);
            } else {
                (void)snprintf(full, sizeof(full), "%s", s1);
            }
            (void)lnv_json_write_string(&w, full);
        }
        (void)lnv_json_end_array(&w);
        (void)lnv_json_end_object(&w);
        if (r == LNV_OK && tmp.len > LNV_KEYMAP_MAX_JSON_BYTES) {
            r = LNV_ERR_LIMIT_EXCEEDED;
        }
    }
    if (r == LNV_OK) {
        (void)lnv_json_end_array(&w);
        (void)lnv_json_end_object(&w);
        r = lnv_json_writer_finish(&w);
    }
    if (r == LNV_OK && tmp.len > LNV_KEYMAP_MAX_JSON_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r == LNV_OK) {
        LnvStrBuf old = *out_json;
        *out_json = tmp;
        lnv_strbuf_destroy(&old);
        return LNV_OK;
    }
    lnv_strbuf_destroy(&tmp);
    return r;
}

LnvResult lnv_ui_keymap_load_json(LnvUi *ui, const char *json, size_t len)
{
    LnvUiKeymapState_ *st;
    LnvJsonParseDesc desc;
    LnvJsonError error;
    LnvJsonDoc *doc = NULL;
    LnvVec next_overrides;
    const LnvJsonValue *root, *ver_v, *bind_v;
    int64_t ver = 0;
    uint32_t i, j, m;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && (json != NULL || len == 0u));
    r = lnv_ui_check_mutable_(ui, "lnv_ui_keymap_load_json");
    if (r != LNV_OK) return r;
    if (len == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: empty JSON");
    }
    if (len > LNV_KEYMAP_MAX_JSON_BYTES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_keymap_load_json: JSON exceeds 256 KiB");
    }

    desc = lnv_json_parse_desc_default();
    desc.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
    desc.max_bytes = LNV_KEYMAP_MAX_JSON_BYTES;
    desc.max_depth = LNV_KEYMAP_MAX_JSON_DEPTH;
    /* 2048 bindings * (obj + 2 keys + command + keys_arr + 4 chords) + 5 for the root = 18,437 values. */
    desc.max_values = 32768u;
    r = lnv_json_parse(ui->alloc, json, len, &desc, &doc, &error);
    if (r != LNV_OK) {
        return lnv_ui_fail_(ui, r, "lnv_ui_keymap_load_json: line %u, column %u: %s", (unsigned)error.line,
                            (unsigned)error.column, error.message);
    }
    root = lnv_json_root(doc);

    lnv_vec_init(&next_overrides, ui->alloc, sizeof(LnvKmOverride_), LNV_ALIGNOF(LnvKmOverride_));

    if (lnv_json_type(root) != LNV_JSON_OBJECT) {
        r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: invalid root object");
        goto fail;
    }
    for (m = 0u; m < lnv_json_count(root); ++m) {
        const LnvStr key = lnv_json_key_at(root, m);
        if (!lnv_str_eq(key, LNV_STR("version")) && !lnv_str_eq(key, LNV_STR("bindings"))) {
            r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: unknown root key");
            goto fail;
        }
    }
    bind_v = lnv_json_find(root, "bindings");
    ver_v = lnv_json_find(root, "version");
    if (lnv_json_type(ver_v) != LNV_JSON_INTEGER || lnv_json_get_i64(ver_v, &ver) != LNV_OK || ver != 1 ||
        lnv_json_type(bind_v) != LNV_JSON_ARRAY) {
        r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: unsupported version or missing bindings");
        goto fail;
    }
    if (lnv_json_count(bind_v) > LNV_KEYMAP_MAX_BINDINGS) {
        r = lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_keymap_load_json: too many bindings");
        goto fail;
    }

    for (i = 0u; i < lnv_json_count(bind_v); ++i) {
        const LnvJsonValue *entry = lnv_json_at(bind_v, i);
        const LnvJsonValue *keys_v;
        const char *cmd_s = NULL;
        size_t cmd_len;
        LnvKmOverride_ ov;
        size_t k;

        if (lnv_json_type(entry) != LNV_JSON_OBJECT) {
            r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: invalid binding entry");
            goto fail;
        }
        for (m = 0u; m < lnv_json_count(entry); ++m) {
            const LnvStr key = lnv_json_key_at(entry, m);
            if (!lnv_str_eq(key, LNV_STR("command")) && !lnv_str_eq(key, LNV_STR("keys"))) {
                r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: unknown binding key");
                goto fail;
            }
        }
        keys_v = lnv_json_find(entry, "keys");
        if (lnv_json_get_cstr(lnv_json_find(entry, "command"), &cmd_s) != LNV_OK ||
            !lnv_uiev_clean_str_ok_(cmd_s, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
            r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: invalid command name");
            goto fail;
        }
        cmd_len = strlen(cmd_s);
        if (lnv_json_type(keys_v) != LNV_JSON_ARRAY) {
            r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: keys must be array");
            goto fail;
        }
        if (lnv_json_count(keys_v) > LNV_KEYMAP_MAX_CHORDS_PER_COMMAND) {
            r = lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_keymap_load_json: too many keys for command");
            goto fail;
        }
        for (k = 0u; k < next_overrides.count; ++k) {
            const LnvKmOverride_ *prev = LNV_VEC_AT(&next_overrides, LnvKmOverride_, k);
            if (prev->name_len == cmd_len && memcmp(prev->command_name, cmd_s, cmd_len) == 0) {
                r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: duplicate command entry");
                goto fail;
            }
        }
        memset(&ov, 0, sizeof(ov));
        for (j = 0u; j < lnv_json_count(keys_v); ++j) {
            const char *ks = NULL;
            if (lnv_json_get_cstr(lnv_json_at(keys_v, j), &ks) != LNV_OK || ks[0] == '\0' ||
                !km_parse_chord_str_(ks, strlen(ks), &ov.chords[j])) {
                r = lnv_ui_fail_(ui, LNV_ERR_INVALID_DATA, "lnv_ui_keymap_load_json: malformed key string");
                goto fail;
            }
        }
        ov.command_name = lnv_uival_strdup_(ui->alloc, cmd_s, cmd_len);
        if (ov.command_name == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        ov.name_len = cmd_len;
        ov.chord_count = lnv_json_count(keys_v);
        r = lnv_vec_push(&next_overrides, &ov);
        if (r != LNV_OK) {
            lnv_uival_strfree_(ui->alloc, ov.command_name);
            goto fail;
        }
    }

    st = (LnvUiKeymapState_ *)ui->keymap_state;
    {
        LnvVec old_ovs = st->overrides;
        st->overrides = next_overrides;
        st->index_dirty = true;
        st->keymap_gen++;
        lnv_json_doc_destroy(doc);
        km_notify_changed_overrides_(ui, &old_ovs, &st->overrides);
        km_free_overrides_(ui, &old_ovs);
        lnv_vec_destroy(&old_ovs);
    }
    return LNV_OK;

fail:
    km_free_overrides_(ui, &next_overrides);
    lnv_vec_destroy(&next_overrides);
    lnv_json_doc_destroy(doc);
    return r;
}
