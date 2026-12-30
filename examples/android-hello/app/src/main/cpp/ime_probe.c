/* See ime_probe.h. The functions for Java are called on the probe's own thread and wait for the thread of the interface. */
#include "ime_probe.h"

#include "lunivect/platform.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { FIELD, AREA, PASSWORD, TEN, CONTROLS };              /* as in ImeProbe.java */
typedef enum AskKind { ASK_FOCUS, ASK_SET, ASK_GET } AskKind;

typedef struct Ask {
    AskKind kind;
    int which;
    const char *set;
    char *text;                                             /* out, malloc-owned */
    size_t len;
    LnvTextRange selection;
    LnvResult result;
    bool done;
} Ask;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t changed;
    bool on;
    LnvUi *ui;
    LnvNode node[CONTROLS];
    bool open_plain;                                        /* the window is to take text without a mirror */
    char heard[256], composed[256];
} g_probe = {.mu = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};

static bool probe_on_(void)
{
    bool on;
    pthread_mutex_lock(&g_probe.mu);
    on = g_probe.on;
    pthread_mutex_unlock(&g_probe.mu);
    return on;
}

void ime_probe_controls(LnvUi *ui, LnvNode column, LnvNode field, LnvNode area)
{
    LnvNode password, ten;
    if (!probe_on_()) return;
    if (lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &password) != LNV_OK || lnv_node_set_bool(ui, password, LNV_PROP_PASSWORD, true) != LNV_OK ||
        lnv_node_append(ui, column, password) != LNV_OK || lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &ten) != LNV_OK ||
        lnv_node_set_int(ui, ten, LNV_PROP_MAX_LENGTH, 10) != LNV_OK || lnv_node_append(ui, column, ten) != LNV_OK) {
        return;                                             /* ImeProbe.java says that there is no interface */
    }
    pthread_mutex_lock(&g_probe.mu);
    g_probe.ui = ui;
    g_probe.node[FIELD] = field;
    g_probe.node[AREA] = area;
    g_probe.node[PASSWORD] = password;
    g_probe.node[TEN] = ten;
    pthread_mutex_unlock(&g_probe.mu);
}

static void append_(char *to, size_t cap, const char *text)
{
    const size_t have = strlen(to), more = strlen(text);
    if (more < cap - have) memcpy(to + have, text, more + 1u);
}

void ime_probe_event(const LnvEvent *event)
{
    if (event->type != LNV_EVENT_TEXT_EDITING && event->type != LNV_EVENT_TEXT_INPUT) return;
    pthread_mutex_lock(&g_probe.mu);
    if (event->type == LNV_EVENT_TEXT_EDITING) {
        g_probe.composed[0] = '\0';
        append_(g_probe.composed, sizeof(g_probe.composed), event->u.editing.text);
    } else {
        append_(g_probe.heard, sizeof(g_probe.heard), event->u.text.text);
    }
    pthread_mutex_unlock(&g_probe.mu);
}

void ime_probe_frame(LnvWindow *window)
{
    bool open;
    pthread_mutex_lock(&g_probe.mu);
    open = g_probe.open_plain;
    g_probe.open_plain = false;
    pthread_mutex_unlock(&g_probe.mu);
    if (open) (void)lnv_platform_window_set_text_input(lnv_window_platform(window), true, lnv_rect(40.0f, 250.0f, 2.0f, 24.0f));
}

static LnvResult get_(LnvUi *ui, LnvNode node, bool area, Ask *ask)
{
    LnvValue v;
    LnvResult r;
    if (area) {
        size_t total = 0u;
        r = lnv_text_area_byte_length(ui, node, &total);
        if (r != LNV_OK) return r;
        ask->text = (char *)malloc(total + 1u);
        if (ask->text == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r = lnv_text_area_get_text(ui, node, 0u, ask->text, total + 1u, &ask->len);
        return r != LNV_OK ? r : lnv_text_area_get_selection(ui, node, &ask->selection);
    }
    memset(&v, 0, sizeof(v));
    r = lnv_node_get(ui, node, LNV_PROP_TEXT, &v);
    if (r != LNV_OK) return r;
    if (v.type == LNV_VALUE_STRING && v.u.str.len != 0u) {
        ask->text = (char *)malloc(v.u.str.len);
        if (ask->text == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(ask->text, v.u.str.ptr, v.u.str.len);
        ask->len = v.u.str.len;
    }
    return lnv_text_field_get_selection(ui, node, &ask->selection);
}

static void task_(LnvUi *ui, void *user)
{
    Ask *ask = (Ask *)user;
    const LnvNode node = g_probe.node[ask->which];          /* does not change any more */
    const bool area = ask->which == AREA;
    LnvResult r;
    if (ask->kind == ASK_FOCUS) r = lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM);
    else if (ask->kind == ASK_GET) r = get_(ui, node, area, ask);
    else r = area ? lnv_text_area_set_text(ui, node, ask->set, strlen(ask->set)) : lnv_node_set_string(ui, node, LNV_PROP_TEXT, ask->set);
    pthread_mutex_lock(&g_probe.mu);
    ask->result = r;
    ask->done = true;
    pthread_cond_broadcast(&g_probe.changed);
    pthread_mutex_unlock(&g_probe.mu);
}

static bool ask_(Ask *ask)
{
    LnvUi *ui;
    pthread_mutex_lock(&g_probe.mu);
    ui = g_probe.ui;
    pthread_mutex_unlock(&g_probe.mu);
    if (ui == NULL || ask->which < 0 || ask->which >= CONTROLS || lnv_ui_post(ui, task_, ask) != LNV_OK) return false;
    pthread_mutex_lock(&g_probe.mu);
    while (!ask->done) pthread_cond_wait(&g_probe.changed, &g_probe.mu);
    pthread_mutex_unlock(&g_probe.mu);
    return ask->result == LNV_OK;
}

JNIEXPORT void JNICALL Java_org_lunivect_hello_ImeProbe_enable(JNIEnv *env, jclass cls)
{
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    pthread_mutex_lock(&g_probe.mu);
    g_probe.on = true;
    pthread_mutex_unlock(&g_probe.mu);
}

JNIEXPORT jboolean JNICALL Java_org_lunivect_hello_ImeProbe_focus(JNIEnv *env, jclass cls, jint which)
{
    Ask ask = {.kind = ASK_FOCUS, .which = which};
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    return ask_(&ask) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_org_lunivect_hello_ImeProbe_set(JNIEnv *env, jclass cls, jint which, jbyteArray utf8)
{
    Ask ask = {.kind = ASK_SET, .which = which};
    const jsize n = (*env)->GetArrayLength(env, utf8);
    char *text = (char *)malloc((size_t)n + 1u);
    bool ok;
    LNV_UNUSED(cls);
    if (text == NULL) return JNI_FALSE;
    (*env)->GetByteArrayRegion(env, utf8, 0, n, (jbyte *)text);
    text[n] = '\0';
    ask.set = text;
    ok = ask_(&ask);
    free(text);
    return ok ? JNI_TRUE : JNI_FALSE;
}

/* The text in UTF-8; in `selection` where it begins and ends, in bytes. NULL: it could not be read. */
JNIEXPORT jbyteArray JNICALL Java_org_lunivect_hello_ImeProbe_get(JNIEnv *env, jclass cls, jint which, jintArray selection)
{
    Ask ask = {.kind = ASK_GET, .which = which};
    jbyteArray out = NULL;
    LNV_UNUSED(cls);
    if (ask_(&ask)) {
        const jint s[2] = {(jint)ask.selection.start_byte, (jint)ask.selection.end_byte};
        (*env)->SetIntArrayRegion(env, selection, 0, 2, s);
        out = (*env)->NewByteArray(env, (jsize)ask.len);
        if (out != NULL && ask.len != 0u) (*env)->SetByteArrayRegion(env, out, 0, (jsize)ask.len, (const jbyte *)ask.text);
    }
    free(ask.text);
    return out;
}

JNIEXPORT void JNICALL Java_org_lunivect_hello_ImeProbe_openPlain(JNIEnv *env, jclass cls)
{
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    pthread_mutex_lock(&g_probe.mu);
    g_probe.open_plain = true;
    pthread_mutex_unlock(&g_probe.mu);
}

JNIEXPORT jbyteArray JNICALL Java_org_lunivect_hello_ImeProbe_heard(JNIEnv *env, jclass cls, jboolean composed)
{
    char text[sizeof(g_probe.heard)];
    jbyteArray out;
    jsize n;
    LNV_UNUSED(cls);
    pthread_mutex_lock(&g_probe.mu);
    memcpy(text, composed ? g_probe.composed : g_probe.heard, sizeof(text));
    pthread_mutex_unlock(&g_probe.mu);
    n = (jsize)strlen(text);
    out = (*env)->NewByteArray(env, n);
    if (out != NULL) (*env)->SetByteArrayRegion(env, out, 0, n, (const jbyte *)text);
    return out;
}
