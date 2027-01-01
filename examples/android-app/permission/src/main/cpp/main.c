/*
 * Asks the user for the microphone: how C and the Java of a program of one's own talk to each other. docs/guides/10-android-app.md goes
 * through it.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/platform_android.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <game-activity/GameActivity.h>

#include <jni.h>
#include <string.h>

typedef struct Page {
    const GameActivity *activity;           /* lives until lnv_android_main has returned */
    LnvUi *ui;
    LnvNode said;
} Page;

/* Calls a method of MainActivity, on the thread of Lunivect. */
static bool call(const Page *p, const char *method, bool answers)
{
    JavaVM *vm = p->activity->vm;
    JNIEnv *env = NULL;
    const bool attach = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK;
    bool yes = false;
    jclass c;
    jmethodID m;
    if (attach && (*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return false;
    c = (*env)->GetObjectClass(env, p->activity->javaGameActivity);
    m = (*env)->GetMethodID(env, c, method, answers ? "()Z" : "()V");
    if (m != NULL && answers) yes = (*env)->CallBooleanMethod(env, p->activity->javaGameActivity, m) == JNI_TRUE;
    else if (m != NULL) (*env)->CallVoidMethod(env, p->activity->javaGameActivity, m);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        yes = false;
    }
    (*env)->DeleteLocalRef(env, c);
    if (attach) (void)(*vm)->DetachCurrentThread(vm);    /* a thread may not end while it is attached */
    return yes;
}

static void show(Page *p)
{
    (void)lnv_node_set_string(p->ui, p->said, LNV_PROP_TEXT, call(p, "allowed", true) ? "The microphone may be used." : "The microphone may not be used.");
}

static void on_ask(LnvUi *ui, LnvUiEvent *event, void *user)
{
    (void)ui;
    (void)event;
    (void)call((const Page *)user, "ask", false);
}

/* The question of the system takes the focus away, and gives it back with the answer. Coming back from the settings is the same. */
static bool on_event(void *user, LnvApp *app, const LnvEvent *event)
{
    Page *p = (Page *)user;
    (void)app;
    if (event->type == LNV_EVENT_WINDOW_FOCUS_GAINED && p->ui != NULL) show(p);
    return false;
}

static LnvResult make_page(Page *p)
{
    LnvUi *ui = p->ui;
    LnvNode page = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    LnvResult r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &p->said);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r != LNV_OK) return r;
    (void)lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    (void)lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    (void)lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Ask for the microphone");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_ask, p, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, page, p->said);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    if (r == LNV_OK) show(p);
    return r;
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *window = NULL;
    Page page;
    LnvAppDesc about = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)saved_state;
    (void)saved_state_size;

    memset(&page, 0, sizeof(page));
    page.activity = (const GameActivity *)game_activity;
    about.callbacks.event = on_event;
    about.callbacks.user = &page;
    if (r == LNV_OK) r = lnv_app_create(ctx, &about, &app);
    win.ui = true;
    if (r == LNV_OK) r = lnv_window_create(app, &win, &window);
    if (r == LNV_OK) {
        page.ui = lnv_window_ui(window);
        r = make_page(&page);
    }
    if (r == LNV_OK) (void)lnv_app_run(app);
    page.ui = NULL;
    lnv_window_destroy(window);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
