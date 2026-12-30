/*
 * Lunivect GPU - GLES 3.0 / Desktop GL 3.3 Core dynamic entry-point loader and strict version/limit gate.
 * SPDX-License-Identifier: MIT
 */
#include "gles3_gl_defs.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void gles3_copy_str_(char *dst, size_t cap, const LnvGLubyte *src)
{
    size_t n = 0;
    if (src != NULL) {
        const char *s = (const char *)src;
        while (n + 1u < cap && s[n] != '\0') {
            dst[n] = s[n];
            n++;
        }
    }
    dst[n] = '\0';
}

static bool gles3_contains_ci_(const char *hay, const char *needle)
{
    size_t nlen;
    if (hay == NULL || needle == NULL || needle[0] == '\0') return false;
    nlen = strlen(needle);
    for (; *hay != '\0'; ++hay) {
        size_t i = 0;
        while (i < nlen && hay[i] != '\0' &&
               tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool gles3_has_ext_(const LnvGlProcs_ *gl, LnvGLint num_exts, const char *ext_name)
{
    LnvGLint i;
    if (gl->GetStringi == NULL || num_exts <= 0) return false;
    for (i = 0; i < num_exts; ++i) {
        const char *e = (const char *)gl->GetStringi(LNV_GL_EXTENSIONS, (LnvGLuint)i);
        if (e != NULL && strcmp(e, ext_name) == 0) return true;
    }
    return false;
}

/* Parse "OpenGL ES 3.0 ..." or "3.3.0 ..." fallback when GL_MAJOR_VERSION is unavailable (old GL 2.x/ES 2.0). */
static void gles3_parse_version_str_(const char *ver, bool *out_is_es, int *out_maj, int *out_min)
{
    const char *p = ver;
    int maj = 0, min = 0;
    *out_is_es = false;
    *out_maj = 0;
    *out_min = 0;
    if (ver == NULL) return;
    if (gles3_contains_ci_(ver, "OpenGL ES")) *out_is_es = true;
    while (*p != '\0' && !isdigit((unsigned char)*p)) ++p;
    while (isdigit((unsigned char)*p)) {
        maj = maj * 10 + (*p - '0');
        ++p;
    }
    if (*p == '.') {
        ++p;
        while (isdigit((unsigned char)*p)) {
            min = min * 10 + (*p - '0');
            ++p;
        }
    }
    *out_maj = maj;
    *out_min = min;
}

#define LNV_GL_LOAD_REQ(field, sym)                                                                            \
    do {                                                                                                       \
        void *p_ = get_proc((sym), user);                                                                      \
        if (p_ == NULL) {                                                                                      \
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,                                                  \
                                    "GLES3/GL33 loader: missing required entry point '%s'", (sym));            \
        }                                                                                                      \
        memcpy(&gl->field, &p_, sizeof(p_));                                                                   \
    } while (0)

#define LNV_GL_LOAD_OPT(field, sym)                                                                            \
    do {                                                                                                       \
        void *p_ = get_proc((sym), user);                                                                      \
        if (p_ != NULL) memcpy(&gl->field, &p_, sizeof(p_));                                                   \
    } while (0)

LnvResult lnv_gles3_load_and_probe_(LnvContext *ctx, LnvGlGetProcFn_ get_proc, void *user,
                                    LnvGlProcs_ *out_procs, LnvGlProbe_ *out_probe)
{
    LnvGlProcs_ *gl = out_procs;
    LnvGlProbe_ *pr = out_probe;
    LnvGLint major = 0, minor = 0, profile_mask = 0, num_exts = 0;
    LnvGLint v_int = 0;
    int str_maj = 0, str_min = 0;
    bool str_es = false;

    if (ctx == NULL || get_proc == NULL || gl == NULL || pr == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    memset(gl, 0, sizeof(*gl));
    memset(pr, 0, sizeof(*pr));

    /* Bootstrap version queries first so GL 1.x/2.x / ES 2.0 contexts are rejected with a clear message. */
    LNV_GL_LOAD_REQ(GetError, "glGetError");
    LNV_GL_LOAD_REQ(GetString, "glGetString");
    LNV_GL_LOAD_REQ(GetIntegerv, "glGetIntegerv");

    /* Drain any pre-existing error. */
    {
        int drain;
        for (drain = 0; drain < 16 && gl->GetError() != LNV_GL_NO_ERROR; ++drain) {}
    }

    gles3_copy_str_(pr->version, sizeof(pr->version), gl->GetString(LNV_GL_VERSION));
    gles3_copy_str_(pr->renderer, sizeof(pr->renderer), gl->GetString(LNV_GL_RENDERER));
    gles3_copy_str_(pr->vendor, sizeof(pr->vendor), gl->GetString(LNV_GL_VENDOR));
    gles3_parse_version_str_(pr->version, &str_es, &str_maj, &str_min);

    gl->GetIntegerv(LNV_GL_MAJOR_VERSION, &major);
    gl->GetIntegerv(LNV_GL_MINOR_VERSION, &minor);
    if (gl->GetError() != LNV_GL_NO_ERROR || major <= 0) {
        major = str_maj;
        minor = str_min;
    }
    pr->is_es = str_es;
    pr->major = (int)major;
    pr->minor = (int)minor;

    /* ADR-0020 §2.3: strict version and profile rejection. */
    if (pr->is_es) {
        if (pr->major < 3) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3: OpenGL ES %d.%d is below required OpenGL ES 3.0 ('%s')",
                                    pr->major, pr->minor, pr->version);
        }
    } else {
        if (pr->major < 3 || (pr->major == 3 && pr->minor < 3)) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3: Desktop OpenGL %d.%d is below required OpenGL 3.3 Core ('%s')",
                                    pr->major, pr->minor, pr->version);
        }
        profile_mask = 0;
        gl->GetIntegerv(LNV_GL_CONTEXT_PROFILE_MASK, &profile_mask);
        if (gl->GetError() != LNV_GL_NO_ERROR || (profile_mask & (LnvGLint)LNV_GL_CONTEXT_CORE_PROFILE_BIT) == 0) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3: Desktop OpenGL %d.%d context is not Core Profile (mask=0x%x)",
                                    pr->major, pr->minor, (unsigned)profile_mask);
        }
    }

    /* Required core entry points shared by OpenGL ES 3.0 and Desktop OpenGL 3.3 Core. */
    LNV_GL_LOAD_REQ(GetStringi, "glGetStringi");
    LNV_GL_LOAD_REQ(GetFloatv, "glGetFloatv");
    LNV_GL_LOAD_REQ(GetBooleanv, "glGetBooleanv");
    LNV_GL_LOAD_REQ(GetIntegeri_v, "glGetIntegeri_v");
    LNV_GL_LOAD_REQ(GetInteger64i_v, "glGetInteger64i_v");
    LNV_GL_LOAD_REQ(IsEnabled, "glIsEnabled");
    LNV_GL_LOAD_OPT(IsEnabledi, "glIsEnabledi");
    LNV_GL_LOAD_OPT(GetBooleani_v, "glGetBooleani_v");
    LNV_GL_LOAD_REQ(Enable, "glEnable");
    LNV_GL_LOAD_REQ(Disable, "glDisable");
    LNV_GL_LOAD_REQ(Flush, "glFlush");
    LNV_GL_LOAD_REQ(Finish, "glFinish");
    LNV_GL_LOAD_REQ(Viewport, "glViewport");
    LNV_GL_LOAD_OPT(DepthRangef, "glDepthRangef");
    LNV_GL_LOAD_OPT(DepthRange, "glDepthRange");
    if (gl->DepthRangef == NULL && gl->DepthRange == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3/GL33 loader: missing both glDepthRangef and glDepthRange");
    }
    LNV_GL_LOAD_REQ(PolygonOffset, "glPolygonOffset");
    LNV_GL_LOAD_REQ(Scissor, "glScissor");
    LNV_GL_LOAD_REQ(ColorMask, "glColorMask");
    LNV_GL_LOAD_REQ(DepthMask, "glDepthMask");
    LNV_GL_LOAD_REQ(StencilMask, "glStencilMask");
    LNV_GL_LOAD_REQ(ClearColor, "glClearColor");
    LNV_GL_LOAD_OPT(ClearDepthf, "glClearDepthf");
    LNV_GL_LOAD_OPT(ClearDepth, "glClearDepth");
    if (gl->ClearDepthf == NULL && gl->ClearDepth == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3/GL33 loader: missing both glClearDepthf and glClearDepth");
    }
    LNV_GL_LOAD_REQ(ClearStencil, "glClearStencil");
    LNV_GL_LOAD_REQ(Clear, "glClear");
    LNV_GL_LOAD_REQ(ClearBufferfv, "glClearBufferfv");
    LNV_GL_LOAD_REQ(ClearBufferuiv, "glClearBufferuiv");
    LNV_GL_LOAD_REQ(ClearBufferfi, "glClearBufferfi");
    LNV_GL_LOAD_REQ(BlendFuncSeparate, "glBlendFuncSeparate");
    LNV_GL_LOAD_REQ(BlendEquationSeparate, "glBlendEquationSeparate");
    LNV_GL_LOAD_REQ(BlendColor, "glBlendColor");
    LNV_GL_LOAD_REQ(CullFace, "glCullFace");
    LNV_GL_LOAD_REQ(FrontFace, "glFrontFace");
    LNV_GL_LOAD_REQ(DepthFunc, "glDepthFunc");
    LNV_GL_LOAD_REQ(StencilFuncSeparate, "glStencilFuncSeparate");
    LNV_GL_LOAD_REQ(StencilOpSeparate, "glStencilOpSeparate");
    LNV_GL_LOAD_REQ(StencilMaskSeparate, "glStencilMaskSeparate");
    LNV_GL_LOAD_REQ(PixelStorei, "glPixelStorei");

    LNV_GL_LOAD_REQ(GenBuffers, "glGenBuffers");
    LNV_GL_LOAD_REQ(DeleteBuffers, "glDeleteBuffers");
    LNV_GL_LOAD_REQ(BindBuffer, "glBindBuffer");
    LNV_GL_LOAD_REQ(BindBufferBase, "glBindBufferBase");
    LNV_GL_LOAD_REQ(BindBufferRange, "glBindBufferRange");
    LNV_GL_LOAD_REQ(BufferData, "glBufferData");
    LNV_GL_LOAD_REQ(BufferSubData, "glBufferSubData");
    LNV_GL_LOAD_REQ(CopyBufferSubData, "glCopyBufferSubData");
    LNV_GL_LOAD_REQ(MapBufferRange, "glMapBufferRange");
    LNV_GL_LOAD_REQ(UnmapBuffer, "glUnmapBuffer");

    LNV_GL_LOAD_REQ(GenVertexArrays, "glGenVertexArrays");
    LNV_GL_LOAD_REQ(DeleteVertexArrays, "glDeleteVertexArrays");
    LNV_GL_LOAD_REQ(BindVertexArray, "glBindVertexArray");
    LNV_GL_LOAD_REQ(EnableVertexAttribArray, "glEnableVertexAttribArray");
    LNV_GL_LOAD_REQ(DisableVertexAttribArray, "glDisableVertexAttribArray");
    LNV_GL_LOAD_REQ(VertexAttribPointer, "glVertexAttribPointer");
    LNV_GL_LOAD_REQ(VertexAttribIPointer, "glVertexAttribIPointer");
    LNV_GL_LOAD_REQ(VertexAttribDivisor, "glVertexAttribDivisor");
    LNV_GL_LOAD_REQ(DrawArraysInstanced, "glDrawArraysInstanced");
    LNV_GL_LOAD_REQ(DrawElementsInstanced, "glDrawElementsInstanced");

    LNV_GL_LOAD_REQ(GenTextures, "glGenTextures");
    LNV_GL_LOAD_REQ(DeleteTextures, "glDeleteTextures");
    LNV_GL_LOAD_REQ(ActiveTexture, "glActiveTexture");
    LNV_GL_LOAD_REQ(BindTexture, "glBindTexture");
    LNV_GL_LOAD_REQ(TexParameteri, "glTexParameteri");
    /* glTexStorage2D/3D are core in ES 3.0 and GL 4.2 / ARB_texture_storage; fallback to TexImage if absent on 3.3. */
    LNV_GL_LOAD_OPT(TexStorage2D, "glTexStorage2D");
    LNV_GL_LOAD_OPT(TexStorage3D, "glTexStorage3D");
    LNV_GL_LOAD_REQ(TexImage2D, "glTexImage2D");
    LNV_GL_LOAD_REQ(TexImage3D, "glTexImage3D");
    LNV_GL_LOAD_REQ(TexSubImage2D, "glTexSubImage2D");
    LNV_GL_LOAD_REQ(TexSubImage3D, "glTexSubImage3D");
    LNV_GL_LOAD_REQ(ReadPixels, "glReadPixels");
    LNV_GL_LOAD_REQ(GenSamplers, "glGenSamplers");
    LNV_GL_LOAD_REQ(DeleteSamplers, "glDeleteSamplers");
    LNV_GL_LOAD_REQ(BindSampler, "glBindSampler");
    LNV_GL_LOAD_REQ(SamplerParameteri, "glSamplerParameteri");
    LNV_GL_LOAD_REQ(SamplerParameterf, "glSamplerParameterf");

    LNV_GL_LOAD_REQ(GenFramebuffers, "glGenFramebuffers");
    LNV_GL_LOAD_REQ(DeleteFramebuffers, "glDeleteFramebuffers");
    LNV_GL_LOAD_REQ(BindFramebuffer, "glBindFramebuffer");
    LNV_GL_LOAD_REQ(CheckFramebufferStatus, "glCheckFramebufferStatus");
    LNV_GL_LOAD_REQ(FramebufferTexture2D, "glFramebufferTexture2D");
    LNV_GL_LOAD_REQ(FramebufferTextureLayer, "glFramebufferTextureLayer");
    LNV_GL_LOAD_REQ(FramebufferRenderbuffer, "glFramebufferRenderbuffer");
    LNV_GL_LOAD_REQ(DrawBuffers, "glDrawBuffers");
    LNV_GL_LOAD_REQ(ReadBuffer, "glReadBuffer");
    LNV_GL_LOAD_REQ(BlitFramebuffer, "glBlitFramebuffer");
    LNV_GL_LOAD_REQ(GenRenderbuffers, "glGenRenderbuffers");
    LNV_GL_LOAD_REQ(DeleteRenderbuffers, "glDeleteRenderbuffers");
    LNV_GL_LOAD_REQ(BindRenderbuffer, "glBindRenderbuffer");
    LNV_GL_LOAD_REQ(RenderbufferStorage, "glRenderbufferStorage");
    LNV_GL_LOAD_REQ(RenderbufferStorageMultisample, "glRenderbufferStorageMultisample");

    LNV_GL_LOAD_REQ(CreateShader, "glCreateShader");
    LNV_GL_LOAD_REQ(DeleteShader, "glDeleteShader");
    LNV_GL_LOAD_REQ(ShaderSource, "glShaderSource");
    LNV_GL_LOAD_REQ(CompileShader, "glCompileShader");
    LNV_GL_LOAD_REQ(GetShaderiv, "glGetShaderiv");
    LNV_GL_LOAD_REQ(GetShaderInfoLog, "glGetShaderInfoLog");
    LNV_GL_LOAD_REQ(CreateProgram, "glCreateProgram");
    LNV_GL_LOAD_REQ(DeleteProgram, "glDeleteProgram");
    LNV_GL_LOAD_REQ(AttachShader, "glAttachShader");
    LNV_GL_LOAD_REQ(LinkProgram, "glLinkProgram");
    LNV_GL_LOAD_REQ(GetProgramiv, "glGetProgramiv");
    LNV_GL_LOAD_REQ(GetProgramInfoLog, "glGetProgramInfoLog");
    LNV_GL_LOAD_REQ(UseProgram, "glUseProgram");
    LNV_GL_LOAD_REQ(GetUniformBlockIndex, "glGetUniformBlockIndex");
    LNV_GL_LOAD_REQ(UniformBlockBinding, "glUniformBlockBinding");
    LNV_GL_LOAD_REQ(GetUniformLocation, "glGetUniformLocation");
    LNV_GL_LOAD_REQ(GetActiveUniform, "glGetActiveUniform");
    LNV_GL_LOAD_REQ(Uniform1i, "glUniform1i");
    LNV_GL_LOAD_REQ(Uniform4fv, "glUniform4fv");

    LNV_GL_LOAD_REQ(FenceSync, "glFenceSync");
    LNV_GL_LOAD_REQ(DeleteSync, "glDeleteSync");
    LNV_GL_LOAD_REQ(ClientWaitSync, "glClientWaitSync");

    /* ADR-0020 §2.3 baseline limits validation. */
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_UNIFORM_BLOCK_SIZE, &v_int);
    if (v_int < 16384) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_MAX_UNIFORM_BLOCK_SIZE %d is below required 16384", (int)v_int);
    }
    pr->max_uniform_block_size = (uint32_t)v_int;

    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_VERTEX_ATTRIBS, &v_int);
    if (v_int < 16) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_MAX_VERTEX_ATTRIBS %d is below required 16", (int)v_int);
    }

    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_COLOR_ATTACHMENTS, &v_int);
    if (v_int < 4) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_MAX_COLOR_ATTACHMENTS %d is below required 4", (int)v_int);
    }
    pr->max_color_attachments = (uint32_t)v_int;

    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_DRAW_BUFFERS, &v_int);
    if (v_int < 4) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_MAX_DRAW_BUFFERS %d is below required 4", (int)v_int);
    }
    pr->max_draw_buffers = (uint32_t)v_int;

    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_TEXTURE_IMAGE_UNITS, &v_int);
    if (v_int < 16) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_MAX_TEXTURE_IMAGE_UNITS %d is below required 16", (int)v_int);
    }
    pr->max_fs_textures = (uint32_t)v_int;

    v_int = 0; gl->GetIntegerv(LNV_GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &v_int);
    if (v_int <= 0 || v_int > 256 || (256 % v_int) != 0) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT %d must divide 256", (int)v_int);
    }
    pr->uniform_offset_alignment = (uint32_t)v_int;

    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_TEXTURE_SIZE, &v_int);
    pr->max_texture_2d = v_int > 0 ? (uint32_t)v_int : 2048u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_ARRAY_TEXTURE_LAYERS, &v_int);
    pr->max_array_layers = v_int > 0 ? (uint32_t)v_int : 256u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_CUBE_MAP_TEXTURE_SIZE, &v_int);
    pr->max_cube_size = v_int > 0 ? (uint32_t)v_int : 2048u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_VERTEX_UNIFORM_BLOCKS, &v_int);
    pr->max_vs_uniform_blocks = v_int > 0 ? (uint32_t)v_int : 12u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_FRAGMENT_UNIFORM_BLOCKS, &v_int);
    pr->max_fs_uniform_blocks = v_int > 0 ? (uint32_t)v_int : 12u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &v_int);
    pr->max_vs_textures = v_int > 0 ? (uint32_t)v_int : 16u;
    v_int = 0; gl->GetIntegerv(LNV_GL_MAX_SAMPLES, &v_int);
    pr->max_msaa_samples = v_int >= 1 ? (uint32_t)v_int : 1u;
    if (!pr->is_es) {
        v_int = 0; gl->GetIntegerv(LNV_GL_MAX_INTEGER_SAMPLES, &v_int);
        pr->max_integer_samples = (gl->GetError() == LNV_GL_NO_ERROR && v_int >= 1) ? (uint32_t)v_int : 1u;
    } else {
        pr->max_integer_samples = 1u;
    }

    pr->software = gles3_contains_ci_(pr->renderer, "llvmpipe") ||
                   gles3_contains_ci_(pr->renderer, "softpipe") ||
                   gles3_contains_ci_(pr->renderer, "swiftshader") ||
                   gles3_contains_ci_(pr->renderer, "microsoft gdi") ||
                   gles3_contains_ci_(pr->renderer, "microsoft basic");

    /* Extensions & optional capabilities (ADR-0020 §5). */
    gl->GetIntegerv(LNV_GL_NUM_EXTENSIONS, &num_exts);
    if (gl->GetError() != LNV_GL_NO_ERROR) num_exts = 0;

    pr->has_tex_storage = (gl->TexStorage2D != NULL && gl->TexStorage3D != NULL) &&
                          (pr->is_es || (pr->major > 4 || (pr->major == 4 && pr->minor >= 2)) ||
                           gles3_has_ext_(gl, num_exts, "GL_ARB_texture_storage"));

    if (pr->is_es) {
        if (gles3_has_ext_(gl, num_exts, "GL_EXT_clip_control")) {
            LNV_GL_LOAD_OPT(ClipControl, "glClipControlEXT");
            pr->has_clip_control = (gl->ClipControl != NULL);
        }
        if ((pr->major > 3 || (pr->major == 3 && pr->minor >= 2)) ||
            gles3_has_ext_(gl, num_exts, "GL_EXT_draw_elements_base_vertex") ||
            gles3_has_ext_(gl, num_exts, "GL_OES_draw_elements_base_vertex")) {
            LNV_GL_LOAD_OPT(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertex");
            if (gl->DrawElementsInstancedBaseVertex == NULL) {
                LNV_GL_LOAD_OPT(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertexEXT");
            }
            if (gl->DrawElementsInstancedBaseVertex == NULL) {
                LNV_GL_LOAD_OPT(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertexOES");
            }
            pr->has_base_vertex = (gl->DrawElementsInstancedBaseVertex != NULL);
        }
        if ((pr->major > 3 || (pr->major == 3 && pr->minor >= 2)) ||
            gles3_has_ext_(gl, num_exts, "GL_EXT_draw_buffers_indexed")) {
            LNV_GL_LOAD_OPT(Enablei, "glEnablei");
            LNV_GL_LOAD_OPT(Disablei, "glDisablei");
            LNV_GL_LOAD_OPT(BlendFuncSeparatei, "glBlendFuncSeparatei");
            LNV_GL_LOAD_OPT(BlendEquationSeparatei, "glBlendEquationSeparatei");
            LNV_GL_LOAD_OPT(ColorMaski, "glColorMaski");
            if (gl->Enablei == NULL) LNV_GL_LOAD_OPT(Enablei, "glEnableiEXT");
            if (gl->Disablei == NULL) LNV_GL_LOAD_OPT(Disablei, "glDisableiEXT");
            if (gl->BlendFuncSeparatei == NULL) LNV_GL_LOAD_OPT(BlendFuncSeparatei, "glBlendFuncSeparateiEXT");
            if (gl->BlendEquationSeparatei == NULL) LNV_GL_LOAD_OPT(BlendEquationSeparatei, "glBlendEquationSeparateiEXT");
            if (gl->ColorMaski == NULL) LNV_GL_LOAD_OPT(ColorMaski, "glColorMaskiEXT");
            pr->has_independent_blend = (gl->Enablei && gl->Disablei && gl->BlendFuncSeparatei &&
                                         gl->BlendEquationSeparatei && gl->ColorMaski);
        }
        pr->has_cube_array = (pr->major > 3 || (pr->major == 3 && pr->minor >= 2)) ||
                             gles3_has_ext_(gl, num_exts, "GL_EXT_texture_cube_map_array");
        pr->has_bgra8 = gles3_has_ext_(gl, num_exts, "GL_EXT_texture_format_BGRA8888");
        pr->has_bgra8_storage = pr->has_bgra8 &&
                                (gles3_has_ext_(gl, num_exts, "GL_EXT_texture_storage") ||
                                 gles3_has_ext_(gl, num_exts, "GL_APPLE_texture_format_BGRA8888"));
        pr->has_norm16 = gles3_has_ext_(gl, num_exts, "GL_EXT_texture_norm16");
        pr->has_color_buffer_float = (pr->major > 3 || (pr->major == 3 && pr->minor >= 2)) ||
                                     gles3_has_ext_(gl, num_exts, "GL_EXT_color_buffer_float");
        pr->has_color_buffer_half_float = pr->has_color_buffer_float ||
                                          gles3_has_ext_(gl, num_exts, "GL_EXT_color_buffer_half_float");
        pr->has_float_blend = gles3_has_ext_(gl, num_exts, "GL_EXT_float_blend");
        pr->has_texture_float_linear = gles3_has_ext_(gl, num_exts, "GL_OES_texture_float_linear");
        pr->has_texture_half_float_linear = true; /* ES 3.0 core mandates RGBA16F/RG16F/R16F linear filtering */
        LNV_GL_LOAD_OPT(InvalidateFramebuffer, "glInvalidateFramebuffer");
        LNV_GL_LOAD_OPT(GetInternalformativ, "glGetInternalformativ");
        if (gles3_has_ext_(gl, num_exts, "GL_EXT_disjoint_timer_query")) {
            LNV_GL_LOAD_OPT(GenQueries, "glGenQueriesEXT");
            LNV_GL_LOAD_OPT(DeleteQueries, "glDeleteQueriesEXT");
            LNV_GL_LOAD_OPT(BeginQuery, "glBeginQueryEXT");
            LNV_GL_LOAD_OPT(EndQuery, "glEndQueryEXT");
            LNV_GL_LOAD_OPT(GetQueryiv, "glGetQueryivEXT");
            LNV_GL_LOAD_OPT(GetQueryObjectui64v, "glGetQueryObjectui64vEXT");
        }
    } else {
        if ((pr->major > 4 || (pr->major == 4 && pr->minor >= 5)) ||
            gles3_has_ext_(gl, num_exts, "GL_ARB_clip_control")) {
            LNV_GL_LOAD_OPT(ClipControl, "glClipControl");
            pr->has_clip_control = (gl->ClipControl != NULL);
        }
        LNV_GL_LOAD_OPT(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertex");
        pr->has_base_vertex = (gl->DrawElementsInstancedBaseVertex != NULL);
        if ((pr->major >= 4) || gles3_has_ext_(gl, num_exts, "GL_ARB_draw_buffers_blend")) {
            LNV_GL_LOAD_OPT(Enablei, "glEnablei");
            LNV_GL_LOAD_OPT(Disablei, "glDisablei");
            LNV_GL_LOAD_OPT(BlendFuncSeparatei, "glBlendFuncSeparatei");
            LNV_GL_LOAD_OPT(BlendEquationSeparatei, "glBlendEquationSeparatei");
            LNV_GL_LOAD_OPT(ColorMaski, "glColorMaski");
            pr->has_independent_blend = (gl->Enablei && gl->Disablei && gl->BlendFuncSeparatei &&
                                         gl->BlendEquationSeparatei && gl->ColorMaski);
        }
        pr->has_cube_array = (pr->major >= 4) || gles3_has_ext_(gl, num_exts, "GL_ARB_texture_cube_map_array");
        pr->has_bgra8 = true;
        pr->has_bgra8_storage = true;
        pr->has_norm16 = true;
        pr->has_color_buffer_float = true;
        pr->has_color_buffer_half_float = true;
        pr->has_float_blend = true;
        pr->has_texture_float_linear = true;
        pr->has_texture_half_float_linear = true;
        if ((pr->major > 4 || (pr->major == 4 && pr->minor >= 3)) ||
            gles3_has_ext_(gl, num_exts, "GL_ARB_invalidate_subdata")) {
            LNV_GL_LOAD_OPT(InvalidateFramebuffer, "glInvalidateFramebuffer");
        }
        if ((pr->major > 4 || (pr->major == 4 && pr->minor >= 2)) ||
            gles3_has_ext_(gl, num_exts, "GL_ARB_internalformat_query")) {
            LNV_GL_LOAD_OPT(GetInternalformativ, "glGetInternalformativ");
        }
        LNV_GL_LOAD_OPT(GenQueries, "glGenQueries");      /* timer queries are in the core since 3.3 */
        LNV_GL_LOAD_OPT(DeleteQueries, "glDeleteQueries");
        LNV_GL_LOAD_OPT(BeginQuery, "glBeginQuery");
        LNV_GL_LOAD_OPT(EndQuery, "glEndQuery");
        LNV_GL_LOAD_OPT(GetQueryiv, "glGetQueryiv");
        LNV_GL_LOAD_OPT(GetQueryObjectui64v, "glGetQueryObjectui64v");
    }
    if (gl->GenQueries != NULL && gl->DeleteQueries != NULL && gl->BeginQuery != NULL && gl->EndQuery != NULL &&
        gl->GetQueryiv != NULL && gl->GetQueryObjectui64v != NULL) {
        v_int = 0;
        gl->GetQueryiv(LNV_GL_TIME_ELAPSED, LNV_GL_QUERY_COUNTER_BITS, &v_int);
        pr->has_time_elapsed = gl->GetError() == LNV_GL_NO_ERROR && v_int >= 30;   /* a second */
    }

    if ((!pr->is_es && (pr->major > 4 || (pr->major == 4 && pr->minor >= 6))) ||
        gles3_has_ext_(gl, num_exts, "GL_EXT_texture_filter_anisotropic") ||
        gles3_has_ext_(gl, num_exts, "GL_ARB_texture_filter_anisotropic")) {
        LnvGLfloat max_a = 1.0f;
        gl->GetFloatv(LNV_GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_a);
        if (gl->GetError() == LNV_GL_NO_ERROR && max_a >= 2.0f) {
            pr->has_anisotropy = true;
            pr->max_anisotropy = (uint32_t)max_a;
            if (pr->max_anisotropy > 16u) pr->max_anisotropy = 16u;
        }
    }
    if (!pr->has_anisotropy) pr->max_anisotropy = 1u;

    /* Context robustness reset status query (ADR-0020 §2.2 / PR #327 review #6). */
    LNV_GL_LOAD_OPT(GetGraphicsResetStatus, "glGetGraphicsResetStatus");
    if (gl->GetGraphicsResetStatus == NULL) LNV_GL_LOAD_OPT(GetGraphicsResetStatus, "glGetGraphicsResetStatusKHR");
    if (gl->GetGraphicsResetStatus == NULL) LNV_GL_LOAD_OPT(GetGraphicsResetStatus, "glGetGraphicsResetStatusEXT");
    if (gl->GetGraphicsResetStatus == NULL) LNV_GL_LOAD_OPT(GetGraphicsResetStatus, "glGetGraphicsResetStatusARB");

    /* Clear any benign probe error. */
    {
        int drain;
        for (drain = 0; drain < 16 && gl->GetError() != LNV_GL_NO_ERROR; ++drain) {}
    }
    return LNV_OK;
}
