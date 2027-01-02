/*
 * What the files of the Android backend have of each other (T7-AND-01): backend_android.c has the activity, the window, the fingers and the
 * keyboard, android_system.c what else the window and the system do, android_files.c the files that the user chooses.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_ANDROID_PARTS_H
#define LUNIVECT_PLATFORM_ANDROID_PARTS_H

#include "mobile_system.h"
#include "platform_internal.h"

#if defined(__ANDROID__)

#include <jni.h>

LNV_EXTERN_C_BEGIN

/* What org.lunivect.platform.LnvSystem says with nativeTell. */
typedef enum LnvAndTell_ {
    LNV_AND_TELL_CLIPBOARD_ = 1,
    LNV_AND_TELL_CHOSEN_,              /* value: a result of LnvSystem; the files, each with a zero behind it */
    LNV_AND_TELL_OPEN_,                /* the same, that somebody opens with this program */
    LNV_AND_TELL_NOT_OPENED_,          /* no program takes the address */
    LNV_AND_TELL_SOUND_,               /* value: LnvMobileAudio_ */
    LNV_AND_TELL_MEDIA_,               /* value: LnvMediaControlCmd; eight bytes, for media_controls_android.c */
    LNV_AND_TELL_COLOR_                /* the display has more light above white than before, or less */
} LnvAndTell_;

/* ---- backend_android.c ------------------------------------------------------------------------ */

/* The activity, and which one it is for LnvSystem; NULL: there is none. */
jobject lnv_and_activity_(LnvPlatform *p, uint64_t *out_bridge);
/* From any thread of Java's: `text` is copied. */
void lnv_and_post_(uint64_t bridge, int32_t what, int32_t value, const void *text, size_t size);

/* ---- android_system.c ------------------------------------------------------------------------- */

/* A call of LnvSystem, on any thread while there is a platform. */
typedef struct LnvAndJava_ {
    JNIEnv *env;
    jobject activity;
    jclass system;
    bool joined;
} LnvAndJava_;
bool lnv_and_java_(LnvPlatform *p, LnvAndJava_ *j);            /* false: there is no Java, or the program does not have the class */
void lnv_and_java_end_(LnvAndJava_ *j);
/* NULL (and nothing thrown): the class is not of this version. */
jmethodID lnv_and_java_fn_(const LnvAndJava_ *j, const char *name, const char *signature);
jstring lnv_and_java_text_(const LnvAndJava_ *j, const char *utf8);      /* NULL for NULL, or if there is no memory */
LnvResult lnv_and_java_take_(const LnvAndJava_ *j, jstring s, LnvStrBuf *out);
LnvResult lnv_and_java_result_(jint code);                               /* what LnvSystem returns for LnvResult */

/* While there is a platform. */
bool lnv_and_system_begin_(LnvPlatform *p);                             /* false: the program does not have the class */
void lnv_and_system_end_(LnvPlatform *p, uint64_t bridge);
/* On the main thread of Java: the keyboard has got another text. */
void lnv_and_typing_(JNIEnv *env);
/* What lnv_and_post_ has brought, on the thread of the platform. */
void lnv_and_told_(LnvPlatform *p, int32_t what, int32_t value, const char *text, size_t size, int64_t ns);

LnvResult lnv_and_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind);
LnvResult lnv_and_window_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen);
LnvResult lnv_and_window_request_headroom(LnvPlatform *p, LnvPlatformWindow *w, bool wanted);
LnvResult lnv_and_window_set_background(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color);
void lnv_and_first_frame_done_(LnvPlatform *p);
LnvResult lnv_and_open_url(LnvPlatform *p, const char *url);
LnvResult lnv_and_set_audio_session(LnvPlatform *p, LnvAudioSessionCategory category);
LnvResult lnv_and_clipboard_set_text(LnvPlatform *p, const char *utf8);
LnvResult lnv_and_clipboard_get_text(LnvPlatform *p, LnvStrBuf *out);
LnvResult lnv_and_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_and_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
bool lnv_and_clipboard_has_format(LnvPlatform *p, const char *mime_type);
LnvResult lnv_and_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_and_clipboard_clear(LnvPlatform *p);

/* ---- android_files.c -------------------------------------------------------------------------- */

LnvResult lnv_and_show_file_dialog(LnvPlatform *p, const LnvFileDialogDesc *desc);
LnvResult lnv_and_file_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out);
LnvResult lnv_and_file_name(LnvPlatform *p, const char *uri, LnvStrBuf *out);
LnvResult lnv_and_file_token(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out);
void lnv_and_files_end_(void);
void lnv_and_chosen_(LnvPlatform *p, int32_t value, const char *text, size_t size, int64_t ns);
void lnv_and_opened_(LnvPlatform *p, const char *text, size_t size, int64_t ns);

LNV_EXTERN_C_END

#endif
#endif /* LUNIVECT_PLATFORM_ANDROID_PARTS_H */
