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

/* The pictures that Lunivect hands to SDL are RGBA: a window icon becomes ARGB on the way to the system, a tray icon stays as it is or is
 * copied. SDL is built without its fast ways to do that (src/platform/CMakeLists.txt), and what is left has to be exact, also where
 * nothing is opaque. Then the sizes that the system asks for. */
static void icons(void)
{
    static const SDL_PixelFormat to[4] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_RGBA32, SDL_PIXELFORMAT_BGRA32, SDL_PIXELFORMAT_ARGB32};
    SDL_Surface *icon = SDL_CreateSurface(64, 64, SDL_PIXELFORMAT_RGBA32);
    int f, x, y, wrong = 0;
    CHECK(icon != NULL);
    if (icon == NULL) return;
    for (y = 0; y < 64; ++y) {
        for (x = 0; x < 64; ++x) {
            Uint8 *p = (Uint8 *)icon->pixels + y * icon->pitch + x * 4;
            p[0] = (Uint8)(x * 4 + y);
            p[1] = (Uint8)(255 - x * 3);
            p[2] = (Uint8)(x * y);
            p[3] = (Uint8)(y * 4 + x / 16);
        }
    }
    for (f = 0; f < 4; ++f) {
        SDL_Surface *out = SDL_ConvertSurface(icon, to[f]);
        CHECK(out != NULL && out->w == 64 && out->h == 64 && out->format == to[f]);
        if (out == NULL) continue;
        for (y = 0; y < 64; ++y) {
            for (x = 0; x < 64; ++x) {
                const Uint8 *p = (const Uint8 *)icon->pixels + y * icon->pitch + x * 4;
                Uint8 r, g, b, a;
                CHECK(SDL_ReadSurfacePixel(out, x, y, &r, &g, &b, &a));
                wrong += r != p[0] || g != p[1] || b != p[2] || a != p[3];
            }
        }
        SDL_DestroySurface(out);
    }
    CHECK(wrong == 0);
    for (f = 1; f <= 5; ++f) {
        SDL_Surface *out = SDL_ScaleSurface(icon, 16 * f, 16 * f, SDL_SCALEMODE_LINEAR);
        Uint32 sum = 2166136261u;
        CHECK(out != NULL && out->w == 16 * f);
        if (out == NULL) continue;
        for (y = 0; y < out->h; ++y) {
            for (x = 0; x < out->w * 4; ++x) sum = (sum ^ ((const Uint8 *)out->pixels)[y * out->pitch + x]) * 16777619u;
        }
        printf("  icon at %d: %08x\n", 16 * f, (unsigned)sum);
        SDL_DestroySurface(out);
    }
    SDL_DestroySurface(icon);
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
    icons();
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
