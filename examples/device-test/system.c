/*
 * See system.h. The report gets whether something worked and how large it was: never what the user has copied, or how a file is called.
 * SPDX-License-Identifier: MIT
 */
#include "system.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DT_COPIED "Lunivect 剪贴板 8642"
#define DT_SIDE 16u              /* of the picture */
#define DT_MOST ((size_t)64u << 20u)

static const char *const k_name[DT_ACTION_COUNT] = {"复制文字", "粘贴", "图片", "剪贴板的种类", "存文件", "打开文件", "再读那个文件",
                                                    "震动", "转屏", "全屏", "不许熄屏", "打开网页"};

/* On the page and in the report. */
static void dt_result(DtPages *p, DtAction a, const char *format, ...) LNV_PRINTF_FORMAT(3, 4);
static void dt_result(DtPages *p, DtAction a, const char *format, ...)
{
    char path[16], text[256];
    va_list args;
    va_start(args, format);
    if (vsnprintf(text, sizeof(text), format, args) < 0) text[0] = '\0';
    va_end(args);
    (void)snprintf(path, sizeof(path), "sys.r%u", (unsigned)a);
    dt_pages_say(p, path, text);
    dt_report_line(p->report, "系统：%s：%s", k_name[a], text);
}

static void dt_plain(DtPages *p, DtAction a, LnvResult r, const char *good)
{
    if (r == LNV_OK) dt_result(p, a, "%s", good);
    else dt_result(p, a, "不行：%s", lnv_result_name(r));
}

/* ==== The clipboard =========================================================================== */

static void on_pasted(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    DtPages *p = (DtPages *)user;
    LNV_UNUSED(type);
    if (result != LNV_OK) dt_plain(p, DT_ACTION_PASTE, result, "");
    else if (size == strlen(DT_COPIED) && memcmp(data, DT_COPIED, size) == 0) dt_result(p, DT_ACTION_PASTE, "和上面复制的一样");
    else dt_result(p, DT_ACTION_PASTE, "读到 %u 个字节，不是上面复制的那段", (unsigned)size);
}

static void dt_picture(DtPages *p)
{
    uint8_t pixels[DT_SIDE * DT_SIDE * 4u];
    LnvClipboardImage got;
    LnvResult r;
    uint32_t i;
    memset(&got, 0, sizeof(got));
    for (i = 0u; i < DT_SIDE * DT_SIDE; ++i) {
        pixels[i * 4u] = (uint8_t)(i % DT_SIDE * 16u);
        pixels[i * 4u + 1u] = (uint8_t)(i / DT_SIDE * 16u);
        pixels[i * 4u + 2u] = 128u;
        pixels[i * 4u + 3u] = i % 5u == 0u ? 128u : 255u;
    }
    r = lnv_platform_clipboard_set_image_rgba8(p->sys.platform, DT_SIDE, DT_SIDE, pixels);
    if (r == LNV_OK) r = lnv_platform_clipboard_get_image_rgba8(p->sys.platform, &got);
    if (r != LNV_OK) {
        dt_plain(p, DT_ACTION_IMAGE, r, "");
        return;
    }
    if (got.width == DT_SIDE && got.height == DT_SIDE && memcmp(got.rgba8, pixels, sizeof(pixels)) == 0) dt_result(p, DT_ACTION_IMAGE, "读回来的一样");
    else dt_result(p, DT_ACTION_IMAGE, "读回来的不一样（%u × %u）", got.width, got.height);
    lnv_platform_clipboard_free(p->sys.platform, got.rgba8);
}

/* What the system does not take leaves what was there: Android has no room for more than about a megabyte at a time. */
bool dt_system_too_much(DtPages *p)
{
    LnvPlatform *platform = p->sys.platform;
    static const char ours[] = "what stays";
    const size_t most = 3u * 1024u * 1024u;
    LnvClipboardItem items[2];
    uint8_t *text = (uint8_t *)malloc(most), *data = NULL;
    size_t size = 0u;
    bool good;
    LnvResult r;
    if (text == NULL) return false;
    memset(text, 'x', most);
    memset(items, 0, sizeof(items));
    items[0].mime_type = "application/x-lunivect-test";
    items[0].data = (const uint8_t *)ours;
    items[0].size = sizeof(ours) - 1u;
    r = lnv_platform_clipboard_set_data(platform, items, 1u);
    good = r == LNV_OK || r == LNV_ERR_UNSUPPORTED;
    if (r == LNV_OK) {
        items[1].mime_type = "text/plain";
        items[1].data = text;
        items[1].size = most;
        items[0].data = (const uint8_t *)"another one";
        r = lnv_platform_clipboard_set_data(platform, items, 2u);
        if (r != LNV_OK) {
            r = lnv_platform_clipboard_get_data(platform, items[0].mime_type, &data, &size);
            good = r == LNV_OK && size == sizeof(ours) - 1u && memcmp(data, ours, size) == 0;
            lnv_platform_clipboard_free(platform, data);
        } else {
            dt_report_line(p->report, "系统：剪贴板收下了 %u 字节", (unsigned)most);
        }
        (void)lnv_platform_clipboard_set_text(platform, DT_COPIED);
    }
    free(text);
    return good;
}

static void dt_formats(DtPages *p)
{
    LnvStrBuf list;
    uint32_t count = 0u;
    size_t i;
    LnvResult r;
    lnv_strbuf_init(&list, lnv_context_allocator(p->ctx));
    r = lnv_platform_clipboard_list_formats(p->sys.platform, &list, &count);
    for (i = 0u; i + 1u < list.len; ++i) {
        if (list.data[i] == '\0') list.data[i] = ' ';
    }
    if (r != LNV_OK) dt_plain(p, DT_ACTION_FORMATS, r, "");
    else dt_result(p, DT_ACTION_FORMATS, "%u 种：%.160s", (unsigned)count, count != 0u ? lnv_strbuf_cstr(&list) : "空的");
    lnv_strbuf_destroy(&list);
}

/* ==== Files =================================================================================== */

/* Everything in it. `out` may be NULL: only how much. */
static LnvResult dt_read(DtPages *p, const char *uri, LnvStrBuf *out, uint64_t *out_size, uint64_t *out_said)
{
    LnvPlatformFile *f = NULL;
    uint8_t buf[4096];
    size_t n = 1u;
    LnvResult r = lnv_platform_file_open_uri(p->sys.platform, uri, LNV_PLATFORM_FILE_READ, &f);
    *out_size = *out_said = 0u;
    if (r != LNV_OK) return r;
    r = lnv_platform_file_size(f, out_said);
    while (r == LNV_OK && n != 0u && *out_size < DT_MOST) {
        r = lnv_platform_file_read(f, buf, sizeof(buf), &n);
        *out_size += n;
        if (r == LNV_OK && out != NULL && n != 0u) {
            const LnvStr part = {(const char *)buf, n};
            r = lnv_strbuf_append(out, part);
        }
    }
    (void)lnv_platform_file_close(f);
    return r;
}

/* Writes it over the file, and looks whether that is what is there then. */
static LnvResult dt_write(DtPages *p, const char *uri, const char *text, bool *same)
{
    LnvPlatformFile *f = NULL;
    LnvStrBuf back;
    uint64_t size, said;
    LnvResult shut, r = lnv_platform_file_open_uri(p->sys.platform, uri, LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE, &f);
    if (r != LNV_OK) return r;
    r = lnv_platform_file_write(f, text, strlen(text), NULL);
    shut = lnv_platform_file_close(f);
    if (r == LNV_OK) r = shut;
    if (r != LNV_OK) return r;
    lnv_strbuf_init(&back, lnv_context_allocator(p->ctx));
    r = dt_read(p, uri, &back, &size, &said);
    *same = r == LNV_OK && said == strlen(text) && lnv_str_eq(lnv_strbuf_view(&back), lnv_str_from_cstr(text));
    lnv_strbuf_destroy(&back);
    return r;
}

static void dt_saved(DtPages *p, const char *uri)
{
    LnvStrBuf text;
    bool same = false, shorter = false;
    LnvResult r = LNV_OK;
    uint32_t i;
    lnv_strbuf_init(&text, lnv_context_allocator(p->ctx));
    for (i = 0u; i < 200u && r == LNV_OK; ++i) r = lnv_strbuf_appendf(&text, "第 %u 行：这个文件是 Lunivect Test 写的，可以删掉。\n", (unsigned)(i + 1u));
    if (r == LNV_OK) r = dt_write(p, uri, lnv_strbuf_cstr(&text), &same);
    if (r == LNV_OK) r = dt_write(p, uri, "这个文件是 Lunivect Test 写的，可以删掉。\n", &shorter);        /* nothing of the longer text stays */
    lnv_strbuf_destroy(&text);
    if (r != LNV_OK) dt_plain(p, DT_ACTION_SAVE, r, "");
    else dt_result(p, DT_ACTION_SAVE, "长的%s，再存短的%s", same ? "一样" : "不一样", shorter ? "一样" : "不一样");
}

static void dt_opened(DtPages *p, DtAction a, const char *uri)
{
    uint64_t size, said;
    const LnvResult r = dt_read(p, uri, NULL, &size, &said);
    if (r == LNV_ERR_BUSY) dt_result(p, a, "现在读不到：还在云上，或者别的程序占着。过几秒按“再读那个文件”");
    else if (r != LNV_OK) dt_plain(p, a, r, "");
    else dt_result(p, a, "读到 %u 字节，%s", (unsigned)size, size == said ? "和系统说的一样" : "和系统说的不一样");
}

static void dt_keep(DtPages *p, const char *uri)
{
    LnvStrBuf token;
    LnvResult r;
    if (p->sys.keep == NULL) return;
    lnv_strbuf_init(&token, lnv_context_allocator(p->ctx));
    r = lnv_platform_file_persist_uri(p->sys.platform, uri, LNV_PLATFORM_FILE_READ, &token);
    if (r == LNV_OK) r = lnv_fs_write_all(p->sys.keep, token.data, token.len, LNV_FS_REPLACE);
    if (r != LNV_OK) dt_result(p, DT_ACTION_AGAIN, "记不住那个文件：%s", lnv_result_name(r));
    lnv_strbuf_destroy(&token);
}

static void dt_again(DtPages *p)
{
    void *token = NULL;
    size_t size = 0u;
    LnvStrBuf uri;
    if (p->sys.keep == NULL || lnv_fs_read_all(lnv_native_file_system(), p->sys.keep, lnv_context_allocator(p->ctx), LNV_PLATFORM_MAX_URI_BYTES, &token, &size) != LNV_OK) {
        dt_result(p, DT_ACTION_AGAIN, "还没有打开过文件");
        return;
    }
    lnv_strbuf_init(&uri, lnv_context_allocator(p->ctx));
    {
        const LnvStr all = {(const char *)token, size};
        if (lnv_strbuf_append(&uri, all) == LNV_OK) dt_opened(p, DT_ACTION_AGAIN, lnv_strbuf_cstr(&uri));
    }
    lnv_strbuf_destroy(&uri);
    lnv_free(lnv_context_allocator(p->ctx), token, size + 1u, 1u);
}

static void dt_ask(DtPages *p, DtAction a)
{
    static const LnvFileDialogFilter text = {"文字", "txt"};
    LnvFileDialogDesc d = lnv_file_dialog_desc_default();
    LnvResult r;
    d.kind = a == DT_ACTION_SAVE ? LNV_FILE_DIALOG_SAVE : LNV_FILE_DIALOG_OPEN;
    d.parent = p->sys.window;
    d.request_id = (uint64_t)a + 1u;
    if (a == DT_ACTION_SAVE) {
        d.filters = &text;
        d.filter_count = 1u;
        d.default_location = "Lunivect 测试";
    }
    r = lnv_platform_show_file_dialog(p->sys.platform, &d);
    if (r == LNV_OK) p->sys.asked = d.request_id;
    else dt_plain(p, a, r, "");
}

LnvResult dt_system_read(DtPages *p, const char *uri, uint64_t size, uint32_t *out_ms)
{
    const int64_t began = lnv_time_now_ns();
    uint64_t got, said;
    const LnvResult r = dt_read(p, uri, NULL, &got, &said);
    *out_ms = (uint32_t)((lnv_time_now_ns() - began) / LNV_NS_PER_MS);
    return r == LNV_OK && (got != size || said != size) ? LNV_ERR_IO : r;
}

void dt_system_event(DtPages *p, const LnvEvent *ev)
{
    const LnvFileDialogEventData *d = &ev->u.dialog;
    DtAction a;
    if (ev->type == LNV_EVENT_OPEN_FILES && ev->u.open_files.count != 0u) {
        p->sys.opened_with += 1u;
        dt_pages_log(p, "别的程序用这个程序打开了文件");
        dt_opened(p, DT_ACTION_OPEN, ev->u.open_files.paths[0]);
        return;
    }
    if (ev->type != LNV_EVENT_FILE_DIALOG || p->sys.asked == 0u || d->request_id != p->sys.asked) return;
    a = (DtAction)(p->sys.asked - 1u);
    p->sys.asked = 0u;
    if (d->result != LNV_OK) {
        dt_plain(p, a, d->result, "");
    } else if (d->path_count == 0u) {
        dt_result(p, a, "没有选");
    } else if (a == DT_ACTION_SAVE) {
        dt_saved(p, d->paths[0]);
    } else {
        dt_opened(p, a, d->paths[0]);
        dt_keep(p, d->paths[0]);
    }
}

/* ==== The rest ================================================================================ */

static void dt_haptic(DtPages *p)
{
    static const char *const k_kind[] = {"选中（很轻）", "轻", "中", "重", "成功（两下）", "警告", "错误（几下）"};
    const uint32_t kind = p->sys.haptic % LNV_ARRAY_COUNT(k_kind);
    LnvResult r = p->sys.window != NULL ? lnv_platform_window_trigger_haptic(p->sys.window, (LnvHapticKind)kind) : LNV_ERR_UNSUPPORTED;
    p->sys.haptic += 1u;
    dt_plain(p, DT_ACTION_HAPTIC, r, k_kind[kind]);
}

static void dt_turn(DtPages *p)
{
    static const struct {
        LnvScreenOrientation way;
        const char *name;
    } k[] = {{LNV_ORIENTATION_LANDSCAPE, "只许横着"}, {LNV_ORIENTATION_PORTRAIT, "只许竖着"}, {LNV_ORIENTATION_UNSPECIFIED, "随便怎么拿"}};
    const uint32_t i = p->sys.turn % LNV_ARRAY_COUNT(k);
    LnvResult r = p->sys.window != NULL ? lnv_platform_window_set_preferred_orientation(p->sys.window, k[i].way) : LNV_ERR_UNSUPPORTED;
    p->sys.turn += 1u;
    dt_plain(p, DT_ACTION_TURN, r, k[i].name);
}

void dt_system_do(DtPages *p, DtAction a)
{
    DtSystem *s = &p->sys;
    LnvResult r;
    if (a >= DT_ACTION_COUNT) return;
    if (s->platform == NULL) {
        dt_plain(p, a, LNV_ERR_UNSUPPORTED, "");
        return;
    }
    switch (a) {
    case DT_ACTION_COPY: dt_plain(p, a, lnv_platform_clipboard_set_text(s->platform, DT_COPIED), "好了"); break;
    case DT_ACTION_PASTE:
        if (!lnv_platform_clipboard_has_format(s->platform, "text/plain")) {
            dt_result(p, a, "剪贴板里没有文字");
            break;
        }
        r = lnv_platform_clipboard_read_async(s->platform, "text/plain", on_pasted, p, NULL);
        dt_plain(p, a, r, "正在等……");
        break;
    case DT_ACTION_IMAGE: dt_picture(p); break;
    case DT_ACTION_FORMATS: dt_formats(p); break;
    case DT_ACTION_SAVE:
    case DT_ACTION_OPEN: dt_ask(p, a); break;
    case DT_ACTION_AGAIN: dt_again(p); break;
    case DT_ACTION_HAPTIC: dt_haptic(p); break;
    case DT_ACTION_TURN: dt_turn(p); break;
    case DT_ACTION_FULL:
        r = s->window != NULL ? lnv_platform_window_set_fullscreen(s->window, !s->full) : LNV_ERR_UNSUPPORTED;
        if (r == LNV_OK) s->full = !s->full;
        dt_plain(p, a, r, s->full ? "全屏" : "回来了");
        break;
    case DT_ACTION_AWAKE:
        r = lnv_platform_set_keep_awake(s->platform, s->awake ? LNV_KEEP_AWAKE_OFF : LNV_KEEP_AWAKE_DISPLAY);
        if (r == LNV_OK) s->awake = !s->awake;
        dt_plain(p, a, r, s->awake ? "屏幕一直亮着" : "照系统的来");
        break;
    default:
        /* Nothing but these three may go out. */
        if (lnv_platform_open_url(s->platform, "tel:10086") == LNV_OK) dt_result(p, a, "不对：电话号码也放行了");
        else dt_plain(p, a, lnv_platform_open_url(s->platform, "https://example.com/"), "交给系统了");
        break;
    }
}

void dt_system_tell(DtPages *p)
{
    LnvSystemPrefs s = lnv_system_prefs_default();
    LnvStrBuf langs, text;
    uint32_t count = 0u, i;
    if (p->sys.platform == NULL || lnv_platform_system_prefs(p->sys.platform, &s) != LNV_OK) {
        dt_pages_say(p, "sys.prefs", "读不到");
        return;
    }
    lnv_strbuf_init(&langs, lnv_context_allocator(p->ctx));
    lnv_strbuf_init(&text, lnv_context_allocator(p->ctx));
    (void)lnv_platform_preferred_locales(p->sys.platform, &langs, &count);
    for (i = 0u; i + 1u < langs.len; ++i) {
        if (langs.data[i] == '\0') langs.data[i] = ' ';
    }
#define DT_YES(known, value) ((s.known_mask & (known)) == 0u ? "不知道" : (value) ? "是" : "否")
    if (lnv_strbuf_appendf(&text, "字号 × %.2f，减少动画：%s，高对比：%s，减少透明：%s\n语言：%.120s（%s）", (double)s.font_scale,
                           DT_YES(LNV_SYS_PREF_REDUCED_MOTION_KNOWN, s.reduced_motion), DT_YES(LNV_SYS_PREF_HIGH_CONTRAST_KNOWN, s.high_contrast),
                           DT_YES(LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN, s.reduced_transparency), langs.len != 0u ? lnv_strbuf_cstr(&langs) : "?",
                           lnv_platform_default_text_direction(p->sys.platform) == LNV_LOCALE_DIRECTION_RTL ? "从右往左" : "从左往右") == LNV_OK) {
        dt_pages_say(p, "sys.prefs", lnv_strbuf_cstr(&text));
        dt_report_line(p->report, "系统：字号 × %.2f，减少动画 %s，高对比 %s，减少透明 %s", (double)s.font_scale,
                       DT_YES(LNV_SYS_PREF_REDUCED_MOTION_KNOWN, s.reduced_motion), DT_YES(LNV_SYS_PREF_HIGH_CONTRAST_KNOWN, s.high_contrast),
                       DT_YES(LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN, s.reduced_transparency));
    }
#undef DT_YES
    lnv_strbuf_destroy(&text);
    lnv_strbuf_destroy(&langs);
}

void dt_system_set(DtPages *p, LnvPlatform *platform, LnvPlatformWindow *window, const char *keep)
{
    p->sys.platform = platform;
    p->sys.window = window;
    p->sys.keep = keep;
    dt_system_tell(p);
}

static void on_system(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const char *name = lnv_node_name(ui, e->current);
    uint32_t a = 0u;
    if (name == NULL || strncmp(name, "sys", 3u) != 0) return;
    for (name += 3; *name >= '0' && *name <= '9' && a < 100u; ++name) a = a * 10u + (uint32_t)(*name - '0');
    dt_system_do((DtPages *)user, a);
}

LnvResult dt_system_register(DtPages *p) { return lnv_ui_register_handler(p->ui, "onSystem", on_system, p); }

void dt_system_begin(DtPages *p)
{
    uint32_t i;
    char path[16];
    for (i = 0u; i < DT_ACTION_COUNT; ++i) {
        (void)snprintf(path, sizeof(path), "sys.r%u", (unsigned)i);
        dt_pages_say(p, path, "");
    }
    dt_system_tell(p);
}

bool dt_step_wait(DtSystemStep *s, bool so, uint32_t waited_ms, uint32_t most_ms)
{
    if (so || waited_ms >= most_ms) return true;
    s->stay = true;
    s->wait_ms = 200u;
    return false;
}

bool dt_system_said(const DtPages *p, DtAction action, const char *what)
{
    LnvValue v;
    char path[16], text[256];
    size_t n;
    memset(&v, 0, sizeof(v));
    (void)snprintf(path, sizeof(path), "sys.r%u", (unsigned)action);
    if (lnv_store_get(p->store, path, &v) != LNV_OK || v.type != LNV_VALUE_STRING) return false;
    n = v.u.str.len < sizeof(text) - 1u ? v.u.str.len : sizeof(text) - 1u;
    if (n != 0u) memcpy(text, v.u.str.ptr, n);
    text[n] = '\0';
    return strstr(text, what) != NULL;
}
