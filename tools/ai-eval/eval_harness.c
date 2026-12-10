/*
 * Lunivect AI Evaluation Headless Verifier (`lnv_ai_eval_harness`, T3-AI-02).
 * Loads `.lnvl` / `.lnvlb`, binds model data & handlers, runs layout & UI updates,
 * performs layout bounds lint (zero-size & viewport overflow), checks state assertions,
 * optionally tests hot reload and offline Audio/Media paths, and verifies zero leaks.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/layout.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#if defined(LNV_HAS_AUDIO)
#  include "lunivect/audio.h"
#endif
#if defined(LNV_HAS_MEDIA)
#  include "lunivect/media.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EVAL_MAX_ITEMS 64u

typedef struct EvalKv_ {
    const char *a;
    const char *b;
} EvalKv_;

static uint8_t *read_entire_file_(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    uint8_t *buf;
    *out_len = 0u;
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (buf == NULL) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[sz] = 0u;
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void noop_handler_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
}

static LnvWidgetClassId widget_id_from_name_(const char *name)
{
    static const struct { const char *n; LnvWidgetClassId id; } K_MAP[] = {
        { "Window", LNV_WIDGET_WINDOW }, { "Panel", LNV_WIDGET_PANEL },
        { "Row", LNV_WIDGET_ROW }, { "Column", LNV_WIDGET_COLUMN },
        { "Stack", LNV_WIDGET_STACK }, { "Grid", LNV_WIDGET_GRID },
        { "Dock", LNV_WIDGET_DOCK }, { "Absolute", LNV_WIDGET_ABSOLUTE },
        { "ScrollView", LNV_WIDGET_SCROLL_VIEW }, { "Text", LNV_WIDGET_TEXT },
        { "Icon", LNV_WIDGET_ICON }, { "Image", LNV_WIDGET_IMAGE },
        { "Button", LNV_WIDGET_BUTTON }, { "CheckBox", LNV_WIDGET_CHECK_BOX },
        { "RadioButton", LNV_WIDGET_RADIO_BUTTON }, { "Switch", LNV_WIDGET_SWITCH },
        { "Slider", LNV_WIDGET_SLIDER }, { "ProgressBar", LNV_WIDGET_PROGRESS_BAR },
        { "TextField", LNV_WIDGET_TEXT_FIELD }, { "Canvas", LNV_WIDGET_CANVAS },
        { "Tooltip", LNV_WIDGET_TOOLTIP }, { "ListView", LNV_WIDGET_LIST_VIEW },
        { "SplitView", LNV_WIDGET_SPLIT_VIEW }, { "Menu", LNV_WIDGET_MENU },
        { "MenuItem", LNV_WIDGET_MENU_ITEM }, { "MenuSeparator", LNV_WIDGET_MENU_SEPARATOR },
        { "Dialog", LNV_WIDGET_DIALOG }, { "TabView", LNV_WIDGET_TAB_VIEW },
    };
    size_t i;
    for (i = 0u; i < sizeof(K_MAP) / sizeof(K_MAP[0]); ++i) {
        if (strcmp(K_MAP[i].n, name) == 0) return K_MAP[i].id;
    }
    return 0u;
}

static LnvPropId prop_id_from_name_(const char *name)
{
    static const struct { const char *n; LnvPropId id; } K_MAP[] = {
        { "text", LNV_PROP_TEXT }, { "checked", LNV_PROP_CHECKED },
        { "value", LNV_PROP_VALUE }, { "min", LNV_PROP_MIN }, { "max", LNV_PROP_MAX },
        { "selectedIndex", LNV_PROP_SELECTED_INDEX }, { "password", LNV_PROP_PASSWORD },
        { "modal", LNV_PROP_MODAL }, { "enabled", LNV_PROP_ENABLED },
        { "title", LNV_PROP_TITLE }, { "placeholder", LNV_PROP_PLACEHOLDER },
        { "maxLines", LNV_PROP_MAX_LINES },
    };
    size_t i;
    for (i = 0u; i < sizeof(K_MAP) / sizeof(K_MAP[0]); ++i) {
        if (strcmp(K_MAP[i].n, name) == 0) return K_MAP[i].id;
    }
    return 0u;
}

static bool apply_store_kv_(LnvStore *store, const char *spec)
{
    const char *eq = strchr(spec, '=');
    const char *colon;
    char key[256];
    size_t klen;
    LnvValue v;

    if (eq == NULL) return false;
    klen = (size_t)(eq - spec);
    if (klen == 0u || klen >= sizeof(key)) return false;
    memcpy(key, spec, klen);
    key[klen] = '\0';
    colon = strchr(eq + 1, ':');
    if (colon == NULL) return false;

    memset(&v, 0, sizeof(v));
    if ((size_t)(colon - (eq + 1)) == 3u && memcmp(eq + 1, "str", 3) == 0) {
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = colon + 1;
        v.u.str.len = strlen(colon + 1);
    } else if ((size_t)(colon - (eq + 1)) == 3u && memcmp(eq + 1, "int", 3) == 0) {
        v.type = LNV_VALUE_INT32;
        v.u.i = (int32_t)strtol(colon + 1, NULL, 10);
    } else if ((size_t)(colon - (eq + 1)) == 3u && memcmp(eq + 1, "dbl", 3) == 0) {
        v.type = LNV_VALUE_FLOAT;
        v.u.f = (float)strtod(colon + 1, NULL);
    } else if ((size_t)(colon - (eq + 1)) == 4u && memcmp(eq + 1, "bool", 4) == 0) {
        v.type = LNV_VALUE_BOOL;
        v.u.b = (strcmp(colon + 1, "1") == 0 || strcmp(colon + 1, "true") == 0);
    } else {
        return false;
    }
    return lnv_store_set(store, key, &v) == LNV_OK;
}

typedef struct LintCtx_ {
    float vw;
    float vh;
    bool  allow_zero_root_popup;
    int   zero_size_count;
    int   overflow_count;
} LintCtx_;

static void lint_walk_(const LnvUi *ui, LnvNode node, bool in_scroll, bool in_tabview_hidden, LintCtx_ *lc)
{
    LnvWidgetClassId wcls = lnv_node_widget(ui, node);
    LnvValue vis;
    LnvRect b;
    bool next_scroll = in_scroll || (wcls == LNV_WIDGET_SCROLL_VIEW) || (wcls == LNV_WIDGET_LIST_VIEW);
    LnvNode ch;
    uint32_t tab_sel = 0u, ci = 0u;

    memset(&vis, 0, sizeof(vis));
    if (lnv_node_get(ui, node, LNV_PROP_VISIBILITY, &vis) == LNV_OK
        && vis.type == LNV_VALUE_ENUM && vis.u.bits != 0u) {
        return; /* hidden or collapsed */
    }
    if (in_tabview_hidden) return;

    b = lnv_node_bounds(ui, node);
    if (wcls != LNV_WIDGET_ROOT && wcls != LNV_WIDGET_MENU_SEPARATOR) {
        bool is_popup_root = (wcls == LNV_WIDGET_MENU || wcls == LNV_WIDGET_DIALOG);
        if (!(is_popup_root && lc->allow_zero_root_popup)) {
            if (b.w <= 0.0f || b.h <= 0.0f) {
                const char *nm = lnv_node_name(ui, node);
                fprintf(stderr, "LINT_ZERO_SIZE: node='%s' widget=%u bounds=(%.1f,%.1f,%.1f,%.1f)\n",
                        nm ? nm : "<anon>", (unsigned)wcls, b.x, b.y, b.w, b.h);
                lc->zero_size_count++;
            }
            if (!in_scroll && (b.x < -1.0f || b.y < -1.0f || b.x + b.w > lc->vw + 1.0f || b.y + b.h > lc->vh + 1.0f)) {
                const char *nm = lnv_node_name(ui, node);
                fprintf(stderr, "LINT_OVERFLOW: node='%s' widget=%u bounds=(%.1f,%.1f,%.1f,%.1f) viewport=(%.0f,%.0f)\n",
                        nm ? nm : "<anon>", (unsigned)wcls, b.x, b.y, b.w, b.h, lc->vw, lc->vh);
                lc->overflow_count++;
            }
        }
        if (is_popup_root && b.w <= 0.0f && b.h <= 0.0f && lc->allow_zero_root_popup) {
            return; /* un-opened popup container: skip children bounds */
        }
    }

    if (wcls == LNV_WIDGET_TAB_VIEW) {
        LnvValue sv;
        memset(&sv, 0, sizeof(sv));
        if (lnv_node_get(ui, node, LNV_PROP_SELECTED_INDEX, &sv) == LNV_OK && sv.type == LNV_VALUE_INT32 && sv.u.i >= 0) {
            tab_sel = (uint32_t)sv.u.i;
        }
    }

    for (ch = lnv_node_first_child(ui, node); !lnv_node_is_null(ch); ch = lnv_node_next_sibling(ui, ch), ++ci) {
        bool child_hidden_tab = (wcls == LNV_WIDGET_TAB_VIEW && ci != tab_sel);
        lint_walk_(ui, ch, next_scroll, child_hidden_tab, lc);
    }
}

#if defined(LNV_HAS_AUDIO)
static bool run_audio_check_(LnvContext *ctx, const char *mode)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream st = {0u};
    LnvAudioDsp eq = {0u}, lim = {0u};
    LnvAudioTap fft = {0u};
    LnvAudioChainInfo info;
    float pcm_f32[512 * 2];
    int16_t pcm_s16[512 * 2];
    float out_f32[512 * 2];
    int16_t out_s16[512 * 2];
    float bins[1025];
    uint32_t written = 0u, got_bins = 0u, i;
    bool ok = false;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    if (lnv_audio_engine_create(ctx, &ed, &eng) != LNV_OK) goto cleanup;

    if (strcmp(mode, "bitperfect") == 0) {
        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.spec.format = LNV_AUDIO_FMT_S16;
    } else {
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.spec.format = LNV_AUDIO_FMT_F32;
    }
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    if (lnv_audio_output_open(eng, &od, &out) != LNV_OK) goto cleanup;

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    if (lnv_audio_stream_create(out, &sd, &st) != LNV_OK) goto cleanup;
    if (lnv_audio_stream_play(out, st) != LNV_OK) goto cleanup;

    if (strcmp(mode, "dsp") == 0 || strcmp(mode, "fft") == 0) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_EQ;
        dd.stream = st;
        dd.eq_band_count = 10u;
        if (lnv_audio_dsp_create(out, &dd, &eq) != LNV_OK) goto cleanup;
        dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_LIMITER;
        dd.bus = lnv_audio_output_master_bus(out);
        if (lnv_audio_dsp_create(out, &dd, &lim) != LNV_OK) goto cleanup;
    }
    if (strcmp(mode, "fft") == 0 || strcmp(mode, "media_wav") == 0) {
        LnvAudioTapDesc td = lnv_audio_tap_desc_default();
        td.bus = lnv_audio_output_master_bus(out);
        td.fft_size = 2048u;
        if (lnv_audio_tap_create(out, &td, &fft) != LNV_OK) goto cleanup;
    }

    for (i = 0u; i < 512u; ++i) {
        float s = 0.5f * sinf(2.0f * 3.14159265f * 440.0f * (float)i / 48000.0f);
        pcm_f32[i * 2u] = s;
        pcm_f32[i * 2u + 1u] = s;
        pcm_s16[i * 2u] = (int16_t)(s * 16000.0f);
        pcm_s16[i * 2u + 1u] = pcm_s16[i * 2u];
    }
    for (i = 0u; i < 8u; ++i) {
        if (strcmp(mode, "bitperfect") == 0) {
            if (lnv_audio_stream_write_pcm(out, st, pcm_s16, 512u, &written) != LNV_OK) goto cleanup;
            if (lnv_audio_output_render_offline(out, out_s16, 512u) != LNV_OK) goto cleanup;
        } else {
            if (lnv_audio_stream_write_pcm(out, st, pcm_f32, 512u, &written) != LNV_OK) goto cleanup;
            if (lnv_audio_output_render_offline(out, out_f32, 512u) != LNV_OK) goto cleanup;
        }
    }

    if (lnv_audio_output_chain_info(out, &info) != LNV_OK) goto cleanup;
    if (strcmp(mode, "bitperfect") == 0 && (!info.is_bitperfect || info.dsp_active || info.is_resampled)) {
        fprintf(stderr, "AUDIO_CHECK_FAIL: expected bitperfect passthrough\n");
        goto cleanup;
    }
    if ((strcmp(mode, "dsp") == 0 || strcmp(mode, "fft") == 0) && (!info.dsp_active || info.is_bitperfect)) {
        fprintf(stderr, "AUDIO_CHECK_FAIL: expected active DSP chain\n");
        goto cleanup;
    }
    if (fft.id != 0u) {
        float peak = -120.0f;
        if (lnv_audio_tap_read_spectrum(out, fft, bins, 1025u, &got_bins) != LNV_OK || got_bins == 0u) {
            fprintf(stderr, "AUDIO_CHECK_FAIL: FFT spectrum read failed\n");
            goto cleanup;
        }
        for (i = 0u; i < got_bins; ++i) {
            if (bins[i] > peak) peak = bins[i];
        }
        if (peak <= -60.0f) {
            fprintf(stderr, "AUDIO_CHECK_FAIL: FFT peak too low (%.1f dB)\n", peak);
            goto cleanup;
        }
    }
    ok = true;

cleanup:
    if (fft.id != 0u) lnv_audio_tap_destroy(out, fft);
    if (lim.id != 0u) lnv_audio_dsp_destroy(out, lim);
    if (eq.id != 0u) lnv_audio_dsp_destroy(out, eq);
    if (st.id != 0u) lnv_audio_stream_destroy(out, st);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return ok;
}
#endif

static void step_frame_(LnvUi *ui, float vw, float vh, int64_t t_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = vw;
    fi.height = vh;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ms * LNV_NS_PER_MS;
    (void)lnv_ui_begin_frame(ui, &fi);
    (void)lnv_ui_update(ui);
}

int main(int argc, char **argv)
{
    const char *lnvl_path = NULL;
    const char *lnvlb_path = NULL;
    const char *patch_path = NULL;
    const char *doc_kind = "ui";
    const char *audio_mode = NULL;
    const char *mutate_text = NULL;
    const char *sets[EVAL_MAX_ITEMS];
    uint32_t set_cnt = 0u;
    const char *handlers[EVAL_MAX_ITEMS];
    uint32_t handler_cnt = 0u;
    const char *expect_ids[EVAL_MAX_ITEMS];
    uint32_t expect_id_cnt = 0u;
    const char *expect_widgets[EVAL_MAX_ITEMS];
    uint32_t expect_widget_cnt = 0u;
    const char *expect_texts[EVAL_MAX_ITEMS];
    uint32_t expect_text_cnt = 0u;
    const char *expect_substrs[EVAL_MAX_ITEMS];
    uint32_t expect_substr_cnt = 0u;
    const char *expect_bools[EVAL_MAX_ITEMS];
    uint32_t expect_bool_cnt = 0u;
    const char *expect_floats[EVAL_MAX_ITEMS];
    uint32_t expect_float_cnt = 0u;
    const char *expect_min_children[EVAL_MAX_ITEMS];
    uint32_t expect_min_ch_cnt = 0u;
    float vw = 1280.0f, vh = 720.0f;
    bool allow_popup_zero = false;
    int i;

    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvStore *store = NULL;
    LnvLayoutDoc *doc = NULL, *doc_bin = NULL, *doc_patch = NULL;
    LnvLayoutInstance *inst = NULL;
    uint8_t *src = NULL, *bin = NULL, *psrc = NULL;
    size_t slen = 0u, blen = 0u, plen = 0u;
    int exit_code = 1;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--lnvl") == 0 && i + 1 < argc) lnvl_path = argv[++i];
        else if (strcmp(argv[i], "--lnvlb") == 0 && i + 1 < argc) lnvlb_path = argv[++i];
        else if (strcmp(argv[i], "--patch") == 0 && i + 1 < argc) patch_path = argv[++i];
        else if (strcmp(argv[i], "--doc-kind") == 0 && i + 1 < argc) doc_kind = argv[++i];
        else if (strcmp(argv[i], "--audio-check") == 0 && i + 1 < argc) audio_mode = argv[++i];
        else if (strcmp(argv[i], "--mutate-text") == 0 && i + 1 < argc) mutate_text = argv[++i];
        else if (strcmp(argv[i], "--allow-popup-zero") == 0) allow_popup_zero = true;
        else if (strcmp(argv[i], "--set") == 0 && i + 1 < argc && set_cnt < EVAL_MAX_ITEMS) sets[set_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--handler") == 0 && i + 1 < argc && handler_cnt < EVAL_MAX_ITEMS) handlers[handler_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-id") == 0 && i + 1 < argc && expect_id_cnt < EVAL_MAX_ITEMS) expect_ids[expect_id_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-widget") == 0 && i + 1 < argc && expect_widget_cnt < EVAL_MAX_ITEMS) expect_widgets[expect_widget_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-text") == 0 && i + 1 < argc && expect_text_cnt < EVAL_MAX_ITEMS) expect_texts[expect_text_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-substr") == 0 && i + 1 < argc && expect_substr_cnt < EVAL_MAX_ITEMS) expect_substrs[expect_substr_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-bool") == 0 && i + 1 < argc && expect_bool_cnt < EVAL_MAX_ITEMS) expect_bools[expect_bool_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-float") == 0 && i + 1 < argc && expect_float_cnt < EVAL_MAX_ITEMS) expect_floats[expect_float_cnt++] = argv[++i];
        else if (strcmp(argv[i], "--expect-min-children") == 0 && i + 1 < argc && expect_min_ch_cnt < EVAL_MAX_ITEMS) expect_min_children[expect_min_ch_cnt++] = argv[++i];
    }

    if (lnvl_path == NULL) {
        fprintf(stderr, "eval_harness: --lnvl <path> is required\n");
        return 2;
    }

    src = read_entire_file_(lnvl_path, &slen);
    if (src == NULL) {
        fprintf(stderr, "eval_harness: cannot read '%s'\n", lnvl_path);
        return 2;
    }

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) goto done;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) goto done;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) goto done;
    if (lnv_store_create(ctx, NULL, &store) != LNV_OK) goto done;

    for (i = 0; i < (int)set_cnt; ++i) {
        if (!apply_store_kv_(store, sets[i])) {
            fprintf(stderr, "eval_harness: bad --set '%s'\n", sets[i]);
            goto done;
        }
    }
    for (i = 0; i < (int)handler_cnt; ++i) {
        if (lnv_ui_register_handler(ui, handlers[i], noop_handler_, NULL) != LNV_OK) {
            fprintf(stderr, "eval_harness: register_handler '%s' failed\n", handlers[i]);
            goto done;
        }
    }

    if (lnv_layout_load_text(ctx, (const char *)src, slen, NULL, &doc, NULL) != LNV_OK || doc == NULL) {
        fprintf(stderr, "LOAD_TEXT_FAIL: %s\n", lnv_context_last_error(ctx));
        goto done;
    }
    if (lnvlb_path != NULL) {
        bin = read_entire_file_(lnvlb_path, &blen);
        if (bin == NULL || lnv_layout_load_binary(ctx, bin, blen, NULL, &doc_bin, NULL) != LNV_OK || doc_bin == NULL) {
            fprintf(stderr, "LOAD_BINARY_FAIL: %s\n", lnv_context_last_error(ctx));
            goto done;
        }
    }

    if (strcmp(doc_kind, "theme") == 0) {
        LnvTheme *th = NULL;
        if (lnv_layout_doc_create_theme(doc, NULL, &th) != LNV_OK || th == NULL) {
            fprintf(stderr, "THEME_CREATE_FAIL: %s\n", lnv_context_last_error(ctx));
            goto done;
        }
        if (lnv_ui_set_theme(ui, th) != LNV_OK) {
            lnv_theme_release(th);
            goto done;
        }
        lnv_theme_release(th);
        exit_code = 0;
        goto done;
    }
    if (strcmp(doc_kind, "library") == 0 || strcmp(doc_kind, "stylesheet") == 0) {
        exit_code = 0;
        goto done;
    }

    /* Instantiate UI document and run layout + bindings. */
    {
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        idesc.parent = lnv_ui_root(ui);
        idesc.model = lnv_store_model(store);
        if (lnv_layout_instantiate(ui, doc, &idesc, &inst) != LNV_OK || inst == NULL) {
            fprintf(stderr, "INSTANTIATE_FAIL: %s\n", lnv_context_last_error(ctx));
            goto done;
        }
    }
    step_frame_(ui, vw, vh, 16);

    /* Optional state mutation + hot-reload patch test (T25). */
    if (mutate_text != NULL) {
        const char *eq = strchr(mutate_text, '=');
        if (eq != NULL) {
            char nid[128];
            size_t nl = (size_t)(eq - mutate_text);
            LnvNode target;
            if (nl < sizeof(nid)) {
                memcpy(nid, mutate_text, nl);
                nid[nl] = '\0';
                target = lnv_ui_find(ui, lnv_ui_root(ui), nid);
                if (lnv_node_is_null(target)
                    || lnv_node_set_string(ui, target, LNV_PROP_TEXT, eq + 1) != LNV_OK) {
                    fprintf(stderr, "MUTATE_FAIL: node '%s'\n", nid);
                    goto done;
                }
            }
        }
    }
    if (patch_path != NULL) {
        psrc = read_entire_file_(patch_path, &plen);
        if (psrc == NULL || lnv_layout_load_text(ctx, (const char *)psrc, plen, NULL, &doc_patch, NULL) != LNV_OK) {
            fprintf(stderr, "PATCH_LOAD_FAIL\n");
            goto done;
        }
        if (lnv_layout_apply_patch(inst, doc_patch, NULL) != LNV_OK) {
            fprintf(stderr, "PATCH_APPLY_FAIL\n");
            goto done;
        }
        step_frame_(ui, vw, vh, 32);
    }

    /* Layout bounds lint: reject zero-size visible widgets & viewport overflows. */
    {
        LintCtx_ lc;
        memset(&lc, 0, sizeof(lc));
        lc.vw = vw;
        lc.vh = vh;
        lc.allow_zero_root_popup = allow_popup_zero;
        lint_walk_(ui, lnv_ui_root(ui), false, false, &lc);
        if (lc.zero_size_count > 0 || lc.overflow_count > 0) {
            fprintf(stderr, "LAYOUT_LINT_FAIL: zero_size=%d overflow=%d\n", lc.zero_size_count, lc.overflow_count);
            goto done;
        }
    }

    /* State & structure assertions. */
    for (i = 0; i < (int)expect_id_cnt; ++i) {
        LnvNode n = lnv_ui_find(ui, lnv_ui_root(ui), expect_ids[i]);
        if (lnv_node_is_null(n)) {
            fprintf(stderr, "ASSERT_FAIL: missing node id '%s'\n", expect_ids[i]);
            goto done;
        }
    }
    for (i = 0; i < (int)expect_widget_cnt; ++i) {
        const char *eq = strchr(expect_widgets[i], '=');
        char nid[128];
        size_t nl;
        LnvNode n;
        LnvWidgetClassId want;
        if (eq == NULL) goto done;
        nl = (size_t)(eq - expect_widgets[i]);
        if (nl >= sizeof(nid)) goto done;
        memcpy(nid, expect_widgets[i], nl);
        nid[nl] = '\0';
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        want = widget_id_from_name_(eq + 1);
        if (lnv_node_is_null(n) || want == 0u || lnv_node_widget(ui, n) != want) {
            fprintf(stderr, "ASSERT_FAIL: node '%s' expected widget '%s' (got %u)\n",
                    nid, eq + 1, lnv_node_is_null(n) ? 0u : (unsigned)lnv_node_widget(ui, n));
            goto done;
        }
    }
    for (i = 0; i < (int)expect_text_cnt; ++i) {
        const char *eq = strchr(expect_texts[i], '=');
        char nid[128];
        size_t nl;
        LnvNode n;
        LnvValue v;
        if (eq == NULL) goto done;
        nl = (size_t)(eq - expect_texts[i]);
        if (nl >= sizeof(nid)) goto done;
        memcpy(nid, expect_texts[i], nl);
        nid[nl] = '\0';
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        memset(&v, 0, sizeof(v));
        if (lnv_node_is_null(n) || lnv_node_get(ui, n, LNV_PROP_TEXT, &v) != LNV_OK
            || v.type != LNV_VALUE_STRING || strcmp(v.u.str.ptr, eq + 1) != 0) {
            fprintf(stderr, "ASSERT_FAIL: node '%s' text expected '%s' got '%s'\n",
                    nid, eq + 1, (v.type == LNV_VALUE_STRING && v.u.str.ptr) ? v.u.str.ptr : "<null>");
            goto done;
        }
    }
    for (i = 0; i < (int)expect_substr_cnt; ++i) {
        const char *eq = strchr(expect_substrs[i], '=');
        char nid[128];
        size_t nl;
        LnvNode n;
        LnvValue v;
        if (eq == NULL) goto done;
        nl = (size_t)(eq - expect_substrs[i]);
        if (nl >= sizeof(nid)) goto done;
        memcpy(nid, expect_substrs[i], nl);
        nid[nl] = '\0';
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        memset(&v, 0, sizeof(v));
        if (lnv_node_is_null(n) || lnv_node_get(ui, n, LNV_PROP_TEXT, &v) != LNV_OK
            || v.type != LNV_VALUE_STRING || v.u.str.ptr == NULL || strstr(v.u.str.ptr, eq + 1) == NULL) {
            fprintf(stderr, "ASSERT_FAIL: node '%s' text expected substr '%s' got '%s'\n",
                    nid, eq + 1, (v.type == LNV_VALUE_STRING && v.u.str.ptr) ? v.u.str.ptr : "<null>");
            goto done;
        }
    }
    for (i = 0; i < (int)expect_bool_cnt; ++i) {
        const char *colon = strchr(expect_bools[i], ':');
        const char *eq = colon ? strchr(colon + 1, '=') : NULL;
        char nid[128], pname[64];
        LnvNode n;
        LnvPropId pid;
        LnvValue v;
        bool want;
        if (colon == NULL || eq == NULL) goto done;
        if ((size_t)(colon - expect_bools[i]) >= sizeof(nid) || (size_t)(eq - (colon + 1)) >= sizeof(pname)) goto done;
        memcpy(nid, expect_bools[i], (size_t)(colon - expect_bools[i]));
        nid[colon - expect_bools[i]] = '\0';
        memcpy(pname, colon + 1, (size_t)(eq - (colon + 1)));
        pname[eq - (colon + 1)] = '\0';
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        pid = prop_id_from_name_(pname);
        want = (strcmp(eq + 1, "1") == 0 || strcmp(eq + 1, "true") == 0);
        memset(&v, 0, sizeof(v));
        if (lnv_node_is_null(n) || pid == 0u || lnv_node_get(ui, n, pid, &v) != LNV_OK
            || v.type != LNV_VALUE_BOOL || v.u.b != want) {
            fprintf(stderr, "ASSERT_FAIL: node '%s'.%s expected bool %d\n", nid, pname, want ? 1 : 0);
            goto done;
        }
    }
    for (i = 0; i < (int)expect_float_cnt; ++i) {
        const char *colon = strchr(expect_floats[i], ':');
        const char *eq = colon ? strchr(colon + 1, '=') : NULL;
        char nid[128], pname[64];
        LnvNode n;
        LnvPropId pid;
        LnvValue v;
        float want;
        if (colon == NULL || eq == NULL) goto done;
        if ((size_t)(colon - expect_floats[i]) >= sizeof(nid) || (size_t)(eq - (colon + 1)) >= sizeof(pname)) goto done;
        memcpy(nid, expect_floats[i], (size_t)(colon - expect_floats[i]));
        nid[colon - expect_floats[i]] = '\0';
        memcpy(pname, colon + 1, (size_t)(eq - (colon + 1)));
        pname[eq - (colon + 1)] = '\0';
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        pid = prop_id_from_name_(pname);
        want = (float)strtod(eq + 1, NULL);
        memset(&v, 0, sizeof(v));
        if (lnv_node_is_null(n) || pid == 0u || lnv_node_get(ui, n, pid, &v) != LNV_OK
            || v.type != LNV_VALUE_FLOAT || fabsf(v.u.f - want) > 0.05f) {
            fprintf(stderr, "ASSERT_FAIL: node '%s'.%s expected float %.2f\n", nid, pname, want);
            goto done;
        }
    }
    for (i = 0; i < (int)expect_min_ch_cnt; ++i) {
        const char *eq = strchr(expect_min_children[i], '=');
        char nid[128];
        uint32_t want;
        LnvNode n;
        if (eq == NULL || (size_t)(eq - expect_min_children[i]) >= sizeof(nid)) goto done;
        memcpy(nid, expect_min_children[i], (size_t)(eq - expect_min_children[i]));
        nid[eq - expect_min_children[i]] = '\0';
        want = (uint32_t)strtoul(eq + 1, NULL, 10);
        n = lnv_ui_find(ui, lnv_ui_root(ui), nid);
        if (lnv_node_is_null(n) || lnv_node_child_count(ui, n) < want) {
            fprintf(stderr, "ASSERT_FAIL: node '%s' expected >= %u children (got %u)\n",
                    nid, (unsigned)want, lnv_node_is_null(n) ? 0u : (unsigned)lnv_node_child_count(ui, n));
            goto done;
        }
    }

#if defined(LNV_HAS_AUDIO)
    if (audio_mode != NULL && !run_audio_check_(ctx, audio_mode)) {
        goto done;
    }
#endif

    exit_code = 0;

done:
    if (inst != NULL) lnv_layout_instance_destroy(inst);
    if (doc_patch != NULL) lnv_layout_doc_release(doc_patch);
    if (doc_bin != NULL) lnv_layout_doc_release(doc_bin);
    if (doc != NULL) lnv_layout_doc_release(doc);
    if (store != NULL) lnv_store_destroy(store);
    if (ui != NULL) lnv_ui_destroy(ui);
    if (ctx != NULL) {
        if (exit_code == 0 && lnv_context_live_objects(ctx) != 0u) {
            fprintf(stderr, "LEAK_FAIL: %llu live objects remaining\n",
                    (unsigned long long)lnv_context_live_objects(ctx));
            exit_code = 1;
        }
        lnv_context_destroy(ctx);
    }
    free(psrc);
    free(bin);
    free(src);
    return exit_code;
}
