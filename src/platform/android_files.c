/*
 * Lunivect Platform - the files of the user on Android (T7-AND-01, RFC-0025 §7): the browser of the system, content: addresses, and what other
 * programs open with this one. The other half is org.lunivect.platform.LnvSystem.
 * SPDX-License-Identifier: MIT
 *
 * There are no paths. Whoever has the file is another program, which may have to fetch it from the network first.
 */
#include "android_parts.h"

#if defined(__ANDROID__)

#include "../core/android_java.h"

#include <string.h>

#define LNV_ANDF_WAIT_MS_ 1000                   /* for a thread that draws */

static struct {
    bool open;                                   /* the browser is there; one at a time */
    uint64_t request;
} g_lnv_andf_;                                   /* the thread of the platform; there is one platform */

/* ---- The browser --------------------------------------------------------------------------------- */

LnvResult lnv_and_show_file_dialog(LnvPlatform *p, const LnvFileDialogDesc *desc)
{
    static const char fn[] = "lnv_platform_show_file_dialog";
    LnvStrBuf endings, name;
    LnvAndJava_ j;
    LnvResult r;
    if (desc->kind == LNV_FILE_DIALOG_FOLDER) return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: no folders on Android", fn);
    if (g_lnv_andf_.open) return lnv_platform_fail_(p, LNV_ERR_BUSY, "%s: there is one already", fn);
    lnv_strbuf_init(&endings, p->allocator);
    lnv_strbuf_init(&name, p->allocator);
    r = desc->kind == LNV_FILE_DIALOG_SAVE ? lnv_mobile_save_name_(desc->default_location, desc->filters, desc->filter_count, &name)
                                           : lnv_mobile_endings_(desc->filters, desc->filter_count, &endings);
    if (r == LNV_OK && !lnv_and_java_(p, &j)) {
        r = LNV_ERR_UNSUPPORTED;
    } else if (r == LNV_OK) {
        jmethodID choose = lnv_and_java_fn_(&j, "choose", "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Z)V");
        jstring only = endings.len != 0u ? lnv_and_java_text_(&j, lnv_strbuf_cstr(&endings)) : NULL;
        jstring first = desc->kind == LNV_FILE_DIALOG_SAVE ? lnv_and_java_text_(&j, lnv_strbuf_cstr(&name)) : NULL;
        if (choose == NULL) r = LNV_ERR_UNSUPPORTED;
        else if ((endings.len != 0u && only == NULL) || (desc->kind == LNV_FILE_DIALOG_SAVE && first == NULL)) r = LNV_ERR_OUT_OF_MEMORY;
        else LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, j.system, choose, j.activity, only, first, desc->allow_many ? JNI_TRUE : JNI_FALSE);
        if (lnv_android_threw_(j.env) && r == LNV_OK) r = LNV_ERR_IO;
        lnv_and_java_end_(&j);
    }
    lnv_strbuf_destroy(&name);
    lnv_strbuf_destroy(&endings);
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));
    g_lnv_andf_.open = true;
    g_lnv_andf_.request = desc->request_id;
    return LNV_OK;
}

void lnv_and_files_end_(void)
{
    g_lnv_andf_.open = false;                    /* the browser is an activity of its own; what it says is for nobody now */
}

/* The texts of a list with a zero behind each. The caller frees `*out` (count + `before` pointers); NULL: none, or no memory. */
static const char **lnv_andf_list_(LnvPlatform *p, const char *text, size_t size, uint32_t before, uint32_t *out_count)
{
    const char **list;
    uint32_t n = 0u, i = before;
    size_t at;
    for (at = 0u; at < size; ++at) n += text[at] == '\0' ? 1u : 0u;
    *out_count = n;
    if (n == 0u) return NULL;
    list = (const char **)lnv_alloc_array(p->allocator, (size_t)n + before, sizeof(*list), LNV_ALIGNOF(const char *));
    if (list == NULL) return NULL;
    for (at = 0u; i < n + before; at += strlen(text + at) + 1u) list[i++] = text + at;
    return list;
}

void lnv_and_chosen_(LnvPlatform *p, int32_t value, const char *text, size_t size, int64_t ns)
{
    const char **paths;
    uint32_t n = 0u;
    LnvEvent ev;
    if (!g_lnv_andf_.open) return;               /* another program has asked, before this activity was made again */
    g_lnv_andf_.open = false;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_FILE_DIALOG;
    ev.timestamp_ns = ns;
    ev.u.dialog.request_id = g_lnv_andf_.request;
    ev.u.dialog.filter = -1;
    ev.u.dialog.result = lnv_and_java_result_(value);
    paths = lnv_andf_list_(p, text, size, 0u, &n);
    if (n != 0u && paths == NULL) ev.u.dialog.result = LNV_ERR_OUT_OF_MEMORY;
    if (paths != NULL) ev.u.dialog.flags = LNV_FILE_DIALOG_FLAG_OPAQUE_URI;
    (void)lnv_platform_queue_event_(p, &ev, paths, paths != NULL ? n : 0u);
    if (paths != NULL) lnv_free(p->allocator, (void *)paths, n * sizeof(*paths), LNV_ALIGNOF(const char *));
}

void lnv_and_opened_(LnvPlatform *p, const char *text, size_t size, int64_t ns)
{
    const char **strings;
    uint32_t n = 0u;
    LnvEvent ev;
    strings = lnv_andf_list_(p, text, size, 2u, &n);
    if (strings == NULL) return;
    strings[0] = "";                             /* there is no folder to start from, and no token */
    strings[1] = "";
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_OPEN_FILES;
    ev.timestamp_ns = ns;
    ev.u.open_files.count = n;
    (void)lnv_platform_queue_event_(p, &ev, strings, n + 2u);
    lnv_free(p->allocator, (void *)strings, ((size_t)n + 2u) * sizeof(*strings), LNV_ALIGNOF(const char *));
}

/* ---- Files ----------------------------------------------------------------------------------------- */

LnvResult lnv_and_file_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out)
{
    static const char fn[] = "lnv_platform_file_open_uri";
    /* "w" alone leaves what was longer before, or does not: that is for whoever has the file to decide. */
    const char *const mode = (flags & LNV_PLATFORM_FILE_WRITE) == 0u ? "r" : (flags & LNV_PLATFORM_FILE_TRUNCATE) == 0u ? "rw"
                             : (flags & LNV_PLATFORM_FILE_READ) != 0u ? "rwt" : "wt";
    const bool draws = lnv_context_check_thread(p->ctx) == LNV_OK;
    LnvResult r = LNV_ERR_UNSUPPORTED;
    LnvAndJava_ j;
    if (lnv_and_java_(p, &j)) {
        jmethodID open = draws ? lnv_and_java_fn_(&j, "openSoon", "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;I)I")
                               : lnv_and_java_fn_(&j, "open", "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)I");
        jstring from = lnv_and_java_text_(&j, uri), how = lnv_and_java_text_(&j, mode);
        if (open != NULL && from != NULL && how != NULL) {
            const jint got = draws ? LNV_JNI_(j.env)->CallStaticIntMethod(j.env, j.system, open, j.activity, from, how, (jint)LNV_ANDF_WAIT_MS_)
                                   : LNV_JNI_(j.env)->CallStaticIntMethod(j.env, j.system, open, j.activity, from, how);
            r = lnv_android_threw_(j.env) ? LNV_ERR_IO : lnv_and_java_result_(got);
            if (r == LNV_OK) out->fd = (int)got;
        } else if (open != NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
        }
        lnv_and_java_end_(&j);
    }
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));      /* the name is not for the log */
}

LnvResult lnv_and_file_name(LnvPlatform *p, const char *uri, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_file_display_name";
    LnvResult r = LNV_ERR_UNSUPPORTED;
    LnvAndJava_ j;
    if (lnv_and_java_(p, &j)) {
        jmethodID name = lnv_and_java_fn_(&j, "name", "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;");
        jstring from = lnv_and_java_text_(&j, uri);
        if (name != NULL && from != NULL) {
            jstring got = (jstring)LNV_JNI_(j.env)->CallStaticObjectMethod(j.env, j.system, name, j.activity, from);
            r = lnv_android_threw_(j.env) ? LNV_ERR_IO : lnv_and_java_take_(&j, got, out);
        } else if (name != NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
        }
        lnv_and_java_end_(&j);
    }
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));
}

/* The address itself: what has to be kept is the permission, and the system does that. */
LnvResult lnv_and_file_token(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_file_persist_uri";
    LnvResult r = LNV_ERR_UNSUPPORTED;
    LnvAndJava_ j;
    if (lnv_and_java_(p, &j)) {
        jmethodID persist = lnv_and_java_fn_(&j, "persist", "(Landroid/content/Context;Ljava/lang/String;Z)I");
        jstring from = lnv_and_java_text_(&j, uri);
        if (persist != NULL && from != NULL) {
            const jint got = LNV_JNI_(j.env)->CallStaticIntMethod(j.env, j.system, persist, j.activity, from,
                                                                  (flags & LNV_PLATFORM_FILE_WRITE) != 0u ? JNI_TRUE : JNI_FALSE);
            r = lnv_android_threw_(j.env) ? LNV_ERR_IO : lnv_and_java_result_(got);
        } else if (persist != NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
        }
        lnv_and_java_end_(&j);
    }
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(out, uri);
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));
}

#endif /* __ANDROID__ */
