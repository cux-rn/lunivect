/*
 * Lunivect UI - FontPicker: a list of the fonts, each in its own letters (T5-PAR-08, RFC-0041 section 9).
 * SPDX-License-Identifier: MIT
 *
 * The control is a ComboBox that gets its items and draws its rows from here (LnvWcbExtra_). A preview is a text layout that a
 * thread makes, because reading a font can take 100 ms. It is made when a row is drawn that has none, and the row has the font
 * of the UI until it is there.
 *
 * Fonts stay in memory for as long as the collection that has read them, so the previews have collections of their own:
 * LNV_WFONT_SET_ families go into one, then there is a new one, and an old one goes with the last preview from it.
 */
#include "../ui_late.h"
#include "widget_common.h"

#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <string.h>

#define LNV_WFONT_NONE_      UINT32_MAX
#define LNV_WFONT_SET_       24u
#define LNV_WFONT_BUDGET_NS_ (4 * LNV_NS_PER_MS)   /* of a frame, where there are no threads */
#define LNV_WFONT_RETRY_NS_  (500 * LNV_NS_PER_MS) /* backoff on persistent OOM so an idle app can sleep */
#define LNV_WFONT_NAME_CAP_  128u                  /* longer names are not listed */
#define LNV_WFONT_ROW_PAD_   3.0f                  /* above and below the node in a row */
#define LNV_WFONT_ROW_H_     26.0f

/* What a preview is made from. */
typedef struct LnvWfontAsk_ {
    char family[2u * LNV_WFONT_NAME_CAP_ + 2u];    /* in quotation marks */
    char text[LNV_WFONT_NAME_CAP_];
    float width, size;
    bool rtl;
    bool app;                    /* a font of the application: it is in the collection of the UI already */
} LnvWfontAsk_;

#define LNV_WFONT_IDLE_    0u
#define LNV_WFONT_WANTED_  1u
#define LNV_WFONT_LOADING_ 2u
#define LNV_WFONT_READY_   3u

typedef struct LnvWfontPreview_ {
    uint32_t item;               /* LNV_WFONT_NONE_: free */
    bool asked;                  /* for `ask`, and that is on its way or there */
    LnvTextLayout *layout;       /* NULL: not there yet, or pictures for letters, and then it is not shown */
    /* Under the lock. */
    LnvWfontAsk_ ask;
    uint32_t phase;
    uint32_t serial;             /* what the thread is still busy with may not be wanted any more */
    LnvTextLayout *ready;
} LnvWfontPreview_;

struct LnvUiFontPickerState_;

typedef struct LnvWfontRow_ {
    struct LnvUiFontPickerState_ *owner;
    LnvNode node;                /* a Canvas */
    uint32_t item;
    bool name_stale;             /* accessibleName write failed on OOM; retry in lnv_wfont_late_ */
    LnvUiTextCache_ name;        /* in the font of the UI */
} LnvWfontRow_;

typedef struct LnvUiFontPickerState_ {
    LnvUi *ui;
    LnvNode self;
    LnvNode combo;
    LnvWcbExtra_ extra;
    LnvFontFamilyList *list;     /* NULL: not needed yet */
    char *missing;               /* the chosen family if it is not in the list; it is the first item then */
    int32_t index;               /* the chosen item */
    uint32_t text_ref;           /* what the text field shows, held so that it can come back without memory */
    uint32_t lang_ref;           /* of the names in `list` */
    bool own_write;
    bool is_open;
    LnvVec rows;                 /* LnvWfontRow_ * */
    LnvVec previews;             /* LnvWfontPreview_ *: never more than there have been rows at a time */
    LnvUiLate_ late;             /* reads the list in another language, and does the work where there are no threads */
    bool relist;
    int64_t budget_ns;           /* for that, in one frame */
    bool no_threads;
    LnvJobPool *pool;            /* one thread; made when the list is opened for the first time */
    LnvJob job;
    LnvMutex mu;
    /* Under the lock. */
    LnvFontCollection *set;
    uint32_t set_used;
    LnvFontCollection *app_fonts;
    bool running, posted, stopping;
} LnvUiFontPickerState_;

static LnvUiFontPickerState_ *lnv_wfont_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && n->widget_id == LNV_WIDGET_FONT_PICKER ? (LnvUiFontPickerState_ *)n->widget_state : NULL;
}

/* ==== The items ============================================================================== */

static uint32_t lnv_wfont_count_(void *user)
{
    const LnvUiFontPickerState_ *st = (const LnvUiFontPickerState_ *)user;
    return lnv_font_family_list_count(st->list) + (st->missing != NULL ? 1u : 0u);
}

/* False: the item is the family that is missing, or there is none. */
static bool lnv_wfont_family_(const LnvUiFontPickerState_ *st, uint32_t item, LnvFontFamilyInfo *out)
{
    const uint32_t first = st->missing != NULL ? 1u : 0u;
    out->size = (uint32_t)sizeof(*out);
    return st->list != NULL && item >= first && item - first < lnv_font_family_list_count(st->list) &&
           lnv_font_family_list_get(st->list, item - first, out) == LNV_OK;
}

/* `name`: to store; false: to show. */
static const char *lnv_wfont_item_(const LnvUiFontPickerState_ *st, uint32_t item, bool name)
{
    LnvFontFamilyInfo info;
    if (lnv_wfont_family_(st, item, &info)) return name ? info.name : info.local_name;
    return item == 0u && st->missing != NULL ? st->missing : "";
}

static const char *lnv_wfont_text_(void *user, uint32_t index, size_t *out_len)
{
    const char *text = lnv_wfont_item_((const LnvUiFontPickerState_ *)user, index, false);
    if (out_len != NULL) *out_len = strlen(text);
    return text;
}

/* Whether `text` begins with this, or with `whole` that it is this. */
static bool lnv_wfont_starts_(const char *text, const char *with, size_t len, bool whole)
{
    size_t i;
    for (i = 0u; i < len; ++i) {   /* also ends at the end of `text` */
        if (lnv_w_fold_cp_((unsigned char)text[i]) != lnv_w_fold_cp_((unsigned char)with[i])) return false;
    }
    return !whole || text[len] == '\0';
}

/* Both names count, and anywhere in them: Microsoft YaHei is found by "yahei". */
static bool lnv_wfont_matches_(void *user, uint32_t index, const char *typed, size_t len)
{
    const LnvUiFontPickerState_ *st = (const LnvUiFontPickerState_ *)user;
    uint32_t k;
    for (k = 0u; k < 2u; ++k) {
        const char *text = lnv_wfont_item_(st, index, k == 0u);
        for (; *text != '\0'; ++text) {
            if (lnv_wfont_starts_(text, typed, len, false)) return true;
        }
    }
    return false;
}

/* The item in `list` for a family of a document; documents can have the name in one language, too. LNV_WFONT_NONE_: none */
static uint32_t lnv_wfont_find_(const LnvFontFamilyList *list, const char *family)
{
    const uint32_t count = lnv_font_family_list_count(list);
    const size_t len = strlen(family);
    LnvFontFamilyInfo info;
    uint32_t i, k;
    info.size = (uint32_t)sizeof(info);
    for (k = 0u; k < 2u; ++k) {
        for (i = 0u; i < count; ++i) {
            if (lnv_font_family_list_get(list, i, &info) != LNV_OK) continue;
            if (lnv_wfont_starts_(k == 0u ? info.name : info.local_name, family, len, true)) return i;
        }
    }
    return LNV_WFONT_NONE_;
}

static bool lnv_wfont_same_list_(const LnvFontFamilyList *a, const LnvFontFamilyList *b)
{
    const uint32_t count = lnv_font_family_list_count(a);
    LnvFontFamilyInfo x, y;
    uint32_t i;
    if (a == NULL || b == NULL || count != lnv_font_family_list_count(b)) return false;
    x.size = y.size = (uint32_t)sizeof(x);
    for (i = 0u; i < count; ++i) {
        if (lnv_font_family_list_get(a, i, &x) != LNV_OK || lnv_font_family_list_get(b, i, &y) != LNV_OK || x.flags != y.flags ||
            strcmp(x.name, y.name) != 0 || strcmp(x.local_name, y.local_name) != 0) {
            return false;
        }
    }
    return true;
}

static void lnv_wfont_free_text_(LnvUi *ui, char *text)
{
    if (text != NULL) lnv_free(ui->alloc, text, strlen(text) + 1u, 1u);
}

/* ==== Previews =============================================================================== */

/* On any thread. NULL: shown in the font of the UI. */
static LnvTextLayout *lnv_wfont_make_(LnvTextEngine *engine, LnvFontCollection *fonts, const LnvWfontAsk_ *ask)
{
    LnvTextStyle style;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *layout = NULL;
    LnvGlyphRun run;
    uint32_t i;
    memset(&style, 0, sizeof(style));
    style.font.family = ask->family;
    style.size = ask->size;
    ld.fonts = fonts;
    ld.text = ask->text;
    ld.text_len = strlen(ask->text);
    ld.styles = &style;
    ld.style_count = 1u;
    ld.max_width = ask->width;
    ld.max_lines = 1u;
    ld.wrap = LNV_TEXT_WRAP_NONE;
    ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
    ld.direction = ask->rtl ? LNV_TEXT_DIRECTION_RTL : LNV_TEXT_DIRECTION_LTR;
    if (lnv_text_layout_create(engine, &ld, &layout) != LNV_OK) return NULL;
    for (i = 0u; lnv_text_layout_run(layout, i, &run); ++i) {
        if (lnv_font_face_is_symbol(run.face)) {   /* nobody can read its name in it */
            lnv_text_layout_destroy(layout);
            return NULL;
        }
    }
    return layout;
}

/* Make the topmost preview that is wanted. Called with the lock, which is open while a font is read. False: there is none. */
static bool lnv_wfont_make_next_(LnvUiFontPickerState_ *st)
{
    LnvTextEngine *const engine = st->ui->text;
    LnvWfontPreview_ *p = NULL;
    LnvTextLayout *layout;
    LnvFontCollection *fonts;
    LnvWfontAsk_ ask;
    uint32_t serial;
    size_t i;
    if (st->stopping) return false;
    for (i = 0u; i < st->previews.count; ++i) {
        LnvWfontPreview_ *it = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
        if (it->phase == LNV_WFONT_WANTED_ && (p == NULL || it->item < p->item)) p = it;
    }
    if (p == NULL) return false;
    p->phase = LNV_WFONT_LOADING_;
    ask = p->ask;
    serial = p->serial;
    fonts = ask.app ? st->app_fonts : st->set;
    lnv_font_collection_retain(fonts);
    lnv_mutex_unlock(&st->mu);
    layout = lnv_wfont_make_(engine, fonts, &ask);
    lnv_font_collection_release(fonts);
    lnv_mutex_lock(&st->mu);
    if (p->serial == serial) {
        p->ready = layout;
        p->phase = LNV_WFONT_READY_;
        return true;
    }
    lnv_mutex_unlock(&st->mu);
    lnv_text_layout_destroy(layout);
    lnv_mutex_lock(&st->mu);
    return true;
}

/* False: there is nothing new. */
static bool lnv_wfont_take_(LnvUiFontPickerState_ *st, LnvWfontPreview_ *p)
{
    LnvTextLayout *old = p->layout;
    bool ready;
    lnv_mutex_lock(&st->mu);
    ready = p->phase == LNV_WFONT_READY_;
    if (ready) {
        p->layout = p->ready;
        p->ready = NULL;
        p->phase = LNV_WFONT_IDLE_;
    }
    lnv_mutex_unlock(&st->mu);
    if (ready) lnv_text_layout_destroy(old);
    return ready;
}

/* A task of the UI. */
static void lnv_wfont_show_ready_(LnvUi *ui, void *user)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    size_t i, k;
    lnv_mutex_lock(&st->mu);
    st->posted = false;
    lnv_mutex_unlock(&st->mu);
    for (i = 0u; i < st->previews.count; ++i) {
        LnvWfontPreview_ *p = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
        if (!lnv_wfont_take_(st, p)) continue;
        for (k = 0u; k < st->rows.count; ++k) {
            const LnvWfontRow_ *row = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, k);
            if (row->item == p->item) lnv_ui_mark_node_dirty_handle_(ui, row->node, LNV_UI_DIRTY_RENDER);
        }
    }
}

/* A job. */
static void lnv_wfont_work_(void *user)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    lnv_mutex_lock(&st->mu);
    while (lnv_wfont_make_next_(st)) {
        if (st->posted) continue;
        st->posted = true;
        lnv_mutex_unlock(&st->mu);
        if (lnv_ui_post(st->ui, lnv_wfont_show_ready_, st) != LNV_OK) {   /* no memory: shown when the row is drawn for another reason */
            lnv_mutex_lock(&st->mu);
            st->posted = false;
            continue;
        }
        lnv_mutex_lock(&st->mu);
    }
    st->running = false;
    lnv_mutex_unlock(&st->mu);
}

static LnvResult lnv_wfont_read_list_(LnvUi *ui, LnvUiFontPickerState_ *st, bool again);

/* The same in lnv_ui_update. */
static void lnv_wfont_late_(void *user)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    const int64_t end = lnv_time_now_ns() + st->budget_ns;
    bool more, retry = false;
    size_t i;
    if (st->relist) {
        st->relist = false;
        if (lnv_wfont_read_list_(st->ui, st, true) == LNV_ERR_OUT_OF_MEMORY) {
            st->relist = true;
            retry = true;
        }
    }
    for (i = 0u; i < st->rows.count; ++i) {
        LnvWfontRow_ *row = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, i);
        if (!row->name_stale) continue;
        if (row->item >= lnv_wfont_count_(st) || lnv_ui_get_node_(st->ui, row->node) == NULL) {
            row->name_stale = false;
        } else {
            const LnvResult r = lnv_node_set_string(st->ui, row->node, LNV_PROP_ACCESSIBLE_NAME,
                                                    lnv_wfont_item_(st, row->item, false));
            row->name_stale = r == LNV_ERR_OUT_OF_MEMORY;
            if (row->name_stale) retry = true;
        }
    }
    lnv_mutex_lock(&st->mu);
    do {
        more = !st->running && lnv_wfont_make_next_(st);
    } while (more && lnv_time_now_ns() < end);
    lnv_mutex_unlock(&st->mu);
    if (more) {
        lnv_ui_late_(st->ui, &st->late);
    } else if (retry) {
        /* Back off on persistent OOM so lnv_ui_needs_frame lets the main loop sleep between retries. */
        const int64_t base = st->ui->has_frame ? st->ui->frame.time_ns : 0;
        lnv_ui_late_at_(st->ui, &st->late, lnv_ui_deadline_add_(base, LNV_WFONT_RETRY_NS_));
    }
    lnv_wfont_show_ready_(st->ui, st);
}

/* Nobody wants this preview any more. */
static void lnv_wfont_drop_(LnvUiFontPickerState_ *st, LnvWfontPreview_ *p)
{
    LnvTextLayout *ready;
    lnv_mutex_lock(&st->mu);
    ready = p->ready;
    p->ready = NULL;
    p->phase = LNV_WFONT_IDLE_;
    p->serial++;
    p->item = LNV_WFONT_NONE_;
    lnv_mutex_unlock(&st->mu);
    lnv_text_layout_destroy(ready);
    lnv_text_layout_destroy(p->layout);
    p->layout = NULL;
    p->asked = false;
}

/* All of them, and the fonts with them. */
static void lnv_wfont_drop_all_(LnvUiFontPickerState_ *st)
{
    LnvFontCollection *set, *app;
    size_t i;
    for (i = 0u; i < st->previews.count; ++i) lnv_wfont_drop_(st, *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i));
    lnv_mutex_lock(&st->mu);
    set = st->set;
    app = st->app_fonts;
    st->set = st->app_fonts = NULL;
    st->set_used = 0u;
    lnv_mutex_unlock(&st->mu);
    lnv_font_collection_release(set);
    lnv_font_collection_release(app);
}

/* The list also has rows above and below what is seen of it. */
static bool lnv_wfont_is_seen_(const LnvUi *ui, LnvNode node)
{
    const LnvRect r = lnv_node_window_bounds(ui, node);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvRect list;
    while (n != NULL && n->widget_id != LNV_WIDGET_LIST_VIEW) n = lnv_ui_get_node_(ui, n->parent);
    if (n == NULL) return false;
    list = lnv_node_window_bounds(ui, n->self_handle);
    return r.y < list.y + list.h && r.y + r.h > list.y;
}

static bool lnv_wfont_has_row_(const LnvUiFontPickerState_ *st, uint32_t item, bool seen)
{
    size_t i;
    for (i = 0u; i < st->rows.count && item != LNV_WFONT_NONE_; ++i) {
        const LnvWfontRow_ *row = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, i);
        if (row->item == item && lnv_ui_get_node_(st->ui, row->node) != NULL && (!seen || lnv_wfont_is_seen_(st->ui, row->node))) return true;
    }
    return false;
}

/* The preview of `item`, or one that can be taken for it; NULL: no memory. */
static LnvWfontPreview_ *lnv_wfont_preview_(LnvUi *ui, LnvUiFontPickerState_ *st, uint32_t item)
{
    LnvWfontPreview_ *p, *old = NULL;
    size_t i;
    LnvResult r;
    for (i = 0u; i < st->previews.count; ++i) {
        p = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
        if (p->item == item) return p;
        if (old == NULL && !lnv_wfont_has_row_(st, p->item, false)) old = p;
    }
    if (old != NULL) {
        lnv_wfont_drop_(st, old);
    } else {
        old = (LnvWfontPreview_ *)lnv_alloc(ui->alloc, sizeof(*old), LNV_ALIGNOF(LnvWfontPreview_));
        if (old == NULL) return NULL;
        memset(old, 0, sizeof(*old));
        lnv_mutex_lock(&st->mu);   /* the thread goes through them */
        r = lnv_vec_push(&st->previews, &old);
        lnv_mutex_unlock(&st->mu);
        if (r != LNV_OK) {
            lnv_free(ui->alloc, old, sizeof(*old), LNV_ALIGNOF(LnvWfontPreview_));
            return NULL;
        }
    }
    old->item = item;
    return old;
}

/* The collection that the next preview reads its font into. */
static bool lnv_wfont_next_set_(LnvUi *ui, LnvUiFontPickerState_ *st, bool app)
{
    LnvFontCollection *next = NULL, *old;
    bool enough;
    lnv_mutex_lock(&st->mu);
    enough = app ? st->app_fonts == ui->fonts : st->set != NULL && st->set_used < LNV_WFONT_SET_;
    lnv_mutex_unlock(&st->mu);
    if (enough) return true;
    if (app) {
        next = ui->fonts;
        lnv_font_collection_retain(next);
    } else {
        LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
        size_t i;
        for (i = 0u; i < st->previews.count; ++i) {   /* every one keeps all of its collection */
            LnvWfontPreview_ *p = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
            if (!lnv_wfont_has_row_(st, p->item, true)) lnv_wfont_drop_(st, p);
        }
        cd.flags = LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS;
        if (lnv_font_collection_create(ui->text, &cd, &next) != LNV_OK) return false;
    }
    lnv_mutex_lock(&st->mu);
    if (app) {
        old = st->app_fonts;
        st->app_fonts = next;
    } else {
        old = st->set;
        st->set = next;
        st->set_used = 0u;
    }
    lnv_mutex_unlock(&st->mu);
    lnv_font_collection_release(old);
    return true;
}

/* "name", with a backslash before what would end it. */
static void lnv_wfont_quote_(char *out, const char *name)
{
    *out++ = '"';
    for (; *name != '\0'; ++name) {
        if (*name == '"' || *name == '\\') *out++ = '\\';
        *out++ = *name;
    }
    *out++ = '"';
    *out = '\0';
}

/* The preview for a row that is being drawn, or NULL as long as there is none; then it is asked for. */
static LnvTextLayout *lnv_wfont_want_(LnvUi *ui, LnvUiFontPickerState_ *st, uint32_t item, float width, float size, bool rtl)
{
    LnvFontFamilyInfo info;
    LnvWfontPreview_ *p;
    LnvTextLayout *ready;
    bool submit;
    if (ui->text == NULL || !lnv_wfont_family_(st, item, &info) || strlen(info.name) >= LNV_WFONT_NAME_CAP_ ||
        strlen(info.local_name) >= LNV_WFONT_NAME_CAP_) {
        return NULL;
    }
    p = lnv_wfont_preview_(ui, st, item);
    if (p == NULL) return NULL;
    (void)lnv_wfont_take_(st, p);
    if (p->asked && p->ask.width == width && p->ask.size == size && p->ask.rtl == rtl) return p->layout;
    if (!lnv_wfont_next_set_(ui, st, (info.flags & LNV_FONT_FAMILY_APP) != 0u)) return p->layout;
    lnv_mutex_lock(&st->mu);
    ready = p->ready;
    p->ready = NULL;
    p->serial++;
    p->phase = LNV_WFONT_WANTED_;
    lnv_wfont_quote_(p->ask.family, info.name);
    memcpy(p->ask.text, info.local_name, strlen(info.local_name) + 1u);
    p->ask.width = width;
    p->ask.size = size;
    p->ask.rtl = rtl;
    p->ask.app = (info.flags & LNV_FONT_FAMILY_APP) != 0u;
    if (!p->ask.app) st->set_used++;
    submit = st->pool != NULL && !st->running;
    if (submit) st->running = true;
    lnv_mutex_unlock(&st->mu);
    lnv_text_layout_destroy(ready);
    p->asked = true;
    if (submit && lnv_job_submit(lnv_job_pool_executor(st->pool), NULL, &st->job, 1u) != LNV_OK) {
        lnv_mutex_lock(&st->mu);
        st->running = false;
        lnv_mutex_unlock(&st->mu);
        lnv_ui_late_(ui, &st->late);
    }
    if (st->pool == NULL) lnv_ui_late_(ui, &st->late);
    return p->layout;   /* that for another width is better than none */
}

/* ==== The rows =============================================================================== */

static void lnv_wfont_draw_row_(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LnvWfontRow_ *row = (LnvWfontRow_ *)user;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvRect clip = lnv_rect(bounds.x, bounds.y - LNV_WFONT_ROW_PAD_, bounds.w, bounds.h + 2.0f * LNV_WFONT_ROW_PAD_);
    LnvTextLayout *preview;
    LnvUiTextParams_ tp;
    LnvTextMetrics tm;
    LnvColor8 color;
    float y;
    if (n == NULL || row->item >= lnv_wfont_count_(row->owner) || bounds.w <= 0.0f || !lnv_wfont_is_seen_(ui, node)) return;
    color = lnv_w_effective_fg_(ui, n);
    memset(&tp, 0, sizeof(tp));
    tp.text = lnv_wfont_text_(row->owner, row->item, &tp.text_len);
    tp.max_width = bounds.w;
    tp.max_lines = 1u;
    tp.overflow = 1u;
    (void)lnv_w_text_cache_measure_(ui, n, &row->name, &tp);
    y = bounds.y + (bounds.h - row->name.measured_h) * 0.5f;
    preview = lnv_wfont_want_(ui, row->owner, row->item, bounds.w, row->name.font_size, n->layout_cache.direction == 2u);
    if (preview == NULL || row->name.layout == NULL) {   /* without memory for the name nobody knows where its line is */
        lnv_w_text_cache_draw_(ui, canvas, &row->name, lnv_vec2(bounds.x, y), clip, true, color);
    } else {   /* on the same line: some fonts are twice as high as others */
        LnvUiTextCache_ own;
        memset(&own, 0, sizeof(own));
        own.layout = preview;
        lnv_text_layout_metrics(preview, &tm);
        lnv_w_text_cache_draw_(ui, canvas, &own, lnv_vec2(bounds.x, y + row->name.baseline - tm.first_baseline), clip, true, color);
    }
}

static LnvResult lnv_wfont_row_create_(void *user, LnvUi *ui, LnvNode *out_node)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    LnvWfontRow_ *row = NULL;
    LnvNode node = {0u};
    size_t i;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_CANVAS, &node);
    if (r != LNV_OK) return r;
    r = lnv_node_set_length(ui, node, LNV_PROP_HEIGHT, lnv_length_dp(LNV_WFONT_ROW_H_));
    for (i = 0u; i < st->rows.count && row == NULL; ++i) {   /* of a row that ListView has destroyed */
        LnvWfontRow_ *it = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, i);
        if (lnv_ui_get_node_(ui, it->node) == NULL) row = it;
    }
    if (r == LNV_OK && row == NULL) {
        row = (LnvWfontRow_ *)lnv_alloc(ui->alloc, sizeof(*row), LNV_ALIGNOF(LnvWfontRow_));
        if (row == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
        } else {
            memset(row, 0, sizeof(*row));
            row->owner = st;
            r = lnv_vec_push(&st->rows, &row);
            if (r != LNV_OK) lnv_free(ui->alloc, row, sizeof(*row), LNV_ALIGNOF(LnvWfontRow_));
        }
    }
    if (r == LNV_OK) {
        row->item = LNV_WFONT_NONE_;
        row->node = node;
        row->name_stale = false;
        r = lnv_ui_canvas_set_draw(ui, node, lnv_wfont_draw_row_, row);
    }
    if (r != LNV_OK) {
        lnv_node_destroy(ui, node);
        return r;
    }
    *out_node = node;
    return LNV_OK;
}

static void lnv_wfont_row_bind_(void *user, LnvUi *ui, LnvNode node, uint32_t index)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    size_t i;
    for (i = 0u; i < st->rows.count; ++i) {
        LnvWfontRow_ *row = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, i);
        if (row->node.id != node.id) continue;
        if (index == LNV_WFONT_NONE_) {   /* scrolled away: do not read a font for it. What is there can come back. */
            for (i = 0u; i < st->previews.count; ++i) {
                LnvWfontPreview_ *p = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
                if (p->item != row->item) continue;
                lnv_mutex_lock(&st->mu);
                if (p->phase == LNV_WFONT_WANTED_) {
                    p->phase = LNV_WFONT_IDLE_;
                    p->asked = false;
                }
                lnv_mutex_unlock(&st->mu);
            }
            row->item = index;
            row->name_stale = false;
            return;
        }
        row->item = index;
        row->name_stale =
            lnv_node_set_string(ui, node, LNV_PROP_ACCESSIBLE_NAME, lnv_wfont_item_(st, index, false)) == LNV_ERR_OUT_OF_MEMORY;
        if (row->name_stale) lnv_ui_late_(ui, &st->late);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return;
    }
}

/* ==== Which family =========================================================================== */

static const char *lnv_wfont_chosen_(const LnvUi *ui, const LnvUiFontPickerState_ *st)
{
    LnvValue v;
    if (lnv_node_get(ui, st->self, LNV_PROP_FAMILY, &v) != LNV_OK || v.type != LNV_VALUE_STRING || v.u.str.ptr == NULL) return "";
    return v.u.str.ptr;
}

/* Hold the text that the field shows now. */
static void lnv_wfont_hold_text_(LnvUi *ui, LnvUiFontPickerState_ *st)
{
    const char *text = st->index >= 0 ? lnv_wfont_item_(st, (uint32_t)st->index, false) : "";
    const uint32_t old = st->text_ref;
    if (lnv_uival_intern_(&ui->strings, text, strlen(text), &st->text_ref) != LNV_OK) st->text_ref = 0u;
    lnv_uival_str_release_(&ui->strings, old);
}

/* Show the family that is chosen, out of `list`: the one that is there, or a new one, which goes into its place. With an error
 * nothing has changed, and `list` is still the caller's. */
static LnvResult lnv_wfont_show_(LnvUi *ui, LnvUiFontPickerState_ *st, LnvFontFamilyList *list)
{
    const char *family = lnv_wfont_chosen_(ui, st);
    LnvFontFamilyList *const old_list = st->list;
    char *const old_missing = st->missing;
    const uint32_t found = family[0] != '\0' ? lnv_wfont_find_(list, family) : LNV_WFONT_NONE_;
    char *missing = NULL;
    LnvResult r;
    if (family[0] != '\0' && found == LNV_WFONT_NONE_) {
        const size_t size = strlen(family) + 1u;
        missing = (char *)lnv_alloc(ui->alloc, size, 1u);
        if (missing == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(missing, family, size);
    }
    st->list = list;
    st->missing = missing;
    r = lnv_wcb_set_extra_(ui, st->combo, &st->extra, missing != NULL ? 0 : found != LNV_WFONT_NONE_ ? (int32_t)found : -1);
    if (r != LNV_OK) {
        st->list = old_list;
        st->missing = old_missing;
        lnv_wfont_free_text_(ui, missing);
        return r;
    }
    st->index = missing != NULL ? 0 : found != LNV_WFONT_NONE_ ? (int32_t)found : -1;
    lnv_wfont_hold_text_(ui, st);
    if (list != old_list || (missing != NULL) != (old_missing != NULL)) {   /* the numbers of the items are others */
        size_t i;
        for (i = 0u; i < st->previews.count; ++i) lnv_wfont_drop_(st, *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i));
    }
    if (list != old_list) lnv_font_family_list_destroy(old_list);
    lnv_wfont_free_text_(ui, old_missing);
    return LNV_OK;
}

/* Look which fonts there are; `again`: also if that has been done. */
static LnvResult lnv_wfont_read_list_(LnvUi *ui, LnvUiFontPickerState_ *st, bool again)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, st->self);
    LnvFontFamilyList *list = NULL;
    size_t len = 0u;
    const char *lang;
    uint32_t lang_ref;
    LnvResult r;
    if (ui->text == NULL || n == NULL || (st->list != NULL && !again)) return LNV_OK;
    lang_ref = n->inherit_cache.lang_str;
    lang = lnv_uival_str_cstr_(&ui->strings, lang_ref, &len);
    r = lnv_font_family_list_create(ui->fonts != NULL ? ui->fonts : lnv_text_engine_system_fonts(ui->text), len > 0u ? lang : NULL, &list);
    if (r != LNV_OK) return r;
    /* A family that was missing can be there now, and the one that is chosen now can have been chosen from the list. */
    if (lnv_wfont_same_list_(list, st->list) && (st->missing == NULL || strcmp(st->missing, lnv_wfont_chosen_(ui, st)) == 0)) {
        lnv_font_family_list_destroy(list);
    } else {
        r = lnv_wfont_show_(ui, st, list);
        if (r != LNV_OK) {
            lnv_font_family_list_destroy(list);
            return r;
        }
    }
    lnv_uival_str_retain_(&ui->strings, lang_ref);
    lnv_uival_str_release_(&ui->strings, st->lang_ref);
    st->lang_ref = lang_ref;
    st->relist = false;
    return LNV_OK;
}

static void lnv_wfont_on_focus_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiFontPickerState_ *st = lnv_wfont_state_(ui, *(const LnvNode *)user);
    LNV_UNUSED(ev);
    if (st != NULL) (void)lnv_wfont_read_list_(ui, st, true);   /* the arrow keys choose without opening the list */
}

static void lnv_wfont_before_open_(void *user, LnvUi *ui)
{
    (void)lnv_wfont_read_list_(ui, (LnvUiFontPickerState_ *)user, true);
}

static void lnv_wfont_start_thread_(LnvUi *ui, LnvUiFontPickerState_ *st)
{
    LnvJobPoolDesc pd = lnv_job_pool_desc_default();
    if (st->pool != NULL || st->no_threads) return;
    pd.allocator = ui->alloc;
    pd.thread_count = 1u;
    pd.name = "lnv-fonts";
    if (lnv_job_pool_create(&pd, &st->pool) != LNV_OK) st->pool = NULL;
}

/* Waits for the font that is being read. */
static void lnv_wfont_stop_thread_(LnvUiFontPickerState_ *st)
{
    lnv_mutex_lock(&st->mu);
    st->stopping = true;
    lnv_mutex_unlock(&st->mu);
    lnv_job_pool_destroy(st->pool);
    st->pool = NULL;
}

/* The UI has other fonts. The program may now free those that it had before, so nothing here refers to them any more. */
static void lnv_wfont_other_fonts_(LnvUi *ui, const LnvUiNode_ *n)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)n->widget_state;
    if (st == NULL) return;
    lnv_wfont_stop_thread_(st);
    st->stopping = false;
    lnv_wfont_drop_all_(st);
    if (st->is_open) lnv_wfont_start_thread_(ui, st);
    if (st->list == NULL) return;
    st->relist = true;
    lnv_ui_late_(ui, &st->late);
}

static void lnv_wfont_open_changed_(void *user, LnvUi *ui, bool open)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)user;
    const LnvNode node = st->self;
    st->is_open = open;
    if (open) lnv_wfont_start_thread_(ui, st);
    else lnv_wfont_drop_all_(st);
    st->own_write = true;
    (void)lnv_node_set_bool(ui, node, LNV_PROP_OPEN, open);
    st = lnv_wfont_state_(ui, node);
    if (st != NULL) st->own_write = false;
}

/* The user has chosen an item of the box. That also happens when the focus leaves what has been typed, but nobody leaves a
 * control that is being destroyed. */
static void lnv_wfont_taken_(LnvUi *ui, LnvUiFontPickerState_ *st)
{
    const LnvNode node = st->self;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const int32_t old = st->index;
    LnvValue v;
    LnvResult r;
    if (n == NULL || (n->flags & LNV_UI_NODE_FLAG_TEARDOWN) != 0u) return;
    if (lnv_node_get(ui, st->combo, LNV_PROP_SELECTED_INDEX, &v) != LNV_OK || v.type != LNV_VALUE_INT32 || v.u.i < 0 || v.u.i == old) return;
    st->index = v.u.i;   /* before a model that is bound can put another family in its place */
    st->own_write = true;
    r = lnv_node_set_string(ui, node, LNV_PROP_FAMILY, lnv_wfont_item_(st, (uint32_t)v.u.i, true));
    st = lnv_wfont_state_(ui, node);
    if (st == NULL) return;
    st->own_write = false;
    if (r != LNV_OK) {
        st->index = old;
        (void)lnv_wcb_set_extra_(ui, st->combo, &st->extra, old);
        (void)lnv_ui_fail_(ui, r, "FontPicker: the family could not be written");
        return;
    }
    lnv_wfont_hold_text_(ui, st);
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    if (lnv_ui_get_node_(ui, node) != NULL) (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
}

/* ==== Widget callbacks ======================================================================= */

static LnvResult lnv_wfont_init_(const LnvWidgetSelf *self)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    LnvUiNode_ *n;
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->ui = ui;
    st->self = self->node;
    st->index = -1;
    st->budget_ns = LNV_WFONT_BUDGET_NS_;
    st->extra.user = st;
    st->extra.count = lnv_wfont_count_;
    st->extra.text = lnv_wfont_text_;
    st->extra.matches = lnv_wfont_matches_;
    st->extra.row_create = lnv_wfont_row_create_;
    st->extra.row_bind = lnv_wfont_row_bind_;
    st->extra.before_open = lnv_wfont_before_open_;
    st->extra.open_changed = lnv_wfont_open_changed_;
    st->late.run = lnv_wfont_late_;
    st->late.user = st;
    st->job = lnv_job_make(lnv_wfont_work_, st, LNV_JOB_PRIORITY_NORMAL);
    lnv_vec_init(&st->rows, ui->alloc, sizeof(LnvWfontRow_ *), LNV_ALIGNOF(LnvWfontRow_ *));
    lnv_vec_init(&st->previews, ui->alloc, sizeof(LnvWfontPreview_ *), LNV_ALIGNOF(LnvWfontPreview_ *));
    r = lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &st->combo);
    if (r != LNV_OK) return r;
    r = lnv_node_set_bool(ui, st->combo, LNV_PROP_FILTERABLE, true);
    if (r == LNV_OK) r = lnv_wcb_set_extra_(ui, st->combo, &st->extra, -1);
    if (r == LNV_OK) r = lnv_node_on(ui, lnv_node_first_child(ui, st->combo), LNV_UI_EVENT_FOCUS_GAINED, 0u, lnv_wfont_on_focus_, &st->self, NULL);
    if (r == LNV_OK) r = lnv_uitree_attach_internal_(ui, self->node, st->combo);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, st->combo);
        return r;
    }
    n = lnv_ui_get_node_(ui, self->node);
    if (n != NULL) n->flags |= LNV_UI_NODE_FLAG_FRAME;
    return lnv_mutex_init(&st->mu);
}

/* The box is gone already, and its rows with it. */
static void lnv_wfont_fini_(const LnvWidgetSelf *self)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    size_t i, w = 0u;
    if (st == NULL) return;
    lnv_ui_late_forget_(ui, &st->late);
    lnv_wfont_stop_thread_(st);
    lnv_mutex_lock(&ui->post_mutex);
    for (i = 0u; i < ui->post_queue.count; ++i) {
        const LnvUiPostedTask_ t = *LNV_VEC_AT(&ui->post_queue, LnvUiPostedTask_, i);
        if (t.fn != lnv_wfont_show_ready_ || t.user != st) *LNV_VEC_AT(&ui->post_queue, LnvUiPostedTask_, w++) = t;
    }
    ui->post_queue.count = w;
    lnv_atomic_store_u32(&ui->post_count, (uint32_t)w, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&ui->post_mutex);
    for (i = 0u; i < ui->post_drain.count; ++i) {
        LnvUiPostedTask_ *t = LNV_VEC_AT(&ui->post_drain, LnvUiPostedTask_, i);
        if (t->fn == lnv_wfont_show_ready_ && t->user == st) t->fn = NULL;
    }
    lnv_wfont_drop_all_(st);
    for (i = 0u; i < st->previews.count; ++i) {
        lnv_free(ui->alloc, *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i), sizeof(LnvWfontPreview_), LNV_ALIGNOF(LnvWfontPreview_));
    }
    for (i = 0u; i < st->rows.count; ++i) {
        LnvWfontRow_ *row = *LNV_VEC_AT(&st->rows, LnvWfontRow_ *, i);
        lnv_w_text_cache_fini_(ui, &row->name);
        lnv_free(ui->alloc, row, sizeof(*row), LNV_ALIGNOF(LnvWfontRow_));
    }
    lnv_vec_destroy(&st->previews);
    lnv_vec_destroy(&st->rows);
    lnv_font_family_list_destroy(st->list);
    lnv_wfont_free_text_(ui, st->missing);
    lnv_uival_str_release_(&ui->strings, st->text_ref);
    lnv_uival_str_release_(&ui->strings, st->lang_ref);
    lnv_mutex_destroy(&st->mu);
}

static LnvMeasureResult lnv_wfont_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st->list != NULL && n != NULL && n->inherit_cache.lang_str != st->lang_ref) {   /* the names are in another one */
        st->relist = true;
        lnv_ui_late_(self->ui, &st->late);
    }
    return lnv_widget_measure_child(self, st->combo, c);
}

static void lnv_wfont_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_widget_arrange_child(self, ((const LnvUiFontPickerState_ *)self->state)->combo, content_rect);
}

/* What the box says is only for this control. */
static bool lnv_wfont_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)self->state;
    if (st == NULL || event == NULL) return false;
    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        (void)lnv_node_focus(self->ui, st->combo, LNV_FOCUS_PROGRAM);
        return true;
    }
    if (event->target.id != st->combo.id) return false;
    if (event->type == LNV_UI_EVENT_SELECTION_CHANGE) return true;
    if (event->type != LNV_UI_EVENT_CHANGE) return false;
    lnv_wfont_taken_(self->ui, st);
    return true;
}

static void lnv_wfont_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiFontPickerState_ *st = (LnvUiFontPickerState_ *)self->state;
    LnvUi *ui = self->ui;
    LnvValue v;
    LnvResult r = LNV_OK;
    bool own;
    if (st == NULL) return;
    own = st->own_write;
    st->own_write = false;   /* a model that hears of it can write again at once: that is the program's */
    if (own || st->combo.id == 0u) return;
    switch (prop) {
    case LNV_PROP_FAMILY:
        if (lnv_wfont_chosen_(ui, st)[0] != '\0') r = lnv_wfont_read_list_(ui, st, false);
        if (r == LNV_OK) r = lnv_wfont_show_(ui, st, st->list);
        break;
    case LNV_PROP_OPEN:
        r = lnv_node_get(ui, self->node, prop, &v);
        if (r == LNV_OK && v.u.b != st->is_open) r = lnv_combo_box_set_open(ui, st->combo, v.u.b);
        break;
    case LNV_PROP_PLACEHOLDER:
    case LNV_PROP_MAX_DROPDOWN_HEIGHT:
    case LNV_PROP_ACCESSIBLE_NAME:   /* a screen reader finds the box, not this control: LNV_UI_NODE_FLAG_FRAME */
    case LNV_PROP_ACCESSIBLE_DESCRIPTION:
    case LNV_PROP_ACCESSIBLE_LIVE_REGION:
    case LNV_PROP_TAB_INDEX:
        r = lnv_node_get(ui, self->node, prop, &v);
        if (r == LNV_OK) r = lnv_node_set(ui, st->combo, prop, &v);
        break;
    default: return;
    }
    if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) ui->prop_refused = r;
}

/* ==== For tests ============================================================================== */

void lnv_wfont_no_threads_for_test_(LnvUi *ui, LnvNode node, int64_t budget_ns)
{
    LnvUiFontPickerState_ *st = lnv_wfont_state_(ui, node);
    if (st == NULL) return;
    st->no_threads = true;
    st->budget_ns = budget_ns;
}

bool lnv_wfont_preview_for_test_(const LnvUi *ui, LnvNode node, const char *family, const LnvTextLayout **out_layout)
{
    LnvUiFontPickerState_ *st = lnv_wfont_state_(ui, node);
    bool done = false;
    size_t i;
    if (st == NULL) return false;
    lnv_mutex_lock(&st->mu);
    for (i = 0u; i < st->previews.count; ++i) {
        const LnvWfontPreview_ *p = *LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i);
        if (p->item == LNV_WFONT_NONE_ || strcmp(lnv_wfont_item_(st, p->item, true), family) != 0) continue;
        done = p->asked && p->phase == LNV_WFONT_IDLE_;
        *out_layout = p->layout;
    }
    lnv_mutex_unlock(&st->mu);
    return done;
}

uint32_t lnv_wfont_places_for_test_(const LnvUi *ui, LnvNode node)
{
    const LnvUiFontPickerState_ *st = lnv_wfont_state_(ui, node);
    return st != NULL ? (uint32_t)st->previews.count : UINT32_MAX;
}

uint32_t lnv_wfont_pending_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiFontPickerState_ *st = lnv_wfont_state_(ui, node);
    uint32_t count = 0u;
    size_t i;
    if (st == NULL) return UINT32_MAX;
    lnv_mutex_lock(&st->mu);
    for (i = 0u; i < st->previews.count; ++i) {
        if ((*LNV_VEC_AT(&st->previews, LnvWfontPreview_ *, i))->phase != LNV_WFONT_IDLE_) ++count;
    }
    lnv_mutex_unlock(&st->mu);
    return count;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_font_picker_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wfont_init_, lnv_wfont_fini_, lnv_wfont_measure_, lnv_wfont_arrange_, NULL,
    lnv_wfont_event_, NULL, lnv_wfont_prop_changed_, NULL,
    NULL, NULL, NULL,
    NULL, NULL
};

LnvResult lnv_ui_register_widget_font_picker(LnvUi *ui)
{
    static const struct { LnvWidgetClassId widget; LnvResult (*add)(LnvUi *ui); } needs[] = {
        {LNV_WIDGET_PANEL, lnv_ui_register_widget_panel}, {LNV_WIDGET_TEXT, lnv_ui_register_widget_text},
        {LNV_WIDGET_CANVAS, lnv_ui_register_widget_canvas}, {LNV_WIDGET_TEXT_FIELD, lnv_ui_register_widget_text_field},
        {LNV_WIDGET_COMBO_BOX, lnv_ui_register_widget_combo_box},   /* with ListView */
    };
    LnvResult r = LNV_OK;
    size_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_font_picker");
    if (r != LNV_OK) return r;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_FONT_PICKER) != NULL) return LNV_ERR_ALREADY_EXISTS;
    for (i = 0u; i < sizeof(needs) / sizeof(needs[0]) && r == LNV_OK; ++i) {
        if (lnv_uireg_class_by_id_(ui, needs[i].widget) == NULL) r = needs[i].add(ui);
    }
    if (r == LNV_OK) {
        r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_font_picker_, &lnv_cb_font_picker_,
                                              sizeof(LnvUiFontPickerState_), LNV_ALIGNOF(LnvUiFontPickerState_));
    }
    if (r == LNV_OK) lnv_uireg_set_fonts_changed_(ui, LNV_WIDGET_FONT_PICKER, lnv_wfont_other_fonts_);
    return r;
}
