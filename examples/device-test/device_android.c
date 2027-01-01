/*
 * The device-test on Android: see device.h. What the system is asked for is done in Java, in SystemSide.java.
 * SPDX-License-Identifier: MIT
 */
#include "device.h"

#include "lunivect/platform_android.h"

#include <game-activity/GameActivity.h>

#include <android/api-level.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

/* ==== Asking Java ============================================================================= */

static GameActivity *g_activity;             /* of this run */
static jmethodID g_ask;
static char g_arguments[512];

/* `what` with `text` and `at`; `out` gets the answer, or is NULL. */
static LnvResult dt_ask(const char *what, const char *text, const float *at, uint32_t count, LnvStrBuf *out)
{
    static const LnvResult how[] = {LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_PRECONDITION, LNV_ERR_NOT_FOUND, LNV_ERR_IO};   /* as in SystemSide */
    static const float nothing[2];
    JavaVM *vm = g_activity != NULL ? g_activity->vm : NULL;
    JNIEnv *env = NULL;
    LnvResult r = LNV_ERR_IO;
    bool mine = false;
    if (vm == NULL || g_ask == NULL) return LNV_ERR_UNSUPPORTED;
    if (at == NULL) {
        at = nothing;
        count = 2u;
    }
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return LNV_ERR_IO;
        mine = true;
    }
    if ((*env)->PushLocalFrame(env, 8) == 0) {
        const size_t n = strlen(text);
        jstring jwhat = (*env)->NewStringUTF(env, what);
        jbyteArray jtext = (*env)->NewByteArray(env, (jsize)n);
        jfloatArray jat = (*env)->NewFloatArray(env, (jsize)count);
        jbyteArray answer = NULL;
        if (jwhat != NULL && jtext != NULL && jat != NULL) {
            (*env)->SetByteArrayRegion(env, jtext, 0, (jsize)n, (const jbyte *)text);
            (*env)->SetFloatArrayRegion(env, jat, 0, (jsize)count, at);
            answer = (jbyteArray)(*env)->CallObjectMethod(env, g_activity->javaGameActivity, g_ask, jwhat, jtext, jat);
        }
        if (!(*env)->ExceptionCheck(env) && answer != NULL) {
            const jsize size = (*env)->GetArrayLength(env, answer);
            jbyte *all = size > 0 ? (*env)->GetByteArrayElements(env, answer, NULL) : NULL;
            if (all != NULL) {
                if (all[0] >= 0 && (size_t)all[0] < LNV_ARRAY_COUNT(how)) r = how[all[0]];
                if (r == LNV_OK && out != NULL && size > 1) r = lnv_strbuf_append(out, lnv_str_make((const char *)all + 1, (size_t)size - 1u));
                (*env)->ReleaseByteArrayElements(env, answer, all, JNI_ABORT);
            }
        }
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionDescribe(env);
            (*env)->ExceptionClear(env);
        }
        (void)(*env)->PopLocalFrame(env, NULL);
    }
    if (mine) (void)(*vm)->DetachCurrentThread(vm);
    return r;
}

/* ==== What it is ============================================================================== */

/* The next line of `s`, and `s` is behind it. */
static void dt_line(const char **s, char *out, size_t cap)
{
    const char *end = strchr(*s, '\n');
    const size_t n = end != NULL ? (size_t)(end - *s) : strlen(*s);
    if (snprintf(out, cap, "%.*s", (int)(n < cap ? n : cap - 1u), *s) < 0) out[0] = '\0';
    *s += end != NULL ? n + 1u : n;
}

void dt_device_read(DtDevice *out)
{
    LnvStrBuf all;
    const char *s;
    char *end = NULL;
    memset(out, 0, sizeof(*out));
    lnv_strbuf_init(&all, lnv_default_allocator());
    if (dt_ask("read", "", NULL, 0u, &all) == LNV_OK) {
        s = lnv_strbuf_cstr(&all);
        dt_line(&s, out->model, sizeof(out->model));
        dt_line(&s, out->system, sizeof(out->system));
        dt_line(&s, out->gamut, sizeof(out->gamut));
        dt_line(&s, out->build, sizeof(out->build));
        dt_line(&s, out->heat, sizeof(out->heat));
        out->pixel_w = (uint32_t)strtoul(s, &end, 10);
        out->pixel_h = (uint32_t)strtoul(end, &end, 10);
        out->scale = strtof(end, &end);
        out->max_fps = (uint32_t)strtoul(end, &end, 10);
        out->low_power = strtoul(end, &end, 10) != 0u;
        out->hot = strtoul(end, &end, 10) != 0u;
        out->simulated = strtoul(end, &end, 10) != 0u;
    }
    lnv_strbuf_destroy(&all);
}

/* The window's own numbers say it here: who waits for whom is in LnvFrameStats, and a swapchain has as many images as the system gives. */
LnvResult dt_device_pace_begin(const LnvPlatformWindow *window, uint32_t drawables)
{
    LNV_UNUSED(window);
    LNV_UNUSED(drawables);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_pace(const LnvPlatformWindow *window, DtPace *out)
{
    LNV_UNUSED(window);
    memset(out, 0, sizeof(*out));
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_documents(LnvStrBuf *out) { return dt_ask("folder", "", NULL, 0u, out); }

LnvResult dt_device_share(const LnvPlatformWindow *window, const char *path)
{
    LNV_UNUSED(window);
    return dt_ask("share", path, NULL, 0u, NULL);
}

/* ==== When it crashes ========================================================================= */

static int g_crash_fd = -1;
static uintptr_t g_base;                     /* where this library is: `llvm-addr2line -e liblnv_device_test.so <address>` names what is in it */
static const int k_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGTRAP, SIGFPE, SIGSYS};
static struct sigaction g_before[LNV_ARRAY_COUNT(k_signals)];

static void dt_put(const char *text) { (void)!write(g_crash_fd, text, strlen(text)); }

static _Unwind_Reason_Code dt_put_frame(struct _Unwind_Context *at, void *left)
{
    char text[24];
    uint32_t i = sizeof(text) - 1u;
    uintptr_t v = (uintptr_t)_Unwind_GetIP(at) - g_base;
    text[i] = '\0';
    do {
        text[--i] = "0123456789abcdef"[v & 15u];
        v >>= 4u;
    } while (v != 0u);
    dt_put(" 0x");
    dt_put(text + i);
    return --*(int *)left > 0 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

/* Only write(): the program is broken. Afterwards the system writes its own report, as if nobody had looked. */
static void dt_on_signal(int number, siginfo_t *info, void *context)
{
    int left = 40;
    size_t i;
    char digits[3];
    LNV_UNUSED(info);
    LNV_UNUSED(context);
    digits[0] = (char)('0' + number / 10 % 10);
    digits[1] = (char)('0' + number % 10);
    digits[2] = '\0';
    dt_put("\n崩溃：信号 ");
    dt_put(digits);
    (void)_Unwind_Backtrace(dt_put_frame, &left);
    dt_put("\n");
    for (i = 0u; i < LNV_ARRAY_COUNT(k_signals); ++i) {
        if (k_signals[i] == number) (void)sigaction(number, &g_before[i], NULL);
    }
    (void)raise(number);
}

void dt_device_catch_crashes(const char *path)
{
    struct sigaction a;
    Dl_info here;
    size_t i;
    g_crash_fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (g_crash_fd < 0) return;
    if (dladdr((const void *)&g_base, &here) != 0) g_base = (uintptr_t)here.dli_fbase;
    memset(&a, 0, sizeof(a));
    a.sa_sigaction = dt_on_signal;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;    /* every thread has another stack for this already */
    (void)sigemptyset(&a.sa_mask);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_signals); ++i) (void)sigaction(k_signals[i], &a, &g_before[i]);
}

/* ==== What the user sees ====================================================================== */

/* The program is not on the thread that the system calls back on; main.c has a timer of its own for this. */
bool dt_device_after(uint32_t ms, void (*fn)(void *user), void *user)
{
    LNV_UNUSED(ms);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    return false;
}

void dt_device_words(const LnvPlatformWindow *window, const char *text)
{
    LNV_UNUSED(window);
    (void)dt_ask("words", text != NULL ? text : "", NULL, 0u, NULL);
}

bool dt_plain_main(int argc, char **argv)
{
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    return false;
}

/* ==== For --self-test ========================================================================= */

LnvResult dt_device_turn(const LnvPlatformWindow *window, bool landscape)
{
    const float at[2] = {landscape ? 1.0f : 0.0f, 0.0f};
    LNV_UNUSED(window);
    return dt_ask("turn", "", at, 2u, NULL);
}

bool dt_device_turn_refused(void) { return false; }

LnvResult dt_device_touch(const LnvPlatformWindow *window, uint32_t what, const LnvVec2 *at, uint32_t count)
{
    float all[1u + 2u * DT_TOUCHES];
    uint32_t i;
    LNV_UNUSED(window);
    if (count == 0u || count > DT_TOUCHES) return LNV_ERR_UNSUPPORTED;
    all[0] = (float)what;
    for (i = 0u; i < count; ++i) {
        all[1u + 2u * i] = at[i].x;
        all[2u + 2u * i] = at[i].y;
    }
    return dt_ask("touch", "", all, 1u + 2u * count, NULL);
}

LnvResult dt_device_type(DtTypeWhat what, const char *text, LnvVec2 at)
{
    static const char *const k_what[] = {"insert", "mark", "unmark", "delete", "press-delete", "replace", "select"};
    float range[2];
    if ((size_t)what >= LNV_ARRAY_COUNT(k_what)) return LNV_ERR_UNSUPPORTED;       /* a keyboard moves the caret with the arrow keys here */
    range[0] = at.x;
    range[1] = at.y;
    return dt_ask(k_what[what], text, range, 2u, NULL);
}

/* selected from, to; composed from, to (-1: nothing); then the text */
static LnvResult dt_typed(LnvStrBuf *text, long out[4])
{
    LnvStrBuf all;
    LnvResult r;
    lnv_strbuf_init(&all, lnv_default_allocator());
    r = dt_ask("typed", "", NULL, 0u, &all);
    if (r == LNV_OK) {
        const char *s = lnv_strbuf_cstr(&all);
        char *end = NULL;
        uint32_t i;
        for (i = 0u; i < 4u; ++i) {
            out[i] = strtol(s, &end, 10);
            s = end;
        }
        if (text != NULL && *s == '\n') r = lnv_strbuf_append_cstr(text, s + 1);
    }
    lnv_strbuf_destroy(&all);
    return r;
}

LnvResult dt_device_typed(LnvStrBuf *out)
{
    long at[4];
    return dt_typed(out, at);
}

bool dt_device_takes_locale(void) { return android_get_device_api_level() >= 33; }
bool dt_device_keeps_typed(void) { return true; }

LnvResult dt_device_typed_selection(uint32_t *from, uint32_t *to)
{
    long at[4];
    const LnvResult r = dt_typed(NULL, at);
    if (r != LNV_OK) return r;
    *from = (uint32_t)at[0];
    *to = (uint32_t)at[1];
    return LNV_OK;
}

LnvResult dt_device_typed_marked(uint32_t *from, uint32_t *to)
{
    long at[4];
    const LnvResult r = dt_typed(NULL, at);
    if (r != LNV_OK) return r;
    if (at[2] < 0) return LNV_ERR_NOT_FOUND;
    *from = (uint32_t)at[2];
    *to = (uint32_t)at[3];
    return LNV_OK;
}

LnvResult dt_device_plain_begin(const LnvPlatformWindow *window)
{
    LNV_UNUSED(window);
    return dt_ask("plain", "", NULL, 0u, NULL);
}

LnvResult dt_device_plain_set(const char *text) { return dt_ask("plain-set", text, NULL, 0u, NULL); }

void dt_device_plain_end(void) { (void)dt_ask("plain-end", "", NULL, 0u, NULL); }

/* The system's loop is on another thread, and does what it was asked for while the program goes on. */
bool dt_device_later(void (*fn)(void *user), void *user)
{
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    return false;
}

/* Asked in every frame, and it changes when somebody goes to the settings. */
bool dt_device_listens(void)
{
    static int64_t again_ns;
    static bool on;
    const int64_t now = lnv_time_now_ns();
    if (now >= again_ns) {
        on = dt_ask("listens", "", NULL, 0u, NULL) == LNV_OK;
        again_ns = now + 500000000LL;
    }
    return on;
}

LnvResult dt_device_hear(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless)
{
    LNV_UNUSED(window);
    LNV_UNUSED(what);
    LNV_UNUSED(name);
    LNV_UNUSED(out_places);
    LNV_UNUSED(out_nameless);
    return LNV_ERR_UNSUPPORTED;
}

bool dt_device_picking(const LnvPlatformWindow *window)
{
    LNV_UNUSED(window);
    return dt_ask("picking", "", NULL, 0u, NULL) == LNV_OK;
}

void dt_device_pick_next(const char *path)
{
    (void)dt_ask("pick", path != NULL ? path : "", NULL, 0u, NULL);
}

LnvResult dt_device_pick(const LnvPlatformWindow *window, const char *path)
{
    LNV_UNUSED(window);
    LNV_UNUSED(path);
    return LNV_OK;                                 /* it has been: dt_device_pick_next */
}

LnvResult dt_device_open_with(const char *path)
{
    return dt_ask("open-with", path, NULL, 0u, NULL);
}

const char *dt_device_slow_file(uint32_t *out_size)
{
    *out_size = 100000u;
    return "content://org.lunivect.devicetest.slow/100000";
}

LnvResult dt_device_sound(uint32_t what)
{
    static const char *const said[7] = {"call", "call-over", "unplug", "player", "voice", "pause", "play"};
    return what < 7u ? dt_ask("sound", said[what], NULL, 0u, NULL) : LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_playing(LnvStrBuf *out_title, bool *moves)
{
    LnvResult r = dt_ask("playing", "", NULL, 0u, out_title);          /* '+' if it moves, and the title */
    *moves = r == LNV_OK && out_title->len != 0u && out_title->data[0] == '+';
    if (r == LNV_OK && out_title->len != 0u) {
        memmove(out_title->data, out_title->data + 1, out_title->len);
        out_title->len -= 1u;
    }
    return r;
}

/* ==== The entry =============================================================================== */

JNIEXPORT void JNICALL Java_org_lunivect_devicetest_DeviceTestActivity_nativeStart(JNIEnv *env, jclass cls, jbyteArray arguments);
JNIEXPORT void JNICALL Java_org_lunivect_devicetest_DeviceTestActivity_nativeStart(JNIEnv *env, jclass cls, jbyteArray arguments)
{
    const jsize n = (*env)->GetArrayLength(env, arguments);
    const jsize most = (jsize)sizeof(g_arguments) - 1;
    memset(g_arguments, 0, sizeof(g_arguments));
    (*env)->GetByteArrayRegion(env, arguments, 0, n < most ? n : most, (jbyte *)g_arguments);
    g_ask = (*env)->GetMethodID(env, cls, "ask", "(Ljava/lang/String;[B[F)[B");
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    static char name[] = "device-test";
    char *argv[16];
    char *s = g_arguments;
    int argc = 1;
    LNV_UNUSED(saved_state);
    LNV_UNUSED(saved_state_size);
    g_activity = (GameActivity *)game_activity;
    argv[0] = name;
    while (*s != '\0' && argc < (int)LNV_ARRAY_COUNT(argv)) {
        while (*s == ' ') *s++ = '\0';
        if (*s == '\0') break;
        if (*s == '\'') {                                      /* what is measured has spaces in it: --bench '--scene table --seconds 6' */
            argv[argc++] = ++s;
            while (*s != '\0' && *s != '\'') ++s;
            if (*s != '\0') *s++ = '\0';
        } else {
            argv[argc++] = s;
            while (*s != '\0' && *s != ' ') ++s;
        }
    }
    (void)dt_main(argc, argv);
}
