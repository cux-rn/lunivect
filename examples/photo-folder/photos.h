/*
 * photo-folder: everything but the window (main.c). It needs an LnvUi and no more, so tests/apps/test_photo_folder.c goes through all of
 * it without a window.
 * SPDX-License-Identifier: MIT
 */
#ifndef PHOTO_FOLDER_PHOTOS_H
#define PHOTO_FOLDER_PHOTOS_H

#include "lunivect/core/settings.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

typedef struct Photos Photos;

/* What only the program around it can do. */
typedef struct PhotosHost {
    void *user;
    void (*choose_folder)(void *user);              /* ask the user; the answer goes to photos_open_folder */
    LnvResult (*set_hotkey)(void *user, bool on);
    LnvResult (*trash)(const char *path);           /* lnv_move_to_trash; a test has a function of its own */
} PhotosHost;

/* `render2d` NULL: no pictures, only their names. `private_folder` is for settings.json and the hearts; it is made if it is missing. */
LnvResult photos_create(LnvContext *ctx, LnvUi *ui, LnvRender2D *render2d, const PhotosHost *host, const char *private_folder,
                        Photos **out_photos);
/* Just before the UI goes, with no lnv_ui_update in between: a wake-up from another thread can still be waiting in it. Accepts NULL. */
void photos_destroy(Photos *p);

LnvResult photos_open_folder(Photos *p, const char *path);

/* For the window, whose size is kept with the other settings. "folder" is the one that was open last. */
LnvSettings *photos_settings(Photos *p);

LNV_EXTERN_C_END

#endif
