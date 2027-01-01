/*
 * What the device-test writes down: see report.h.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#    define _GNU_SOURCE 1    /* fdopen, O_CLOEXEC */
#endif
#include "report.h"

#include "lunivect/core/date.h"
#include "lunivect/core/file_path.h"
#include "lunivect/core/files.h"

#include <stdarg.h>
#include <string.h>

#if defined(LNV_PLATFORM_POSIX)
#    include <fcntl.h>
#    include <unistd.h>
#else
#    include <fcntl.h>
#    include <io.h>
#    include <sys/stat.h>
#endif

#define DT_RUN_BEGINS "==== 第 "
static const char *const k_mark[3] = {"@前台", "@后台", "@结束"};

/* ==== The file =============================================================================== */

static FILE *dt_open_append(const char *path)
{
    FILE *f;
#if defined(LNV_PLATFORM_POSIX)
    const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    f = fdopen(fd, "ab");
    if (f == NULL) close(fd);
#else
    const int fd = _open(path, _O_WRONLY | _O_APPEND | _O_CREAT | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    if (fd < 0) return NULL;
    f = _fdopen(fd, "ab");
    if (f == NULL) (void)_close(fd);
#endif
    /* Without a buffer each fwrite is one write(): the line is the system's before the next thing happens, and stays when we crash. */
    if (f != NULL) (void)setvbuf(f, NULL, _IONBF, 0u);
    return f;
}

void dt_report_scan(const char *text, size_t len, uint32_t *out_runs, bool *out_broke_off)
{
    const size_t head = strlen(DT_RUN_BEGINS);
    uint32_t runs = 0u, mark = DT_MARK_END;
    size_t at = 0u;
    while (at < len) {
        size_t end = at, i, m;
        while (end < len && text[end] != '\n') ++end;
        if (end - at >= head && memcmp(text + at, DT_RUN_BEGINS, head) == 0) {
            runs += 1u;
            mark = DT_MARK_ACTIVE;     /* it has begun: from now on it owes a last word */
        } else {
            for (i = at; i < end; ++i) {
                if (text[i] != '@') continue;
                for (m = 0u; m < 3u; ++m) {
                    const size_t n = strlen(k_mark[m]);
                    if (end - i == n && memcmp(text + i, k_mark[m], n) == 0) mark = (uint32_t)m;
                }
            }
        }
        at = end + 1u;
    }
    *out_runs = runs;
    *out_broke_off = mark == DT_MARK_ACTIVE;
}

LnvResult dt_report_open(DtReport *r, const LnvAllocator *allocator, const char *dir)
{
    LnvStrBuf old;
    LnvDateTime now;
    char when[32] = "";
    size_t when_len = 0u;
    void *text = NULL;
    size_t len = 0u;
    LnvResult res;
    memset(r, 0, sizeof(*r));
    r->allocator = allocator;
    r->begin_ns = lnv_time_now_ns();
    r->run = 1u;
    lnv_strbuf_init(&r->path, allocator);
    lnv_strbuf_init(&old, allocator);
    res = lnv_strbuf_append_cstr(&r->path, dir);
    if (res == LNV_OK) res = lnv_file_path_append(&r->path, lnv_str_from_cstr(DT_REPORT_NAME));
    if (res == LNV_OK) res = lnv_strbuf_append_cstr(&old, dir);
    if (res == LNV_OK) res = lnv_file_path_append(&old, lnv_str_from_cstr(DT_REPORT_OLD_NAME));
    if (res == LNV_OK && lnv_fs_read_all(lnv_native_file_system(), lnv_strbuf_cstr(&r->path), allocator, 64u * 1024u * 1024u, &text, &len) == LNV_OK) {
        uint32_t runs = 0u;
        dt_report_scan((const char *)text, len, &runs, &r->broke_off);
        r->run = runs + 1u;
        lnv_free(allocator, text, len + 1u, 1u);
        /* One old file is enough; the number of the run begins again. */
        if (len > DT_REPORT_MAX_BYTES && lnv_fs_rename(lnv_strbuf_cstr(&r->path), lnv_strbuf_cstr(&old), LNV_FS_REPLACE) == LNV_OK) r->run = 1u;
    }
    lnv_strbuf_destroy(&old);
    if (res != LNV_OK) return res;
    r->file = dt_open_append(lnv_strbuf_cstr(&r->path));
    if (r->file == NULL) return LNV_ERR_IO;
    if (lnv_date_time_now(&now) == LNV_OK) (void)lnv_date_time_to_iso(now, LNV_DATE_PARTS_DATE | LNV_DATE_PARTS_TIME | LNV_DATE_PARTS_SECONDS, when, sizeof(when), &when_len);
    if (fprintf(r->file, "%s" DT_RUN_BEGINS "%u 次打开 %s ====\n", r->run > 1u ? "\n" : "", r->run, when) < 0) return LNV_ERR_IO;
    if (r->broke_off) dt_report_line(r, "上一次在前台时中断了，没有正常结束");
    return LNV_OK;
}

void dt_report_close(DtReport *r)
{
    if (r->file != NULL) (void)fclose(r->file);
    r->file = NULL;
    if (r->allocator != NULL) lnv_strbuf_destroy(&r->path);
    r->allocator = NULL;
}

/* ==== What is nobody's business =============================================================== */

static char g_hidden[8][256];
static uint32_t g_hidden_count;

void dt_report_hide(const char *name)
{
    uint32_t at;
    if (name == NULL || name[0] == '\0' || strlen(name) >= sizeof(g_hidden[0]) || g_hidden_count >= LNV_ARRAY_COUNT(g_hidden)) return;
    /* The longest one first: "Mac mini" is in "Bobby's Mac mini", and that would not be found any more. */
    for (at = g_hidden_count; at > 0u && strlen(g_hidden[at - 1u]) < strlen(name); --at) memcpy(g_hidden[at], g_hidden[at - 1u], sizeof(g_hidden[0]));
    memcpy(g_hidden[at], name, strlen(name) + 1u);
    g_hidden_count += 1u;
}

static char dt_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static bool dt_in_word(char c) { return (dt_lower(c) >= 'a' && dt_lower(c) <= 'z') || (c >= '0' && c <= '9'); }

/* `word` is at `at`, and not in the middle of a longer one: "mac" is not in "macOS". */
static bool dt_word_at(const char *text, size_t at, const char *word, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) if (dt_lower(text[at + i]) != dt_lower(word[i])) return false;      /* also at the end of `text` */
    return !(at > 0u && dt_in_word(text[at - 1u]) && dt_in_word(word[0])) && !(dt_in_word(text[at + len]) && dt_in_word(word[len - 1u]));
}

static size_t dt_cover(char *text, size_t at, size_t len)
{
    const size_t stars = len < 3u ? len : 3u;
    memset(text + at, '*', stars);
    memmove(text + at + stars, text + at + len, strlen(text + at + len) + 1u);
    return at + stars;
}

void dt_report_clean(char *text)
{
    static const char *const roots[] = {"/Users/", "/home/", "/Volumes/", "/private/", "/var/folders/", "\\Users\\"};
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(roots); ++i) {
        char *at = strstr(text, roots[i]);
        if (at != NULL) (void)dt_cover(text, (size_t)(at - text), strlen(at));       /* a name can have spaces in it: all the rest */
    }
    for (i = 0u; i < g_hidden_count; ++i) {
        const size_t len = strlen(g_hidden[i]);
        size_t at = 0u;
        while (text[at] != '\0') at = dt_word_at(text, at, g_hidden[i], len) ? dt_cover(text, at, len) : at + 1u;
    }
}

#define DT_LINE_BYTES 400u

void dt_report_line(DtReport *r, const char *format, ...)
{
    char line[1100];
    int n;
    size_t len, i;
    va_list args;
    if (r->file == NULL) return;
    n = snprintf(line, sizeof(line), "%9.3f  ", (double)(lnv_time_now_ns() - r->begin_ns) / 1e9);
    if (n < 0 || n >= 40) return;
    va_start(args, format);
    if (vsnprintf(line + n, sizeof(line) - (size_t)n, format, args) < 0) line[n] = '\0';
    va_end(args);
    dt_report_clean(line + n);                                /* before it is cut: half a name is still one */
    len = strlen(line);
    if (len > (size_t)n + DT_LINE_BYTES) {
        len = (size_t)n + DT_LINE_BYTES;
        /* Not in the middle of a letter. */
        while (len > (size_t)n && ((unsigned char)line[len] & 0xC0u) == 0x80u) --len;
    }
    for (i = (size_t)n; i < len; ++i) {
        if (line[i] == '\n' || line[i] == '\r') line[i] = ' ';
    }
    line[len] = '\n';
    (void)fwrite(line, 1u, len + 1u, r->file);
}

bool dt_report_asked(const char *dir)
{
    LnvStrBuf path;
    bool asked;
    lnv_strbuf_init(&path, lnv_default_allocator());
    asked = lnv_strbuf_appendf(&path, "%s/%s", dir, DT_REPORT_ASK_NAME) == LNV_OK && lnv_fs_remove(lnv_strbuf_cstr(&path)) == LNV_OK;
    lnv_strbuf_destroy(&path);
    return asked;
}

void dt_report_mark(DtReport *r, DtMark mark)
{
    if (mark <= DT_MARK_END) dt_report_line(r, "%s", k_mark[mark]);
}

/* ==== Frames ================================================================================== */

void dt_frames_begin(DtFrames *f, uint32_t max_fps)
{
    memset(f, 0, sizeof(*f));
    f->period_ns = max_fps > 0u ? 1000000000 / (int64_t)max_fps : 0;
}

void dt_frames_add(DtFrames *f, int64_t shown_ns)
{
    const int64_t took = shown_ns - f->last_ns;
    if (f->begin_ns == 0) {
        f->begin_ns = f->last_ns = shown_ns;
        return;
    }
    if (took <= 0) return;             /* the same frame told twice, or late news of an older one */
    f->last_ns = shown_ns;
    if (shown_ns - f->begin_ns < DT_FRAMES_WARM_UP_NS) return;
    f->count += 1u;
    f->sum_ns += took;
    if (took > f->worst_ns) f->worst_ns = took;
    if (f->period_ns > 0 && took * 2 >= f->period_ns * 3) f->late += 1u;
}

void dt_frames_lag(DtFrames *f, int64_t taken_ns)
{
    const int64_t lag = f->last_ns - taken_ns;
    if (f->count == 0u || taken_ns <= 0 || lag <= 0) return;
    f->lagged += 1u;
    f->lag_ns += lag;
    if (lag > f->worst_lag_ns) f->worst_lag_ns = lag;
}

float dt_frames_per_second(const DtFrames *f)
{
    return f->sum_ns > 0 ? (float)((double)f->count * 1e9 / (double)f->sum_ns) : 0.0f;
}

bool dt_frames_full_speed(const DtFrames *f)
{
    return f->period_ns > 0 && f->count > 0u && (double)f->sum_ns <= (double)f->period_ns * (double)f->count * 1.03;
}

bool dt_frames_at(const DtFrames *f, float hz)
{
    return hz > 0.0f && f->count > 0u && (double)f->sum_ns * (double)hz <= (double)f->count * 1e9 * 1.03;
}

/* ==== Fingers ================================================================================= */

static DtFinger *dt_finger_of(DtFingers *f, uint64_t id)
{
    uint32_t i;
    for (i = 0u; i < DT_FINGERS; ++i) {
        if (f->finger[i].down && f->finger[i].id == id) return &f->finger[i];
    }
    return NULL;
}

static uint32_t dt_finger_put(DtFingers *f, DtFinger *finger, LnvVec2 at)
{
    finger->trail[finger->next] = at;
    finger->next = (finger->next + 1u) % DT_TRAIL;
    if (finger->count < DT_TRAIL) finger->count += 1u;
    f->events += 1u;
    return (uint32_t)(finger - f->finger) + 1u;
}

uint32_t dt_fingers_down(DtFingers *f, uint64_t id, LnvVec2 at)
{
    uint32_t i;
    DtFinger *finger = dt_finger_of(f, id);    /* its end was lost: it begins again under its number */
    for (i = 0u; i < DT_FINGERS && finger == NULL; ++i) {
        if (!f->finger[i].down) finger = &f->finger[i];
    }
    if (finger == NULL) return 0u;
    if (!finger->down) f->down += 1u;
    if (f->down > f->most) f->most = f->down;
    finger->id = id;
    finger->down = true;
    finger->count = finger->next = 0u;
    return dt_finger_put(f, finger, at);
}

uint32_t dt_fingers_move(DtFingers *f, uint64_t id, LnvVec2 at)
{
    DtFinger *finger = dt_finger_of(f, id);
    return finger != NULL ? dt_finger_put(f, finger, at) : 0u;
}

uint32_t dt_fingers_up(DtFingers *f, uint64_t id, bool cancelled)
{
    DtFinger *finger = dt_finger_of(f, id);
    if (finger == NULL) return 0u;
    finger->down = false;                      /* its trail stays until the number is used again */
    f->down -= 1u;
    if (cancelled) f->cancelled += 1u;
    return (uint32_t)(finger - f->finger) + 1u;
}

LnvVec2 dt_finger_place(const DtFinger *finger, uint32_t index)
{
    return finger->trail[(finger->next + DT_TRAIL - finger->count + index) % DT_TRAIL];
}
