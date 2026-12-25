/*
 * Lunivect UI - Fixed-seed randomized event-dispatch invariant tests (Round 079).
 * SPDX-License-Identifier: MIT
 *
 * Exercises random sequences of pointer (multi-touch / capture / wheel / cancel), keyboard,
 * text/IME, window focus, popup/menu open/close, and re-entrant node creation/destruction/focus
 * moves inside event callbacks. Asserts internal lifetime & state invariants after every frame
 * and zero leaks on destroy via LnvTrackingAllocator.
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"
#include "ui_internal.h"

#include <string.h>

typedef struct InvRng_ {
    uint64_t s;
} InvRng_;

static uint64_t inv_next_(InvRng_ *r)
{
    uint64_t x = r->s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    r->s = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static uint32_t inv_u32_(InvRng_ *r, uint32_t mod)
{
    return (mod == 0u) ? 0u : (uint32_t)(inv_next_(r) % (uint64_t)mod);
}

typedef struct InvEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
    InvRng_ rng;
    LnvNode nodes[48];
    uint32_t node_count;
    LnvNode popup_nodes[8];
    uint32_t popup_count;
    uint32_t cb_depth;
    uint32_t max_cb_depth;
    uint32_t cb_calls;
    uint32_t cb_budget;
    bool in_reentrant_burst;
    bool pickers;   /* also ColorPicker, ColorWell and FontPicker */
} InvEnv_;

static bool inv_is_live_(const LnvUi *ui, LnvNode h)
{
    return h.id != 0u && lnv_ui_get_node_(ui, h) != NULL;
}

static void inv_prune_dead_(InvEnv_ *e)
{
    uint32_t w = 0u, i;
    for (i = 0u; i < e->node_count; ++i) {
        if (inv_is_live_(e->ui, e->nodes[i])) {
            e->nodes[w++] = e->nodes[i];
        }
    }
    e->node_count = w;
    w = 0u;
    for (i = 0u; i < e->popup_count; ++i) {
        if (inv_is_live_(e->ui, e->popup_nodes[i])) {
            e->popup_nodes[w++] = e->popup_nodes[i];
        }
    }
    e->popup_count = w;
}

static LnvNode inv_pick_live_(InvEnv_ *e)
{
    LnvNode zero = {0u};
    inv_prune_dead_(e);
    if (e->node_count == 0u) return zero;
    return e->nodes[inv_u32_(&e->rng, e->node_count)];
}

static void inv_check_invariants_(LnvUi *ui)
{
    uint32_t i;
    LNV_CHECK_EQ_U64(ui->callback_depth, 0u);
    LNV_CHECK_EQ_U64(ui->in_layout_depth, 0u);
    LNV_CHECK_EQ_U64(ui->deferred_destroys.count, 0u);

    if (ui->focused_node.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->focused_node));
    }
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, ui->focused_node.id);

    if (ui->hovered_node.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->hovered_node));
    }
    if (ui->tooltip_target.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->tooltip_target));
    }
    if (ui->popup_dismiss_anchor.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->popup_dismiss_anchor));
    }
    /* Single-exit invariant (KI-1118): outside POINTER_DOWN, popup_dismiss_anchor must be cleared. */
    LNV_CHECK_EQ_U64(ui->popup_dismiss_anchor.id, 0u);
    if (ui->main_last_focused.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->main_last_focused));
    }
    if (ui->ime_scroll_node.id != 0u) {
        LNV_CHECK(inv_is_live_(ui, ui->ime_scroll_node));
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active) {
            if (ui->viewports[i].ime_node.id != 0u) {
                LNV_CHECK(inv_is_live_(ui, ui->viewports[i].ime_node));
            }
            if (ui->viewports[i].last_focused.id != 0u) {
                LNV_CHECK(inv_is_live_(ui, ui->viewports[i].last_focused));
            }
        }
    }
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (ui->pointers[i].active) {
            if (ui->pointers[i].capture_node.id != 0u) {
                LNV_CHECK(inv_is_live_(ui, ui->pointers[i].capture_node));
            }
            if (ui->pointers[i].pressed_node.id != 0u) {
                LNV_CHECK(inv_is_live_(ui, ui->pointers[i].pressed_node));
            }
        } else {
            LNV_CHECK_EQ_U64(ui->pointers[i].capture_node.id, 0u);
            LNV_CHECK_EQ_U64(ui->pointers[i].pressed_node.id, 0u);
        }
    }
    for (i = 0u; i < (uint32_t)ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        LNV_CHECK(inv_is_live_(ui, pe->content));
        if (pe->anchor.id != 0u) {
            LNV_CHECK(inv_is_live_(ui, pe->anchor));
        }
    }
}

static void inv_reentrant_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    InvEnv_ *e = (InvEnv_ *)user;
    uint32_t act;
    if (e == NULL || ev == NULL) return;
    e->cb_calls++;
    if (e->cb_calls > e->cb_budget || e->cb_depth >= 4u) return;
    e->cb_depth++;
    if (e->cb_depth > e->max_cb_depth) e->max_cb_depth = e->cb_depth;

    act = inv_u32_(&e->rng, 10u);
    if (act == 0u) {
        /* Move focus to another random live node (or clear focus). */
        LnvNode t = (inv_u32_(&e->rng, 4u) == 0u) ? (LnvNode){0u} : inv_pick_live_(e);
        (void)lnv_node_focus(ui, t, LNV_FOCUS_PROGRAM);
    } else if (act == 1u) {
        /* Destroy current target, its parent, or random node re-entrantly. */
        uint32_t mode = inv_u32_(&e->rng, 3u);
        LnvNode vic = (mode == 0u) ? ev->target : inv_pick_live_(e);
        if (mode == 2u && vic.id != 0u) {
            const LnvUiNode_ *vn = lnv_ui_get_node_(ui, vic);
            if (vn != NULL && vn->parent.id != 0u) vic = vn->parent;
        }
        if (vic.id != 0u && vic.id != lnv_ui_root(ui).id && inv_is_live_(ui, vic)) {
            lnv_node_destroy(ui, vic);
        }
    } else if (act == 2u) {
        /* Open a popup anchored to a live node. */
        if (e->popup_count < 6u) {
            LnvNode p = {0u};
            LnvNode anchor = inv_pick_live_(e);
            if (lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK) {
                LnvPopupDesc pd = lnv_popup_desc_default();
                (void)lnv_node_set_float(ui, p, LNV_PROP_WIDTH, 120.0f);
                (void)lnv_node_set_float(ui, p, LNV_PROP_HEIGHT, 90.0f);
                pd.content = p;
                pd.anchor = anchor;
                pd.flags = (inv_u32_(&e->rng, 2u) != 0u ? LNV_POPUP_LIGHT_DISMISS : 0u) |
                           (inv_u32_(&e->rng, 4u) == 0u ? LNV_POPUP_MODAL : 0u);
                if (lnv_ui_open_popup(ui, &pd) == LNV_OK) {
                    e->popup_nodes[e->popup_count++] = p;
                } else {
                    lnv_node_destroy(ui, p);
                }
            }
        }
    } else if (act == 3u) {
        /* Close and optionally destroy a random tracked popup. */
        inv_prune_dead_(e);
        if (e->popup_count > 0u) {
            uint32_t pi = inv_u32_(&e->rng, e->popup_count);
            LnvNode p = e->popup_nodes[pi];
            lnv_ui_close_popup(ui, p);
            if (inv_u32_(&e->rng, 2u) == 0u && inv_is_live_(ui, p)) {
                lnv_node_destroy(ui, p);
            }
        }
    } else if (act == 4u) {
        /* Capture or release a random pointer. */
        uint64_t pid = (uint64_t)(1u + inv_u32_(&e->rng, 4u));
        if (inv_u32_(&e->rng, 2u) == 0u) {
            LnvNode t = inv_pick_live_(e);
            if (t.id != 0u) (void)lnv_node_capture_pointer(ui, t, pid);
        } else {
            lnv_ui_release_pointer(ui, pid);
        }
    } else if (act == 5u) {
        ev->handled = true;
    } else if (act == 6u) {
        (void)lnv_ui_move_focus(ui, (inv_u32_(&e->rng, 2u) == 0u) ? LNV_FOCUS_NEXT : LNV_FOCUS_PREV);
    }

    e->cb_depth--;
}

static LnvNode inv_spawn_widget_(InvEnv_ *e, LnvNode parent, bool attach_cbs)
{
    static const uint32_t k_classes[] = {
        LNV_WIDGET_PANEL,
        LNV_WIDGET_BUTTON,
        LNV_WIDGET_TEXT_FIELD,
        LNV_WIDGET_CHECK_BOX,
        LNV_WIDGET_ROW,
        LNV_WIDGET_COLUMN,
        LNV_WIDGET_COMBO_BOX,
        LNV_WIDGET_TEXT_AREA,
        LNV_WIDGET_COLOR_PICKER, /* from here on only with `pickers`: the other seeds stay what they were */
        LNV_WIDGET_COLOR_WELL,
        LNV_WIDGET_FONT_PICKER,
    };
    static const LnvUiEventType k_ev_types[] = {
        LNV_UI_EVENT_POINTER_DOWN,
        LNV_UI_EVENT_POINTER_UP,
        LNV_UI_EVENT_POINTER_MOVE,
        LNV_UI_EVENT_POINTER_CANCEL,
        LNV_UI_EVENT_KEY_DOWN,
        LNV_UI_EVENT_KEY_UP,
        LNV_UI_EVENT_FOCUS_GAINED,
        LNV_UI_EVENT_FOCUS_LOST,
        LNV_UI_EVENT_TEXT_INPUT,
    };
    LnvNode n = {0u};
    uint32_t cls = k_classes[inv_u32_(&e->rng, (uint32_t)(sizeof(k_classes) / sizeof(k_classes[0])) - (e->pickers ? 0u : 3u))];
    if (lnv_node_create(e->ui, cls, &n) != LNV_OK) return n;
    (void)lnv_node_set_float(e->ui, n, LNV_PROP_WIDTH, 40.0f + (float)inv_u32_(&e->rng, 180u));
    (void)lnv_node_set_float(e->ui, n, LNV_PROP_HEIGHT, 24.0f + (float)inv_u32_(&e->rng, 80u));
    (void)lnv_node_set_bool(e->ui, n, LNV_PROP_FOCUSABLE, true);
    if (lnv_node_append(e->ui, parent, n) != LNV_OK) {
        lnv_node_destroy(e->ui, n);
        n.id = 0u;
        return n;
    }
    if (attach_cbs) {
        uint32_t k;
        for (k = 0u; k < (uint32_t)(sizeof(k_ev_types) / sizeof(k_ev_types[0])); ++k) {
            if (inv_u32_(&e->rng, 3u) == 0u) {
                LnvSubscription sub = {0u};
                uint32_t rt = (k_ev_types[k] == LNV_UI_EVENT_FOCUS_GAINED ||
                               k_ev_types[k] == LNV_UI_EVENT_FOCUS_LOST)
                                  ? LNV_ROUTING_DIRECT
                                  : LNV_ROUTING_BUBBLE;
                (void)lnv_node_on(e->ui, n, k_ev_types[k], rt, inv_reentrant_cb_, e, &sub);
            }
        }
    }
    if (e->node_count < 48u) {
        e->nodes[e->node_count++] = n;
    }
    return n;
}

static bool inv_env_init_(InvEnv_ *e, uint64_t seed)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    memset(e, 0, sizeof(*e));
    e->rng.s = seed;
    e->cb_budget = 64u;
    if (lnv_tracking_allocator_init(&e->tr, NULL) != LNV_OK) return false;
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) return false;
    ud = lnv_ui_desc_default();
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_ui_register_widget_color_well(e->ui));   /* with ColorPicker */
    LNV_CHECK_OK(lnv_ui_register_widget_font_picker(e->ui));
    return true;
}

static void inv_env_destroy_(InvEnv_ *e)
{
    LnvAllocStats st;
    if (e->ui != NULL) lnv_ui_destroy(e->ui);
    if (e->ctx != NULL) lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void inv_pump_(InvEnv_ *e, int64_t ts_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = ts_ns;
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    e->cb_calls = 0u;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
    inv_check_invariants_(e->ui);
}

static void test_ui_event_dispatch_fuzz(void)
{
    static const uint64_t k_seeds[9] = {
        0xC0FFEE5EED123456ULL, /* original failing seed (KI-1118) */
        0x1122334455667788ULL,
        0xA5A5A5A55A5A5A5AULL,
        0x0123456789ABCDEFULL,
        0xFEDCBA9876543210ULL,
        0x3141592653589793ULL,
        0x2718281828459045ULL,
        0xCAFEBABE8BADF00DULL,
        0x0F1E2D3C4B5A6978ULL,
    };
    uint32_t trial;
    for (trial = 0u; trial < 18u; ++trial) {
        InvEnv_ env;
        LnvNode col = {0u};
        int64_t ts = 1000 * LNV_NS_PER_MS;
        uint32_t step, i;

        LNV_CHECK(inv_env_init_(&env, k_seeds[trial % 9u]));
        env.pickers = trial >= 9u;
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), col));
        for (i = 0u; i < 16u; ++i) {
            (void)inv_spawn_widget_(&env, col, true);
        }
        inv_pump_(&env, ts);

        for (step = 0u; step < 1000u; ++step) {
            uint32_t op = inv_u32_(&env.rng, 13u);
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ts += (int64_t)(1u + inv_u32_(&env.rng, 16u)) * LNV_NS_PER_MS;
            ev.timestamp_ns = ts;

            switch (op) {
            case 0u:
            case 1u:
            case 2u:
            case 3u: {
                static const LnvEventType k_pt[] = {
                    LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_MOVE,
                    LNV_EVENT_POINTER_UP, LNV_EVENT_POINTER_CANCEL
                };
                ev.type = k_pt[op];
                ev.u.pointer.pointer_id = (uint64_t)(1u + inv_u32_(&env.rng, 4u));
                ev.u.pointer.x = (float)inv_u32_(&env.rng, 820u) - 10.0f;
                ev.u.pointer.y = (float)inv_u32_(&env.rng, 620u) - 10.0f;
                ev.u.pointer.button = (uint8_t)inv_u32_(&env.rng, 3u);
                (void)lnv_ui_push_event(env.ui, &ev);
                break;
            }
            case 4u: {
                ev.type = LNV_EVENT_POINTER_WHEEL;
                ev.u.pointer.x = (float)inv_u32_(&env.rng, 800u);
                ev.u.pointer.y = (float)inv_u32_(&env.rng, 600u);
                ev.u.pointer.wheel_y = (float)((int32_t)inv_u32_(&env.rng, 7u) - 3);
                (void)lnv_ui_push_event(env.ui, &ev);
                break;
            }
            case 5u:
            case 6u: {
                static const LnvKey k_keys[] = {
                    LNV_KEY_TAB, LNV_KEY_ESCAPE, LNV_KEY_RETURN, LNV_KEY_SPACE,
                    LNV_KEY_BACKSPACE, LNV_KEY_LEFT, LNV_KEY_RIGHT, LNV_KEY_UP, LNV_KEY_DOWN,
                    (LnvKey)'a', (LnvKey)'k', (LnvKey)'c', (LnvKey)'x'
                };
                ev.type = (op == 5u) ? LNV_EVENT_KEY_DOWN : LNV_EVENT_KEY_UP;
                ev.u.key.key = k_keys[inv_u32_(&env.rng, (uint32_t)(sizeof(k_keys) / sizeof(k_keys[0])))];
                ev.u.key.mods = (LnvKeyMods)(inv_u32_(&env.rng, 4u) == 0u ? LNV_MOD_CTRL :
                                             (inv_u32_(&env.rng, 3u) == 0u ? LNV_MOD_SHIFT : 0u));
                ev.u.key.repeat = (op == 5u && inv_u32_(&env.rng, 4u) == 0u);
                (void)lnv_ui_push_event(env.ui, &ev);
                break;
            }
            case 7u: {
                ev.type = (inv_u32_(&env.rng, 2u) == 0u) ? LNV_EVENT_TEXT_INPUT : LNV_EVENT_TEXT_EDITING;
                if (ev.type == LNV_EVENT_TEXT_INPUT) {
                    ev.u.text.text = (inv_u32_(&env.rng, 2u) == 0u) ? "a" : "Z";
                } else {
                    ev.u.editing.text = (inv_u32_(&env.rng, 2u) == 0u) ? "ni" : "";
                }
                (void)lnv_ui_push_event(env.ui, &ev);
                break;
            }
            case 8u: {
                ev.type = (inv_u32_(&env.rng, 2u) == 0u) ? LNV_EVENT_WINDOW_FOCUS_LOST : LNV_EVENT_WINDOW_FOCUS_GAINED;
                (void)lnv_ui_push_event(env.ui, &ev);
                break;
            }
            case 9u: {
                if (inv_u32_(&env.rng, 2u) == 0u) {
                    LnvNode t = inv_pick_live_(&env);
                    (void)lnv_node_focus(env.ui, t, LNV_FOCUS_PROGRAM);
                } else {
                    (void)lnv_ui_move_focus(env.ui, (inv_u32_(&env.rng, 2u) == 0u) ? LNV_FOCUS_NEXT : LNV_FOCUS_PREV);
                }
                break;
            }
            case 10u: {
                if (env.popup_count < 6u && inv_u32_(&env.rng, 2u) == 0u) {
                    LnvNode p = {0u};
                    LnvNode anchor = inv_pick_live_(&env);
                    if (lnv_node_create(env.ui, LNV_WIDGET_PANEL, &p) == LNV_OK) {
                        LnvPopupDesc pd = lnv_popup_desc_default();
                        (void)lnv_node_set_float(env.ui, p, LNV_PROP_WIDTH, 100.0f);
                        (void)lnv_node_set_float(env.ui, p, LNV_PROP_HEIGHT, 60.0f);
                        pd.content = p;
                        pd.anchor = anchor;
                        pd.flags = (inv_u32_(&env.rng, 2u) != 0u ? LNV_POPUP_LIGHT_DISMISS : 0u) |
                                   (inv_u32_(&env.rng, 3u) == 0u ? LNV_POPUP_MODAL : 0u);
                        if (lnv_ui_open_popup(env.ui, &pd) == LNV_OK) {
                            env.popup_nodes[env.popup_count++] = p;
                        } else {
                            lnv_node_destroy(env.ui, p);
                        }
                    }
                } else {
                    inv_prune_dead_(&env);
                    if (env.popup_count > 0u) {
                        LnvNode p = env.popup_nodes[inv_u32_(&env.rng, env.popup_count)];
                        lnv_ui_close_popup(env.ui, p);
                        if (inv_is_live_(env.ui, p)) lnv_node_destroy(env.ui, p);
                    }
                }
                break;
            }
            case 11u: {
                inv_prune_dead_(&env);
                if (env.node_count < 12u) {
                    LnvNode parent = inv_is_live_(env.ui, col) ? col : lnv_ui_root(env.ui);
                    (void)inv_spawn_widget_(&env, parent, true);
                } else {
                    LnvNode vic = inv_pick_live_(&env);
                    if (vic.id != 0u && vic.id != lnv_ui_root(env.ui).id && vic.id != col.id) {
                        lnv_node_destroy(env.ui, vic);
                    }
                }
                break;
            }
            case 12u: {
                static const float k_ime_heights[4] = {0.0f, 180.0f, 280.0f, 360.0f};
                LnvUiSafeInsets ins = lnv_ui_safe_insets_default();
                float h = k_ime_heights[inv_u32_(&env.rng, 4u)];
                ins.ime.bottom = h;
                ins.ime_visible = (h > 0.0f);
                LNV_CHECK_OK(lnv_ui_set_safe_insets(env.ui, &ins));
                break;
            }
            }

            if (step % 2u == 0u || op == 10u || op == 11u || op == 12u) {
                inv_pump_(&env, ts);
            }
        }

        /* Release all pointers (with re-entrant random captures paused) and confirm clean steady state. */
        env.cb_budget = 0u;
        for (i = 1u; i <= 4u; ++i) {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_CANCEL;
            ev.timestamp_ns = ts + (int64_t)i * LNV_NS_PER_MS;
            ev.u.pointer.pointer_id = (uint64_t)i;
            (void)lnv_ui_push_event(env.ui, &ev);
        }
        inv_pump_(&env, ts + 20 * LNV_NS_PER_MS);
        for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
            LNV_CHECK(!env.ui->pointers[i].active);
            LNV_CHECK_EQ_U64(env.ui->pointers[i].capture_node.id, 0u);
        }

        inv_env_destroy_(&env);
    }
}

static void test_ui_event_dispatch_nested_popups(void)
{
    InvEnv_ env;
    LnvNode row = {0u};
    int64_t ts = 5000 * LNV_NS_PER_MS;
    uint32_t step, i;

    LNV_CHECK(inv_env_init_(&env, 0xDEADBEEF12345678ULL));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_ROW, &row));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), row));
    for (i = 0u; i < 6u; ++i) {
        (void)inv_spawn_widget_(&env, row, true);
    }
    inv_pump_(&env, ts);

    for (step = 0u; step < 300u; ++step) {
        LnvEvent ev;
        uint32_t op = inv_u32_(&env.rng, 5u);
        memset(&ev, 0, sizeof(ev));
        ts += 4 * LNV_NS_PER_MS;
        ev.timestamp_ns = ts;
        if (op == 0u) {
            LnvNode menu = {0u}, mi = {0u};
            if (lnv_node_create(env.ui, LNV_WIDGET_MENU, &menu) == LNV_OK &&
                lnv_node_create(env.ui, LNV_WIDGET_MENU_ITEM, &mi) == LNV_OK) {
                (void)lnv_node_set_string(env.ui, mi, LNV_PROP_TEXT, "Item");
                (void)lnv_node_append(env.ui, menu, mi);
                if (lnv_menu_open(env.ui, menu, inv_pick_live_(&env), 0u, lnv_vec2(0.0f, 0.0f)) == LNV_OK) {
                    if (env.popup_count < 8u) env.popup_nodes[env.popup_count++] = menu;
                    else lnv_node_destroy(env.ui, menu);
                } else {
                    lnv_node_destroy(env.ui, menu);
                }
            } else {
                if (menu.id != 0u) lnv_node_destroy(env.ui, menu);
                if (mi.id != 0u) lnv_node_destroy(env.ui, mi);
            }
        } else if (op == 1u) {
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.u.key.key = (inv_u32_(&env.rng, 2u) == 0u) ? LNV_KEY_ESCAPE : LNV_KEY_DOWN;
            (void)lnv_ui_push_event(env.ui, &ev);
        } else if (op == 2u) {
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.x = (float)inv_u32_(&env.rng, 400u);
            ev.u.pointer.y = (float)inv_u32_(&env.rng, 400u);
            (void)lnv_ui_push_event(env.ui, &ev);
        } else if (op == 3u) {
            ev.type = LNV_EVENT_POINTER_UP;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.x = (float)inv_u32_(&env.rng, 400u);
            ev.u.pointer.y = (float)inv_u32_(&env.rng, 400u);
            (void)lnv_ui_push_event(env.ui, &ev);
        } else {
            inv_prune_dead_(&env);
            if (env.popup_count > 0u) {
                LnvNode m = env.popup_nodes[inv_u32_(&env.rng, env.popup_count)];
                lnv_menu_close(env.ui, m);
                if (inv_is_live_(env.ui, m)) lnv_node_destroy(env.ui, m);
            } else if (env.node_count < 6u) {
                (void)inv_spawn_widget_(&env, row, true);
            }
        }
        inv_pump_(&env, ts);
    }

    inv_env_destroy_(&env);
}

LNV_TEST_SUITE(ui_event_invariants) = {
    {"ui.invariants.event_dispatch_fuzz", test_ui_event_dispatch_fuzz},
    {"ui.invariants.event_dispatch_nested_popups", test_ui_event_dispatch_nested_popups},
};
LNV_TEST_SUITE_COUNT(ui_event_invariants);
