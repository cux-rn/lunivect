/*
 * Lunivect Core - a list of those who want to know that something has changed (RFC-0024 section 5.4)
 * SPDX-License-Identifier: MIT
 * Not installed. Render3D tells Scene3D, and Scene3D a Viewport3D, that a picture is no longer right.
 *
 * All of it on the UI thread. Nothing here allocates: the one who watches brings the link.
 */
#ifndef LUNIVECT_SRC_CORE_WATCH_H
#define LUNIVECT_SRC_CORE_WATCH_H

#include "lunivect/core/base.h"

typedef struct LnvWatch_ {
    struct LnvWatch_ *next;
    struct LnvWatch_ **link;      /* what points at this one; NULL: watches nothing */
    void (*changed)(void *user);  /* not again before `told` is false. May not take a watch from the list */
    void (*gone)(void *user);     /* what was watched is being destroyed; the watch is out of its list already */
    void *user;
    bool told;
} LnvWatch_;

LNV_INLINE void lnv_watch_add_(LnvWatch_ **list, LnvWatch_ *watch)
{
    watch->told = false;
    watch->next = *list;
    watch->link = list;
    if (*list != NULL) (*list)->link = &watch->next;
    *list = watch;
}

LNV_INLINE void lnv_watch_remove_(LnvWatch_ *watch)
{
    if (watch->link == NULL) return;
    *watch->link = watch->next;
    if (watch->next != NULL) watch->next->link = watch->link;
    watch->next = NULL;
    watch->link = NULL;
}

LNV_INLINE void lnv_watch_tell_(LnvWatch_ *list)
{
    for (; list != NULL; list = list->next) {
        if (list->told) continue;
        list->told = true;
        list->changed(list->user);
    }
}

LNV_INLINE void lnv_watch_gone_(LnvWatch_ **list)
{
    while (*list != NULL) {
        LnvWatch_ *w = *list;
        lnv_watch_remove_(w);
        w->gone(w->user);
    }
}

#endif /* LUNIVECT_SRC_CORE_WATCH_H */
