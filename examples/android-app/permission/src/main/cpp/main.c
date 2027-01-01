/*
 * Asks the user for the microphone: how C and the Java of a program of one's own talk to each other. docs/guides/10-android-app.md goes
 * through it.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/platform_android.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <jni.h>

static JavaVM *g_vm;
static jobject g_activity;
static jmethodID g_allowed, g_ask;

/* MainActivity.nativeHello, on the main thread of Java. */
JNIEXPORT void JNICALL Java_org_lunivect_example_permission_MainActivity_nativeHello(JNIEnv *env, jobject activity)
{
    jclass c = (*env)->GetObjectClass(env, activity);
    (void)(*env)->GetJavaVM(env, &g_vm);
    if (g_activity != NULL) (*env)->DeleteGlobalRef(env, g_activity);
    g_activity = (*env)->NewGlobalRef(env, activity);
    g_allowed = (*env)->GetMethodID(env, c, "allowed", "()Z");
    g_ask = (*env)->GetMethodID(env, c, "ask", "()V");
}

/* Calls one of the two, on the thread of Lunivect. */
static bool call(jmethodID method, bool answers)
{
    JNIEnv *env = NULL;
    bool yes = false;
    if ((*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK && (*g_vm)->AttachCurrentThread(g_vm, &env, NULL) != JNI_OK) return false;
    if (answers) yes = (*env)->CallBooleanMethod(env, g_activity, method) == JNI_TRUE;
    else (*env)->CallVoidMethod(env, g_activity, method);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        return false;
    }
    return yes;
}

static LnvNode g_said;

static void show(LnvUi *ui)
{
    (void)lnv_node_set_string(ui, g_said, LNV_PROP_TEXT, call(g_allowed, true) ? "The microphone may be used." : "The microphone may not be used.");
}

static void on_ask(LnvUi *ui, LnvUiEvent *event, void *user)
{
    (void)ui;
    (void)event;
    (void)user;
    (void)call(g_ask, false);
}

/* The question of the system takes the focus away, and gives it back with the answer. Coming back from the settings is the same. */
static bool on_event(void *user, LnvApp *app, const LnvEvent *event)
{
    LnvUi **ui = (LnvUi **)user;
    (void)app;
    if (event->type == LNV_EVENT_WINDOW_FOCUS_GAINED && *ui != NULL) show(*ui);
    return false;
}

static LnvResult make_page(LnvUi *ui)
{
    LnvNode page = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    LnvResult r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &g_said);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r != LNV_OK) return r;
    (void)lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    (void)lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    (void)lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Ask for the microphone");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_ask, NULL, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_said);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    if (r == LNV_OK) show(ui);
    return r;
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *window = NULL;
    LnvUi *ui = NULL;
    LnvAppDesc about = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)game_activity;
    (void)saved_state;
    (void)saved_state_size;

    about.callbacks.event = on_event;
    about.callbacks.user = &ui;
    if (r == LNV_OK) r = lnv_app_create(ctx, &about, &app);
    win.ui = true;
    if (r == LNV_OK) r = lnv_window_create(app, &win, &window);
    if (r == LNV_OK) r = make_page(lnv_window_ui(window));
    if (r == LNV_OK) {
        ui = lnv_window_ui(window);
        (void)lnv_app_run(app);
    }
    ui = NULL;
    lnv_window_destroy(window);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
