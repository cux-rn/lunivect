/*
 * Lunivect App - TalkBack, Switch Access and Voice Access on Android (RFC-0059 §3), with org.lunivect.app.LnvAccessibility.
 *
 * The system asks on the main thread of Java, which must not wait for the UI. So it is asked about a copy: a11y_shot.c puts everything in one
 * block after an update, and Java keeps that until the next one. What the system wants to have done goes the other way, as a task of the UI.
 * As long as no service is on there is no block, no observer, and no call from here into Java.
 * SPDX-License-Identifier: MIT
 */
#include "a11y_bridge.h"

#if defined(__ANDROID__)

#include "a11y_shot.h"
#include "../core/android_java.h"
#include "../platform/android_parts.h"

#include <pthread.h>
#include <string.h>

/* Something that the service wants, on its way to the UI. */
typedef struct AaAsk_ {
    struct AaAsk_ *next;
    size_t size;                               /* of all of it: the text is behind it */
    LnvA11yAsk_ ask;
} AaAsk_;

struct LnvA11yBridge_ {
    const LnvAllocator *allocator;
    LnvUi *ui;
    LnvA11yHost_ host;
    jlong token;                               /* this one, for Java and for the tasks */
    jclass java;                               /* kept by g_aa_java_ */
    LnvA11yShots_ shots;
    float scale;
    bool later;                                /* Java comes back by itself */
    /* With g_aa_mu_: */
    AaAsk_ *first, *last;
    uint32_t waiting;
    bool on, posted;
    bool finger;                               /* it is at x, y, and nobody has said yet what is there */
    float x, y;
    int32_t touch;
};

#define AA_WAITING_MAX_ 256u                   /* the UI does not answer: more of it is of no use */
#define AA_TEXT_MAX_ (1024u * 1024u)

static pthread_mutex_t g_aa_mu_ = PTHREAD_MUTEX_INITIALIZER;
static LnvA11yBridge_ *g_aa_;                  /* there is one window */
static jlong g_aa_last_;
static jclass g_aa_java_;
static bool g_aa_absent_;                      /* the program does not have the class: nobody looks again */

/* ==== What Java says ========================================================================== */

static void aa_run_(LnvUi *ui, void *user);

/* With the lock. The UI is there as long as the bridge is. */
static void aa_post_(LnvA11yBridge_ *b)
{
    if (!b->posted) b->posted = lnv_ui_post(b->ui, aa_run_, (void *)(intptr_t)b->token) == LNV_OK;
}

static LnvA11yBridge_ *aa_lock_(jlong token)
{
    pthread_mutex_lock(&g_aa_mu_);
    if (g_aa_ != NULL && g_aa_->token == token) return g_aa_;
    pthread_mutex_unlock(&g_aa_mu_);
    return NULL;
}

static void JNICALL aa_on_(JNIEnv *env, jclass cls, jlong token, jboolean on)
{
    LnvA11yBridge_ *b = aa_lock_(token);
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    if (b == NULL) return;
    b->on = on != JNI_FALSE;
    aa_post_(b);
    pthread_mutex_unlock(&g_aa_mu_);
}

static void JNICALL aa_ask_(JNIEnv *env, jclass cls, jlong token, jint number, jint what, jint from, jint to, jfloat value, jbyteArray text)
{
    const jsize n = text != NULL ? LNV_JNI_(env)->GetArrayLength(env, text) : 0;
    LnvA11yBridge_ *b = aa_lock_(token);
    AaAsk_ *a = NULL;
    LNV_UNUSED(cls);
    if (b == NULL) return;
    if (b->waiting < AA_WAITING_MAX_ && (size_t)n <= AA_TEXT_MAX_) a = (AaAsk_ *)lnv_alloc(b->allocator, sizeof(*a) + (size_t)n, LNV_ALIGNOF(AaAsk_));
    if (a != NULL) {
        char *copy = (char *)(a + 1);
        memset(a, 0, sizeof(*a));
        a->size = sizeof(*a) + (size_t)n;
        if (n > 0) LNV_JNI_(env)->GetByteArrayRegion(env, text, 0, n, (jbyte *)copy);
        a->ask.number = (uint32_t)number;
        a->ask.what = what;
        a->ask.from = from;
        a->ask.to = to;
        a->ask.value = value;
        a->ask.text = copy;
        a->ask.text_len = (size_t)n;
        if (b->last != NULL) b->last->next = a;
        else b->first = a;
        b->last = a;
        b->waiting += 1u;
        aa_post_(b);
    }
    pthread_mutex_unlock(&g_aa_mu_);
}

/* Only the last place counts: a finger is faster than the UI. */
static void JNICALL aa_finger_(JNIEnv *env, jclass cls, jlong token, jfloat x, jfloat y, jint touch)
{
    LnvA11yBridge_ *b = aa_lock_(token);
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    if (b == NULL) return;
    b->finger = true;
    b->x = x;
    b->y = y;
    b->touch = touch;
    aa_post_(b);
    pthread_mutex_unlock(&g_aa_mu_);
}

/* It was asked to come back: the update that this brings looks at what has been waiting. */
static void JNICALL aa_again_(JNIEnv *env, jclass cls, jlong token)
{
    LnvA11yBridge_ *b = aa_lock_(token);
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    if (b == NULL) return;
    aa_post_(b);
    pthread_mutex_unlock(&g_aa_mu_);
}

/* ==== What Java is told ======================================================================= */

typedef struct AaJava_ {
    JNIEnv *env;
    bool joined;
} AaJava_;

static bool aa_enter_(AaJava_ *j)
{
    j->env = lnv_android_enter_(&j->joined);
    return j->env != NULL;
}

/* NULL without memory. */
static jbyteArray aa_bytes_(JNIEnv *env, const void *data, size_t size)
{
    jbyteArray a = size <= (size_t)INT32_MAX ? LNV_JNI_(env)->NewByteArray(env, (jsize)size) : NULL;
    if (a != NULL) LNV_JNI_(env)->SetByteArrayRegion(env, a, 0, (jsize)size, (const jbyte *)data);
    return a;
}

static jmethodID aa_fn_(JNIEnv *env, jclass java, const char *name, const char *signature)
{
    jmethodID m = LNV_JNI_(env)->GetStaticMethodID(env, java, name, signature);
    if (m == NULL) (void)lnv_android_threw_(env);          /* the class is not of this version */
    return m;
}

/* ==== On the thread of the UI ================================================================= */

/* A task of the UI. By number: the bridge may be gone by now. */
static void aa_run_(LnvUi *ui, void *user)
{
    LnvA11yBridge_ *b = aa_lock_((jlong)(intptr_t)user);
    AaAsk_ *a;
    LnvVec2 at;
    int32_t touch;
    bool on, finger;
    LNV_UNUSED(ui);
    if (b == NULL) return;
    a = b->first;
    b->first = b->last = NULL;
    b->waiting = 0u;
    b->posted = b->later = false;
    on = b->on;
    finger = b->finger && on;
    b->finger = false;
    at = lnv_vec2(b->x / b->scale, b->y / b->scale);
    touch = b->touch;
    pthread_mutex_unlock(&g_aa_mu_);

    if (on != b->shots.on) {
        lnv_a11y_shots_on_(&b->shots, on);
        LNV_LOG_INFOF(NULL, "app", "accessibility: a service is %s, %u copies of the window so far", on ? "on" : "off", (unsigned)b->shots.count);
    }
    while (a != NULL) {
        AaAsk_ *next = a->next;
        (void)lnv_a11y_shots_do_(&b->shots, &a->ask);
        lnv_free(b->allocator, a, a->size, LNV_ALIGNOF(AaAsk_));
        a = next;
    }
    if (finger && b->shots.on) {
        const uint32_t number = lnv_a11y_at_(&b->shots.tree, at);
        AaJava_ j;
        if (aa_enter_(&j)) {
            jmethodID m = aa_fn_(j.env, b->java, "under", "(JII)V");
            if (m != NULL) LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, b->java, m, b->token, (jint)number, (jint)touch);
            lnv_android_leave_(j.env, j.joined);
        }
    }
}

LnvA11yBridge_ *lnv_a11y_bridge_create_(LnvUi *ui, const LnvAllocator *allocator, void *view, const LnvA11yHost_ *host)
{
    static const JNINativeMethod k_say[4] = {
        {"nativeOn", "(JZ)V", (void *)(uintptr_t)aa_on_},
        {"nativeAsk", "(JIIIIF[B)V", (void *)(uintptr_t)aa_ask_},
        {"nativeFinger", "(JFFI)V", (void *)(uintptr_t)aa_finger_},
        {"nativeAgain", "(J)V", (void *)(uintptr_t)aa_again_},
    };
    jobject activity = lnv_and_activity_((LnvPlatform *)view, NULL);
    LnvA11yBridge_ *b;
    jclass java;
    AaJava_ j;
    if (activity == NULL || g_aa_absent_ || !aa_enter_(&j)) return NULL;
    if (g_aa_java_ == NULL) g_aa_java_ = lnv_android_class_(j.env, "org.lunivect.app.LnvAccessibility", k_say, 4);
    java = g_aa_java_;
    g_aa_absent_ = java == NULL;
    b = java != NULL ? (LnvA11yBridge_ *)lnv_alloc(allocator, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_)) : NULL;
    if (b != NULL) {
        jmethodID begin = aa_fn_(j.env, java, "begin", "(Landroid/app/Activity;J)V");
        memset(b, 0, sizeof(*b));
        b->allocator = allocator;
        b->ui = ui;
        b->host = *host;
        b->java = java;
        b->scale = 1.0f;
        lnv_a11y_shots_init_(&b->shots, ui, allocator);
        pthread_mutex_lock(&g_aa_mu_);
        b->token = ++g_aa_last_;
        g_aa_ = b;
        pthread_mutex_unlock(&g_aa_mu_);
        if (begin != NULL) LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, java, begin, activity, b->token);
    }
    lnv_android_leave_(j.env, j.joined);
    return b;
}

void lnv_a11y_bridge_destroy_(LnvA11yBridge_ *b)
{
    AaAsk_ *a;
    AaJava_ j;
    if (b == NULL) return;
    pthread_mutex_lock(&g_aa_mu_);
    if (g_aa_ == b) g_aa_ = NULL;
    pthread_mutex_unlock(&g_aa_mu_);                       /* from here on nobody of Java's finds it */
    if (aa_enter_(&j)) {
        jmethodID end = aa_fn_(j.env, b->java, "end", "(J)V");
        if (end != NULL) LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, b->java, end, b->token);
        lnv_android_leave_(j.env, j.joined);
    }
    for (a = b->first; a != NULL;) {
        AaAsk_ *next = a->next;
        lnv_free(b->allocator, a, a->size, LNV_ALIGNOF(AaAsk_));
        a = next;
    }
    lnv_a11y_shots_destroy_(&b->shots);
    lnv_free(b->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_));
}

void lnv_a11y_bridge_hold_(LnvA11yBridge_ *b) { LNV_UNUSED(b); }     /* Java has the last copy, whatever happens here */
void lnv_a11y_bridge_rest_(LnvA11yBridge_ *b) { LNV_UNUSED(b); }     /* there is nothing unless a service is on */

void lnv_a11y_bridge_update_(LnvA11yBridge_ *b, int64_t now_ns, float scale)
{
    LnvA11yTell_ tell;
    const char *say;
    bool now = false;
    AaJava_ j;
    if (b == NULL) return;
    if (scale > 0.0f) b->scale = scale;
    if (!b->shots.on) return;
    lnv_a11y_shots_update_(&b->shots, now_ns, b->scale, &tell);
    say = lnv_a11y_say_(&b->shots.tree, &now);
    if ((tell.what == 0u && say == NULL && (tell.again_ns == 0 || b->later)) || !aa_enter_(&j)) return;
    if (tell.what != 0u) {
        jmethodID m = aa_fn_(j.env, b->java, "put", "(J[BII)V");
        jbyteArray block = (tell.what & LNV_A11Y_TELL_BLOCK_) != 0u ? aa_bytes_(j.env, b->shots.block.data, b->shots.block.len) : NULL;
        if (m != NULL && !lnv_android_threw_(j.env)) LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, b->java, m, b->token, block, (jint)tell.what, (jint)tell.to);
        (void)lnv_android_threw_(j.env);
    }
    for (; say != NULL; say = lnv_a11y_say_(&b->shots.tree, &now)) {
        jmethodID m = aa_fn_(j.env, b->java, "say", "(J[BZ)V");
        jbyteArray text = aa_bytes_(j.env, say, strlen(say));
        if (m != NULL && text != NULL) LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, b->java, m, b->token, text, now ? JNI_TRUE : JNI_FALSE);
        (void)lnv_android_threw_(j.env);
        if (text != NULL) LNV_JNI_(j.env)->DeleteLocalRef(j.env, text);
    }
    if (tell.again_ns > 0 && !b->later) {
        jmethodID m = aa_fn_(j.env, b->java, "later", "(JI)V");
        if (m != NULL) {
            LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, b->java, m, b->token, (jint)(tell.again_ns / LNV_NS_PER_MS + 1));
            b->later = !lnv_android_threw_(j.env);
        }
    }
    lnv_android_leave_(j.env, j.joined);
}

#endif /* __ANDROID__ */
