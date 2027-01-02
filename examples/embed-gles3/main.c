/*
 * embed-gles3 - Lunivect inside a program that already has its own OpenGL context (Embedded mode,
 * 05-context-and-embedding §4): OpenGL ES 3.0 on Linux and Android, desktop OpenGL 3.3 on Windows.
 * Only Core and GPU are linked: no Platform, no App.
 * SPDX-License-Identifier: MIT
 *
 * The host owns everything OpenGL: the context, a texture and the framebuffer around it. Each frame
 * it clears its framebuffer, leaves OpenGL in a state of its own, lets Lunivect draw a quad and
 * checks:
 *   - the quad is there and the right way up, and the host's clear survived around it,
 *   - OpenGL is in the state the host left it in (Lunivect saves and restores what it touches).
 * Lunivect draws in turn into the host's framebuffer (what a toolkit such as Qt hands out) and into
 * the host's texture. Half way the host loses its context and makes another one, as happens on
 * Android: Lunivect carries on with the same device, shaders and pipeline.
 * It renders offscreen and shows no window.
 *
 * Options: --frames N (default 6). Returns 77 where there is no OpenGL (ES) 3 at all.
 */
#include "lunivect/gpu.h"
#include "lunivect/gpu_gles3.h"
#include "../hello-quad/shaders/generated/quad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define HOST_GL_CALL APIENTRY
#else
#include <EGL/egl.h>
#include <EGL/eglext.h>
#define HOST_GL_CALL
#endif

#define SIZE 256
#define NO_OPENGL 77
static const unsigned char g_host_color[4] = {40, 40, 60, 255};

typedef struct Vertex { float x, y, r, g, b, a; } Vertex;
typedef struct Params { float xform[4]; } Params;

/* Red at the bottom left, green at the bottom right, blue at the top right, yellow at the top left. */
static const Vertex g_quad[6] = {
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, -0.5f, 0.20f, 0.75f, 0.35f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f},
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f}, {-0.5f, 0.5f, 0.95f, 0.85f, 0.20f, 1.0f},
};

/* ==== The host: plain OpenGL ===================================================================== */

/* What the host itself calls. A real host has a loader or a header for this. */
#define HOST_GL_FUNCTIONS(X)                                                                          \
    X(void, glClearColor, (float r, float g, float b, float a))                                       \
    X(void, glClear, (unsigned mask))                                                                 \
    X(void, glEnable, (unsigned cap))                                                                 \
    X(void, glDisable, (unsigned cap))                                                                \
    X(unsigned char, glIsEnabled, (unsigned cap))                                                     \
    X(void, glViewport, (int x, int y, int w, int h))                                                 \
    X(void, glScissor, (int x, int y, int w, int h))                                                  \
    X(void, glBlendFunc, (unsigned src, unsigned dst))                                                \
    X(void, glActiveTexture, (unsigned unit))                                                         \
    X(void, glGetIntegerv, (unsigned name, int *out))                                                 \
    X(unsigned, glGetError, (void))                                                                   \
    X(const unsigned char *, glGetString, (unsigned name))                                            \
    X(void, glGenTextures, (int n, unsigned *out))                                                    \
    X(void, glBindTexture, (unsigned target, unsigned texture))                                       \
    X(void, glTexImage2D, (unsigned target, int level, int internal, int w, int h, int border, unsigned format, unsigned type, \
                           const void *pixels))                                                       \
    X(void, glGenFramebuffers, (int n, unsigned *out))                                                \
    X(void, glBindFramebuffer, (unsigned target, unsigned fbo))                                       \
    X(void, glFramebufferTexture2D, (unsigned target, unsigned at, unsigned textarget, unsigned texture, int level)) \
    X(unsigned, glCheckFramebufferStatus, (unsigned target))                                          \
    X(void, glGenVertexArrays, (int n, unsigned *out))                                                \
    X(void, glBindVertexArray, (unsigned vao))                                                        \
    X(void, glReadPixels, (int x, int y, int w, int h, unsigned format, unsigned type, void *out))

enum {
    GL_TEXTURE_2D_ = 0x0DE1, GL_UNSIGNED_BYTE_ = 0x1401, GL_RGBA_ = 0x1908, GL_RGBA8_ = 0x8058, GL_COLOR_BUFFER_BIT_ = 0x4000,
    GL_FRAMEBUFFER_ = 0x8D40, GL_COLOR_ATTACHMENT0_ = 0x8CE0, GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5, GL_RENDERER_ = 0x1F01,
    GL_DEPTH_TEST_ = 0x0B71, GL_SCISSOR_TEST_ = 0x0C11, GL_BLEND_ = 0x0BE2, GL_ONE_ = 1, GL_TEXTURE0_ = 0x84C0,
    GL_VIEWPORT_ = 0x0BA2, GL_SCISSOR_BOX_ = 0x0C10, GL_BLEND_SRC_RGB_ = 0x80C9, GL_BLEND_DST_RGB_ = 0x80C8,
    GL_ACTIVE_TEXTURE_ = 0x84E0, GL_FRAMEBUFFER_BINDING_ = 0x8CA6, GL_VERTEX_ARRAY_BINDING_ = 0x85B5, GL_CURRENT_PROGRAM_ = 0x8B8D
};

typedef struct Host {
#define X(ret, name, args) ret(HOST_GL_CALL *name) args;
    HOST_GL_FUNCTIONS(X)
#undef X
    unsigned texture, fbo, vao;
#if defined(_WIN32)
    HWND window; /* never shown: a context of Windows belongs to a window */
    HDC dc;
    HGLRC context;
#else
    EGLDisplay display;
    EGLConfig config;
    EGLSurface surface;
    EGLContext context;
#endif
} Host;

#if defined(_WIN32)

/* Lunivect gets its functions from here as well (LnvGpuGles3Import.get_proc_address). */
static void *host_get_proc(const char *name, void *user)
{
    PROC p = wglGetProcAddress(name);
    void *out = NULL;
    (void)user;
    /* For what OpenGL 1.1 already had it says 0, 1, 2, 3 or -1: that is in the library itself. */
    if ((INT_PTR)p >= -1 && (INT_PTR)p <= 3) p = GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name);
    memcpy(&out, &p, sizeof(out));
    return out;
}

static bool host_context_create(Host *h)
{
    typedef HGLRC(WINAPI * CreateAttribs)(HDC, HGLRC, const int *);
    static const int want[] = {0x2091, 3, 0x2092, 3, 0x9126, 1, 0}; /* WGL_ARB_create_context: 3.3, core profile */
    CreateAttribs create = NULL;
    HGLRC first;
    PROC p;
    if (h->window == NULL) {
        PIXELFORMATDESCRIPTOR pfd;
        h->window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
        h->dc = h->window != NULL ? GetDC(h->window) : NULL;
        if (h->dc == NULL) return false;
        memset(&pfd, 0, sizeof(pfd));
        pfd.nSize = (WORD)sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.cColorBits = 32;
        if (!SetPixelFormat(h->dc, ChoosePixelFormat(h->dc, &pfd), &pfd)) return false;
    }
    first = wglCreateContext(h->dc); /* only with a context can one ask for the function that makes a better one */
    if (first == NULL) return false;
    if (wglMakeCurrent(h->dc, first)) {
        p = wglGetProcAddress("wglCreateContextAttribsARB");
        memcpy(&create, &p, sizeof(create));
        if (create != NULL) h->context = create(h->dc, NULL, want);
    }
    (void)wglMakeCurrent(NULL, NULL);
    (void)wglDeleteContext(first);
    return h->context != NULL && wglMakeCurrent(h->dc, h->context);
}

static void host_context_destroy(Host *h)
{
    (void)wglMakeCurrent(NULL, NULL);
    if (h->context != NULL) (void)wglDeleteContext(h->context);
    h->context = NULL;
}

static void host_display_close(Host *h)
{
    if (h->dc != NULL) (void)ReleaseDC(h->window, h->dc);
    if (h->window != NULL) (void)DestroyWindow(h->window);
}

#else

static void *host_get_proc(const char *name, void *user)
{
    void (*p)(void) = eglGetProcAddress(name);
    void *out = NULL;
    (void)user;
    memcpy(&out, &p, sizeof(out));
    return out;
}

static bool host_context_create(Host *h)
{
    static const EGLint want_config[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    static const EGLint want_context[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    static const EGLint one_pixel[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    if (h->display == EGL_NO_DISPLAY) {
        EGLint n = 0;
#if defined(EGL_PLATFORM_SURFACELESS_MESA)
        /* Mesa: a display without a screen, for machines without one. */
        const char *ext = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
        PFNEGLGETPLATFORMDISPLAYEXTPROC get = NULL;
        if (ext != NULL && strstr(ext, "EGL_MESA_platform_surfaceless") != NULL) {
            void *p = host_get_proc("eglGetPlatformDisplayEXT", NULL);
            memcpy(&get, &p, sizeof(get));
        }
        if (get != NULL) h->display = get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
#endif
        if (h->display == EGL_NO_DISPLAY) h->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (h->display == EGL_NO_DISPLAY || !eglInitialize(h->display, NULL, NULL)) return false;
        if (!eglChooseConfig(h->display, want_config, &h->config, 1, &n) || n < 1) return false;
        h->surface = eglCreatePbufferSurface(h->display, h->config, one_pixel); /* nothing is drawn into it */
        if (h->surface == EGL_NO_SURFACE) return false;
    }
    (void)eglBindAPI(EGL_OPENGL_ES_API);
    h->context = eglCreateContext(h->display, h->config, EGL_NO_CONTEXT, want_context);
    return h->context != EGL_NO_CONTEXT && eglMakeCurrent(h->display, h->surface, h->surface, h->context);
}

static void host_context_destroy(Host *h)
{
    if (h->display == EGL_NO_DISPLAY) return;
    (void)eglMakeCurrent(h->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (h->context != EGL_NO_CONTEXT) (void)eglDestroyContext(h->display, h->context);
    h->context = EGL_NO_CONTEXT;
}

static void host_display_close(Host *h)
{
    if (h->display == EGL_NO_DISPLAY) return;
    if (h->surface != EGL_NO_SURFACE) (void)eglDestroySurface(h->display, h->surface);
    (void)eglTerminate(h->display);
}

#endif

/* The host's own objects, in the context that is current. They go with it. */
static bool host_objects_create(Host *h)
{
    void *p;
#define X(ret, name, args)                                                                            \
    p = host_get_proc(#name, NULL);                                                                   \
    if (p == NULL) return false;                                                                      \
    memcpy(&h->name, &p, sizeof(p));
    HOST_GL_FUNCTIONS(X)
#undef X
    h->glGenTextures(1, &h->texture);
    h->glBindTexture(GL_TEXTURE_2D_, h->texture);
    h->glTexImage2D(GL_TEXTURE_2D_, 0, GL_RGBA8_, SIZE, SIZE, 0, GL_RGBA_, GL_UNSIGNED_BYTE_, NULL);
    h->glBindTexture(GL_TEXTURE_2D_, 0);
    h->glGenFramebuffers(1, &h->fbo);
    h->glBindFramebuffer(GL_FRAMEBUFFER_, h->fbo);
    h->glFramebufferTexture2D(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_, h->texture, 0);
    h->glGenVertexArrays(1, &h->vao);
    return h->glCheckFramebufferStatus(GL_FRAMEBUFFER_) == GL_FRAMEBUFFER_COMPLETE_ && h->glGetError() == 0u;
}

/* The host's drawing (a clear), and then the state that the rest of the host counts on. */
static void host_draw(Host *h)
{
    h->glBindFramebuffer(GL_FRAMEBUFFER_, h->fbo);
    h->glDisable(GL_SCISSOR_TEST_);
    h->glClearColor((float)g_host_color[0] / 255.0f, (float)g_host_color[1] / 255.0f, (float)g_host_color[2] / 255.0f, 1.0f);
    h->glClear(GL_COLOR_BUFFER_BIT_);
    h->glBindVertexArray(h->vao);
    h->glViewport(3, 5, 70, 90);
    h->glEnable(GL_SCISSOR_TEST_);
    h->glScissor(7, 9, 11, 13);
    h->glEnable(GL_DEPTH_TEST_);
    h->glEnable(GL_BLEND_);
    h->glBlendFunc(GL_ONE_, GL_ONE_);
    h->glActiveTexture(GL_TEXTURE0_ + 3u);
}

static bool host_is(Host *h, const char *what, unsigned name, int count, const int *want)
{
    int got[4] = {0, 0, 0, 0}, i;
    h->glGetIntegerv(name, got);
    for (i = 0; i < count; ++i) {
        if (got[i] == want[i]) continue;
        fprintf(stderr, "embed-gles3: %s is %d and the host had set %d\n", what, got[i], want[i]);
        return false;
    }
    return true;
}

static bool host_state_is_kept(Host *h)
{
    const int fbo = (int)h->fbo, vao = (int)h->vao, unit = GL_TEXTURE0_ + 3, one = GL_ONE_, none = 0;
    static const int viewport[4] = {3, 5, 70, 90}, scissor[4] = {7, 9, 11, 13};
    bool ok = host_is(h, "the framebuffer", GL_FRAMEBUFFER_BINDING_, 1, &fbo);
    ok = host_is(h, "the vertex array", GL_VERTEX_ARRAY_BINDING_, 1, &vao) && ok;
    ok = host_is(h, "the program", GL_CURRENT_PROGRAM_, 1, &none) && ok;
    ok = host_is(h, "the texture unit", GL_ACTIVE_TEXTURE_, 1, &unit) && ok;
    ok = host_is(h, "the viewport", GL_VIEWPORT_, 4, viewport) && ok;
    ok = host_is(h, "the scissor box", GL_SCISSOR_BOX_, 4, scissor) && ok;
    ok = host_is(h, "the blend source", GL_BLEND_SRC_RGB_, 1, &one) && ok;
    ok = host_is(h, "the blend destination", GL_BLEND_DST_RGB_, 1, &one) && ok;
    if (!h->glIsEnabled(GL_SCISSOR_TEST_) || !h->glIsEnabled(GL_DEPTH_TEST_) || !h->glIsEnabled(GL_BLEND_)) {
        fprintf(stderr, "embed-gles3: the scissor, the depth test or blending is off and the host had them on\n");
        ok = false;
    }
    if (h->glGetError() != 0u) {
        fprintf(stderr, "embed-gles3: there is an OpenGL error left\n");
        ok = false;
    }
    return ok;
}

/* ==== Lunivect =================================================================================== */

typedef struct Lnv {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvGpuTexture targets[2]; /* the host's framebuffer, the host's texture: the same pixels */
    LnvGpuShader vs, ps;
    LnvGpuPipeline pipeline;
} Lnv;

static bool lnv_failed(const Lnv *l, const char *what, LnvResult r)
{
    fprintf(stderr, "embed-gles3: %s: %s: %s\n", what, lnv_result_name(r), lnv_context_last_error(l->ctx));
    return false;
}

static LnvGpuGles3Import lnv_import_desc(void)
{
    LnvGpuGles3Import imp = lnv_gpu_gles3_import_default();
    imp.get_proc_address = host_get_proc;
    return imp;
}

/* The device, the shaders and the pipeline: once. They live through the loss of the context. */
static bool lnv_setup(Lnv *l)
{
    static const LnvGpuVertexBufferLayout vb = {sizeof(Vertex), LNV_GPU_STEP_VERTEX};
    static const LnvGpuVertexAttribute attrs[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT4, 8, 0}};
    const LnvGpuGles3Import imp = lnv_import_desc();
    LnvGpuShaderFormat format;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvResult r = lnv_gpu_device_import_gles3(l->ctx, &imp, NULL, &l->dev);
    if (r != LNV_OK) return lnv_failed(l, "lnv_gpu_device_import_gles3", r);
    if ((r = lnv_gpu_device_caps(l->dev, &caps)) != LNV_OK) return lnv_failed(l, "lnv_gpu_device_caps", r);
    format = caps.shader_format; /* the GLSL of OpenGL ES or of desktop OpenGL */
    if (!lnv_shader_quad_vs_main(format, &sd)) return lnv_failed(l, "the vertex shader", LNV_ERR_UNSUPPORTED);
    if ((r = lnv_gpu_shader_create(l->dev, &sd, &l->vs)) != LNV_OK) return lnv_failed(l, "the vertex shader", r);
    if (!lnv_shader_quad_ps_main(format, &sd)) return lnv_failed(l, "the fragment shader", LNV_ERR_UNSUPPORTED);
    if ((r = lnv_gpu_shader_create(l->dev, &sd, &l->ps)) != LNV_OK) return lnv_failed(l, "the fragment shader", r);
    memset(&pd, 0, sizeof(pd));
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = l->vs;
    pd.fragment_shader = l->ps;
    pd.vertex_buffers = &vb;
    pd.vertex_buffer_count = 1;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.color_targets = &ct;
    pd.color_target_count = 1;
    pd.debug_name = "embed-gles3 quad";
    r = lnv_gpu_pipeline_create(l->dev, &pd, &l->pipeline);
    return r == LNV_OK || lnv_failed(l, "lnv_gpu_pipeline_create", r);
}

/* What belongs to the host, for each context anew. */
static bool lnv_import_targets(Lnv *l, const Host *h)
{
    LnvGpuGles3FboImport fbo = lnv_gpu_gles3_fbo_import_default();
    LnvGpuGles3TextureImport tex = lnv_gpu_gles3_texture_import_default();
    LnvResult r;
    fbo.fbo = h->fbo;
    fbo.width = SIZE;
    fbo.height = SIZE;
    fbo.debug_name = "host framebuffer";
    r = lnv_gpu_texture_import_gles3_fbo(l->dev, &fbo, &l->targets[0]);
    if (r != LNV_OK) return lnv_failed(l, "lnv_gpu_texture_import_gles3_fbo", r);
    tex.texture = h->texture;
    tex.width = SIZE;
    tex.height = SIZE;
    tex.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    tex.debug_name = "host texture";
    r = lnv_gpu_texture_import_gles3(l->dev, &tex, &l->targets[1]);
    return r == LNV_OK || lnv_failed(l, "lnv_gpu_texture_import_gles3", r);
}

static void lnv_release_targets(Lnv *l)
{
    uint32_t i;
    for (i = 0; i < 2u; ++i) {
        lnv_gpu_texture_destroy(l->dev, l->targets[i]); /* Lunivect's side of it; the object stays the host's */
        l->targets[i].id = 0u;
    }
}

/* Draw the quad over what the host drew. After a failure the frame is closed all the same, so that the
 * next lnv_gpu_begin_frame can succeed. */
static bool lnv_draw(Lnv *l, LnvGpuTexture target, uint32_t frame)
{
    const double angle = (double)frame * 0.5235987755982988; /* 30 degrees a frame */
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    LnvResult r = lnv_gpu_begin_frame(l->dev, NULL), ended;
    memset(&vt, 0, sizeof(vt));
    if (r != LNV_OK) return lnv_failed(l, "lnv_gpu_begin_frame", r);
    r = lnv_gpu_acquire_command_buffer(l->dev, &cmd);
    if (r == LNV_OK) r = lnv_gpu_frame_alloc(l->dev, sizeof(g_quad), 16, &vt);
    if (r == LNV_OK) {
        memcpy(vt.data, g_quad, sizeof(g_quad));
        p.xform[0] = (float)cos(angle);
        p.xform[1] = (float)sin(angle);
        p.xform[2] = 1.0f;
        p.xform[3] = 0.0f;
        memset(&att, 0, sizeof(att));
        att.texture = target;
        att.load = LNV_GPU_LOAD_LOAD; /* keep what the host drew */
        att.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, l->pipeline);
        lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, (float)SIZE, (float)SIZE, 0.0f, 1.0f);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        r = lnv_gpu_submit(l->dev, cmd); /* the OpenGL calls happen here, in the host's context */
    }
    if (r != LNV_OK) (void)lnv_failed(l, "recording the frame", r);
    ended = lnv_gpu_end_frame(l->dev);
    if (r == LNV_OK && ended != LNV_OK) return lnv_failed(l, "lnv_gpu_end_frame", ended);
    return r == LNV_OK;
}

/* ==== Together =================================================================================== */

static bool near_color(const unsigned char *p, int r, int g, int b)
{
    return abs(p[0] - r) < 30 && abs(p[1] - g) < 30 && abs(p[2] - b) < 30;
}

static bool one_frame(Lnv *l, Host *h, uint32_t frame)
{
    unsigned char corner[4], centre[4], low_left[4];
    host_draw(h);
    if (!lnv_draw(l, l->targets[frame & 1u], frame) || !host_state_is_kept(h)) return false;
    h->glReadPixels(2, 2, 1, 1, GL_RGBA_, GL_UNSIGNED_BYTE_, corner);
    h->glReadPixels(SIZE / 2, SIZE / 2, 1, 1, GL_RGBA_, GL_UNSIGNED_BYTE_, centre);
    h->glReadPixels(SIZE / 4 + 6, SIZE / 4 + 6, 1, 1, GL_RGBA_, GL_UNSIGNED_BYTE_, low_left); /* rows go up in OpenGL */
    if (memcmp(corner, g_host_color, 4) != 0 || memcmp(centre, g_host_color, 3) == 0 || centre[3] != 255 ||
        (frame == 0u && !near_color(low_left, 242, 76, 64))) {
        fprintf(stderr, "embed-gles3: frame %u: corner %u,%u,%u,%u (want the host's %u,%u,%u,%u), centre %u,%u,%u,%u (want the quad), "
                        "low left %u,%u,%u (want red in frame 0)\n",
                (unsigned)frame, corner[0], corner[1], corner[2], corner[3], g_host_color[0], g_host_color[1], g_host_color[2],
                g_host_color[3], centre[0], centre[1], centre[2], centre[3], low_left[0], low_left[1], low_left[2]);
        return false;
    }
    return true;
}

/* The context is gone, and everything the host had in it. */
static bool lose_context(Lnv *l, Host *h)
{
    const LnvGpuGles3Import imp = lnv_import_desc();
    LnvResult r;
    host_context_destroy(h);
    r = lnv_gpu_device_lost(l->dev); /* makes no OpenGL call: there may be no context any more */
    if (r != LNV_OK) return lnv_failed(l, "lnv_gpu_device_lost", r);
    lnv_release_targets(l); /* before the device can be restored */
    if (!host_context_create(h) || !host_objects_create(h)) {
        fprintf(stderr, "embed-gles3: the host could not make another context\n");
        return false;
    }
    r = lnv_gpu_device_restore_gles3(l->dev, &imp); /* shaders and pipelines are there again */
    return r == LNV_OK ? lnv_import_targets(l, h) : lnv_failed(l, "lnv_gpu_device_restore_gles3", r);
}

int main(int argc, char **argv)
{
    Host h;
    Lnv l;
    uint32_t frames = 6, f;
    bool ok;
    int arg;
    for (arg = 1; arg < argc; ++arg) {
        if (strcmp(argv[arg], "--frames") == 0 && arg + 1 < argc) frames = (uint32_t)strtoul(argv[++arg], NULL, 10);
        else {
            fprintf(stderr, "usage: embed-gles3 [--frames N]\n");
            return 2;
        }
    }
    memset(&h, 0, sizeof(h));
    memset(&l, 0, sizeof(l));
    if (!host_context_create(&h) || !host_objects_create(&h)) {
        fprintf(stderr, "embed-gles3: the host has no OpenGL ES 3.0 or OpenGL 3.3 here\n");
        host_context_destroy(&h);
        host_display_close(&h);
        return NO_OPENGL;
    }
    ok = lnv_context_create(NULL, &l.ctx) == LNV_OK && lnv_setup(&l) && lnv_import_targets(&l, &h);
    for (f = 0; ok && f < frames; ++f) {
        if (f == frames / 2u) ok = lose_context(&l, &h);
        ok = ok && one_frame(&l, &h, f);
    }
    if (ok) {
        printf("embed-gles3: %u frames on %s, one lost context; the quad, the host's clear and its state are right\n",
               (unsigned)frames, (const char *)h.glGetString(GL_RENDERER_));
    }
    if (l.dev != NULL) { /* with the host's context current, and before it goes */
        lnv_release_targets(&l);
        lnv_gpu_pipeline_destroy(l.dev, l.pipeline);
        lnv_gpu_shader_destroy(l.dev, l.vs);
        lnv_gpu_shader_destroy(l.dev, l.ps);
        lnv_gpu_device_destroy(l.dev);
    }
    lnv_context_destroy(l.ctx);
    host_context_destroy(&h);
    host_display_close(&h);
    return ok ? 0 : 1;
}
