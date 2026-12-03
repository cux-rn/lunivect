/*
 * Smoke test: the vendored SDL3 (T1-DEP-01) builds, links and runs on every desktop configuration,
 * including the sanitizer builds, before the platform backend (T1-PLAT-01) uses it. It needs no
 * display: only the events subsystem is started; the video drivers are listed, not opened.
 * SPDX-License-Identifier: MIT
 */
#include <SDL3/SDL.h>

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static int has_video_driver(const char *name)
{
    int i, n = SDL_GetNumVideoDrivers();
    for (i = 0; i < n; ++i) {
        if (strcmp(SDL_GetVideoDriver(i), name) == 0) return 1;
    }
    return 0;
}

int main(void)
{
    SDL_Event ev;
    Uint32 type;
    int i, n;
    CHECK(SDL_GetVersion() == SDL_VERSIONNUM(3, 4, 22));
    printf("SDL %d.%d.%d (%s); video drivers:", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
           SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetRevision());
    n = SDL_GetNumVideoDrivers();
    for (i = 0; i < n; ++i) printf(" %s", SDL_GetVideoDriver(i));
    printf("\n");
#if defined(_WIN32)
    CHECK(has_video_driver("windows"));
#elif defined(__APPLE__)
    CHECK(has_video_driver("cocoa"));
#else
    /* T1-PLAT-01 must run on both (taskbook): the build needs the X11 and Wayland development files */
    CHECK(has_video_driver("x11"));
    CHECK(has_video_driver("wayland"));
#endif
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        fprintf(stderr, "SDL_Init(SDL_INIT_EVENTS) failed: %s\n", SDL_GetError());
        return 1;
    }
    type = SDL_RegisterEvents(1);
    CHECK(type != 0);
    SDL_zero(ev);
    ev.type = type;
    ev.user.code = 42;
    CHECK(SDL_PushEvent(&ev));
    SDL_zero(ev);
    while (SDL_PollEvent(&ev)) {
        if (ev.type == type) break;
    }
    CHECK(ev.type == type && ev.user.code == 42);
    SDL_Quit();
    if (failures == 0) printf("deps.sdl3: ok\n");
    return failures == 0 ? 0 : 1;
}
