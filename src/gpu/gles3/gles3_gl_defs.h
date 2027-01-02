/*
 * Lunivect GPU - self-contained OpenGL ES 3.0 / Desktop OpenGL 3.3 Core definitions and loader table.
 * SPDX-License-Identifier: MIT
 *
 * Zero build-time dependency on system <GL/gl.h> or <GLES3/gl3.h> headers (ADR-0020 §2.2).
 */
#ifndef LUNIVECT_SRC_GPU_GLES3_GL_DEFS_H
#define LUNIVECT_SRC_GPU_GLES3_GL_DEFS_H

#include "lunivect/core.h"
#include "lunivect/gpu.h"

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define LNV_GL_APIENTRY __stdcall
#else
#  define LNV_GL_APIENTRY
#endif

typedef unsigned int LnvGLenum;
typedef unsigned char LnvGLboolean;
typedef unsigned int LnvGLbitfield;
typedef signed char LnvGLbyte;
typedef short LnvGLshort;
typedef int LnvGLint;
typedef int LnvGLsizei;
typedef unsigned char LnvGLubyte;
typedef unsigned short LnvGLushort;
typedef unsigned int LnvGLuint;
typedef float LnvGLfloat;
typedef char LnvGLchar;
typedef ptrdiff_t LnvGLsizeiptr;
typedef ptrdiff_t LnvGLintptr;
typedef int64_t LnvGLint64;
typedef uint64_t LnvGLuint64;
typedef struct LnvGLsync_ *LnvGLsync;

/* ==== Khronos OpenGL / OpenGL ES 3.0 constants ================================================ */

#define LNV_GL_FALSE 0u
#define LNV_GL_TRUE  1u

#define LNV_GL_NO_ERROR                      0x0000u
#define LNV_GL_INVALID_ENUM                  0x0500u
#define LNV_GL_INVALID_VALUE                 0x0501u
#define LNV_GL_INVALID_OPERATION             0x0502u
#define LNV_GL_OUT_OF_MEMORY                 0x0505u
#define LNV_GL_INVALID_FRAMEBUFFER_OPERATION 0x0506u

#define LNV_GL_DEPTH_BUFFER_BIT   0x00000100u
#define LNV_GL_STENCIL_BUFFER_BIT 0x00000400u
#define LNV_GL_COLOR_BUFFER_BIT   0x00004000u

/* Data types */
#define LNV_GL_BYTE           0x1400u
#define LNV_GL_UNSIGNED_BYTE  0x1401u
#define LNV_GL_SHORT          0x1402u
#define LNV_GL_UNSIGNED_SHORT 0x1403u
#define LNV_GL_INT            0x1404u
#define LNV_GL_UNSIGNED_INT   0x1405u
#define LNV_GL_FLOAT          0x1406u
#define LNV_GL_HALF_FLOAT     0x140Bu
#define LNV_GL_UNSIGNED_INT_24_8              0x84FAu
#define LNV_GL_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DADu

/* Strings & version queries */
#define LNV_GL_VENDOR                   0x1F00u
#define LNV_GL_RENDERER                 0x1F01u
#define LNV_GL_VERSION                  0x1F02u
#define LNV_GL_EXTENSIONS               0x1F03u
#define LNV_GL_MAJOR_VERSION            0x821Bu
#define LNV_GL_MINOR_VERSION            0x821Cu
#define LNV_GL_NUM_EXTENSIONS           0x821Du
#define LNV_GL_CONTEXT_PROFILE_MASK     0x9126u
#define LNV_GL_CONTEXT_CORE_PROFILE_BIT 0x00000001u

/* Limits */
#define LNV_GL_MAX_TEXTURE_SIZE                0x0D33u
#define LNV_GL_MAX_3D_TEXTURE_SIZE             0x8073u
#define LNV_GL_MAX_ARRAY_TEXTURE_LAYERS        0x88FFu
#define LNV_GL_MAX_CUBE_MAP_TEXTURE_SIZE       0x851Cu
#define LNV_GL_MAX_VERTEX_ATTRIBS              0x8869u
#define LNV_GL_MAX_TEXTURE_IMAGE_UNITS         0x8872u
#define LNV_GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS  0x8B4Cu
#define LNV_GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4Du
#define LNV_GL_MAX_DRAW_BUFFERS                0x8824u
#define LNV_GL_MAX_COLOR_ATTACHMENTS           0x8CDFu
#define LNV_GL_MAX_SAMPLES                     0x8D57u
#define LNV_GL_MAX_INTEGER_SAMPLES             0x9110u
#define LNV_GL_SAMPLES                         0x80A9u
#define LNV_GL_NUM_SAMPLE_COUNTS               0x9380u
#define LNV_GL_IMPLEMENTATION_COLOR_READ_TYPE   0x8B9Au
#define LNV_GL_IMPLEMENTATION_COLOR_READ_FORMAT 0x8B9Bu
#define LNV_GL_LOWER_LEFT                      0x8CA1u
#define LNV_GL_ZERO_TO_ONE                     0x935Fu
#define LNV_GL_MAX_UNIFORM_BLOCK_SIZE          0x8A30u
#define LNV_GL_MAX_VERTEX_UNIFORM_BLOCKS       0x8A2Bu
#define LNV_GL_MAX_FRAGMENT_UNIFORM_BLOCKS     0x8A2Du
#define LNV_GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34u
#define LNV_GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT  0x84FFu
#define LNV_GL_TEXTURE_MAX_ANISOTROPY_EXT      0x84FEu
#define LNV_GL_QUERY_COUNTER_BITS              0x8864u
#define LNV_GL_TIMESTAMP                       0x8E28u
#define LNV_GL_QUERY_RESULT                    0x8866u
#define LNV_GL_GPU_DISJOINT_EXT                0x8FBBu

/* Buffer targets & usage */
#define LNV_GL_ARRAY_BUFFER         0x8892u
#define LNV_GL_ELEMENT_ARRAY_BUFFER 0x8893u
#define LNV_GL_PIXEL_PACK_BUFFER    0x88EBu
#define LNV_GL_PIXEL_UNPACK_BUFFER  0x88ECu
#define LNV_GL_UNIFORM_BUFFER       0x8A11u
#define LNV_GL_COPY_READ_BUFFER     0x8F36u
#define LNV_GL_COPY_WRITE_BUFFER    0x8F37u

#define LNV_GL_STREAM_DRAW  0x88E0u
#define LNV_GL_STREAM_READ  0x88E1u
#define LNV_GL_STATIC_DRAW  0x88E4u
#define LNV_GL_DYNAMIC_DRAW 0x88E8u

#define LNV_GL_MAP_READ_BIT              0x0001u
#define LNV_GL_MAP_WRITE_BIT             0x0002u
#define LNV_GL_MAP_INVALIDATE_RANGE_BIT  0x0004u
#define LNV_GL_MAP_INVALIDATE_BUFFER_BIT 0x0008u

/* Pixel store */
#define LNV_GL_UNPACK_ROW_LENGTH   0x0CF2u
#define LNV_GL_UNPACK_SKIP_ROWS    0x0CF3u
#define LNV_GL_UNPACK_SKIP_PIXELS  0x0CF4u
#define LNV_GL_UNPACK_ALIGNMENT    0x0CF5u
#define LNV_GL_UNPACK_SKIP_IMAGES  0x806Du
#define LNV_GL_UNPACK_IMAGE_HEIGHT 0x806Eu
#define LNV_GL_PACK_ROW_LENGTH    0x0D02u
#define LNV_GL_PACK_SKIP_ROWS     0x0D03u
#define LNV_GL_PACK_SKIP_PIXELS   0x0D04u
#define LNV_GL_PACK_ALIGNMENT     0x0D05u

/* Texture targets & parameters */
#define LNV_GL_TEXTURE_2D                  0x0DE1u
#define LNV_GL_TEXTURE_2D_ARRAY            0x8C1Au
#define LNV_GL_TEXTURE_CUBE_MAP            0x8513u
#define LNV_GL_TEXTURE_CUBE_MAP_POSITIVE_X 0x8515u
#define LNV_GL_TEXTURE_CUBE_MAP_ARRAY      0x9009u
#define LNV_GL_TEXTURE0                    0x84C0u

#define LNV_GL_TEXTURE_MAG_FILTER   0x2800u
#define LNV_GL_TEXTURE_MIN_FILTER   0x2801u
#define LNV_GL_TEXTURE_WRAP_S       0x2802u
#define LNV_GL_TEXTURE_WRAP_T       0x2803u
#define LNV_GL_TEXTURE_WRAP_R       0x8072u
#define LNV_GL_TEXTURE_MIN_LOD      0x813Au
#define LNV_GL_TEXTURE_MAX_LOD      0x813Bu
#define LNV_GL_TEXTURE_BASE_LEVEL   0x813Cu
#define LNV_GL_TEXTURE_MAX_LEVEL    0x813Du
#define LNV_GL_TEXTURE_COMPARE_MODE 0x884Cu
#define LNV_GL_TEXTURE_COMPARE_FUNC 0x884Du
#define LNV_GL_COMPARE_REF_TO_TEXTURE 0x884Eu
#define LNV_GL_NONE                 0x0000u

#define LNV_GL_NEAREST                0x2600u
#define LNV_GL_LINEAR                 0x2601u
#define LNV_GL_NEAREST_MIPMAP_NEAREST 0x2700u
#define LNV_GL_LINEAR_MIPMAP_NEAREST  0x2701u
#define LNV_GL_NEAREST_MIPMAP_LINEAR  0x2702u
#define LNV_GL_LINEAR_MIPMAP_LINEAR   0x2703u

#define LNV_GL_REPEAT          0x2901u
#define LNV_GL_CLAMP_TO_EDGE   0x812Fu
#define LNV_GL_MIRRORED_REPEAT 0x8370u

/* Formats & internal formats */
#define LNV_GL_RED             0x1903u
#define LNV_GL_RG              0x8227u
#define LNV_GL_RGBA            0x1908u
#define LNV_GL_BGRA            0x80E1u
#define LNV_GL_RED_INTEGER     0x8D94u
#define LNV_GL_RGBA_INTEGER    0x8D99u
#define LNV_GL_DEPTH_COMPONENT 0x1902u
#define LNV_GL_DEPTH_STENCIL   0x84F9u

#define LNV_GL_R8                  0x8229u
#define LNV_GL_RG8                 0x822Bu
#define LNV_GL_RGBA8               0x8058u
#define LNV_GL_SRGB8_ALPHA8        0x8C43u
#define LNV_GL_BGRA8_EXT           0x93A1u
#define LNV_GL_R16F                0x822Du
#define LNV_GL_RG16F               0x822Fu
#define LNV_GL_RGBA16F             0x881Au
#define LNV_GL_R32F                0x822Eu
#define LNV_GL_RG32F               0x8230u
#define LNV_GL_RGBA32F             0x8814u
#define LNV_GL_R32UI               0x8236u
#define LNV_GL_R16                 0x822Au
#define LNV_GL_RG16                0x822Cu
#define LNV_GL_DEPTH_COMPONENT16   0x81A5u
#define LNV_GL_DEPTH24_STENCIL8    0x88F0u
#define LNV_GL_DEPTH_COMPONENT32F  0x8CACu
#define LNV_GL_DEPTH32F_STENCIL8   0x8CADu

/* Framebuffers & Renderbuffers */
#define LNV_GL_FRAMEBUFFER         0x8D40u
#define LNV_GL_READ_FRAMEBUFFER    0x8CA8u
#define LNV_GL_DRAW_FRAMEBUFFER    0x8CA9u
#define LNV_GL_RENDERBUFFER        0x8D41u
#define LNV_GL_COLOR_ATTACHMENT0   0x8CE0u
#define LNV_GL_DEPTH_ATTACHMENT    0x8D00u
#define LNV_GL_STENCIL_ATTACHMENT  0x8D20u
#define LNV_GL_DEPTH_STENCIL_ATTACHMENT 0x821Au
#define LNV_GL_FRAMEBUFFER_COMPLETE     0x8CD5u
#define LNV_GL_COLOR               0x1800u
#define LNV_GL_DEPTH               0x1801u
#define LNV_GL_STENCIL             0x1802u

/* Raster / blend / depth / stencil / topology */
#define LNV_GL_POINTS          0x0000u
#define LNV_GL_LINES           0x0001u
#define LNV_GL_LINE_STRIP      0x0003u
#define LNV_GL_TRIANGLES       0x0004u
#define LNV_GL_TRIANGLE_STRIP  0x0005u

#define LNV_GL_ZERO                     0x0000u
#define LNV_GL_ONE                      0x0001u
#define LNV_GL_SRC_COLOR                0x0300u
#define LNV_GL_ONE_MINUS_SRC_COLOR      0x0301u
#define LNV_GL_SRC_ALPHA                0x0302u
#define LNV_GL_ONE_MINUS_SRC_ALPHA      0x0303u
#define LNV_GL_DST_ALPHA                0x0304u
#define LNV_GL_ONE_MINUS_DST_ALPHA      0x0305u
#define LNV_GL_DST_COLOR                0x0306u
#define LNV_GL_ONE_MINUS_DST_COLOR      0x0307u

#define LNV_GL_FUNC_ADD                 0x8006u
#define LNV_GL_MIN                      0x8007u
#define LNV_GL_MAX                      0x8008u
#define LNV_GL_FUNC_SUBTRACT            0x800Au
#define LNV_GL_FUNC_REVERSE_SUBTRACT    0x800Bu

#define LNV_GL_FRONT            0x0404u
#define LNV_GL_BACK             0x0405u
#define LNV_GL_FRONT_AND_BACK   0x0408u
#define LNV_GL_CW               0x0900u
#define LNV_GL_CCW              0x0901u

#define LNV_GL_KEEP             0x1E00u
#define LNV_GL_REPLACE          0x1E01u
#define LNV_GL_INCR             0x1E02u
#define LNV_GL_DECR             0x1E03u
#define LNV_GL_INVERT           0x150Au
#define LNV_GL_INCR_WRAP        0x8507u
#define LNV_GL_DECR_WRAP        0x8508u

#define LNV_GL_POLYGON_OFFSET_FILL 0x8037u
#define LNV_GL_SCISSOR_TEST        0x0C11u
#define LNV_GL_BLEND               0x0BE2u
#define LNV_GL_CULL_FACE           0x0B44u
#define LNV_GL_DEPTH_TEST          0x0B71u
#define LNV_GL_STENCIL_TEST        0x0B90u
#define LNV_GL_DITHER              0x0BD0u
#define LNV_GL_FRAMEBUFFER_SRGB    0x8DB9u
#define LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS 0x884Fu
#define LNV_GL_NEVER    0x0200u
#define LNV_GL_LESS     0x0201u
#define LNV_GL_EQUAL    0x0202u
#define LNV_GL_LEQUAL   0x0203u
#define LNV_GL_GREATER  0x0204u
#define LNV_GL_NOTEQUAL 0x0205u
#define LNV_GL_GEQUAL   0x0206u
#define LNV_GL_ALWAYS   0x0207u

/* Shaders & programs */
#define LNV_GL_FRAGMENT_SHADER  0x8B30u
#define LNV_GL_VERTEX_SHADER    0x8B31u
#define LNV_GL_COMPILE_STATUS   0x8B81u
#define LNV_GL_LINK_STATUS      0x8B82u
#define LNV_GL_INFO_LOG_LENGTH  0x8B84u
#define LNV_GL_ACTIVE_UNIFORMS  0x8B86u
#define LNV_GL_INVALID_INDEX    0xFFFFFFFFu

/* Sync objects */
#define LNV_GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117u
#define LNV_GL_SYNC_FLUSH_COMMANDS_BIT    0x00000001u
#define LNV_GL_ALREADY_SIGNALED           0x911Au
#define LNV_GL_TIMEOUT_EXPIRED            0x911Bu
#define LNV_GL_CONDITION_SATISFIED        0x911Cu
#define LNV_GL_WAIT_FAILED                0x911Du

/* Clip control */
#define LNV_GL_LOWER_LEFT    0x8CA1u
#define LNV_GL_ZERO_TO_ONE   0x935Fu
#define LNV_GL_NEGATIVE_ONE_TO_ONE 0x935Eu
#define LNV_GL_CLIP_ORIGIN     0x935Cu
#define LNV_GL_CLIP_DEPTH_MODE 0x935Du

/* State save/restore queries (ADR-0020 §6.2) */
#define LNV_GL_VERTEX_ARRAY_BINDING           0x85B5u
#define LNV_GL_CURRENT_PROGRAM                0x8B8Du
#define LNV_GL_DRAW_FRAMEBUFFER_BINDING       0x8CA6u
#define LNV_GL_READ_FRAMEBUFFER_BINDING       0x8CAAu
#define LNV_GL_ARRAY_BUFFER_BINDING           0x8894u
#define LNV_GL_ELEMENT_ARRAY_BUFFER_BINDING   0x8895u
#define LNV_GL_PIXEL_PACK_BUFFER_BINDING      0x88EDu
#define LNV_GL_PIXEL_UNPACK_BUFFER_BINDING    0x88EFu
#define LNV_GL_COPY_READ_BUFFER_BINDING       0x8F36u
#define LNV_GL_COPY_WRITE_BUFFER_BINDING      0x8F37u
#define LNV_GL_UNIFORM_BUFFER_BINDING         0x8A28u
#define LNV_GL_UNIFORM_BUFFER_START           0x8A29u
#define LNV_GL_UNIFORM_BUFFER_SIZE            0x8A2Au
#define LNV_GL_VIEWPORT                       0x0BA2u
#define LNV_GL_DEPTH_RANGE                    0x0B70u
#define LNV_GL_SCISSOR_BOX                    0x0C10u
#define LNV_GL_BLEND_SRC_RGB                  0x80C9u
#define LNV_GL_BLEND_DST_RGB                  0x80C8u
#define LNV_GL_BLEND_SRC_ALPHA                0x80CBu
#define LNV_GL_BLEND_DST_ALPHA                0x80CAu
#define LNV_GL_BLEND_EQUATION_RGB             0x8009u
#define LNV_GL_BLEND_EQUATION_ALPHA           0x883Du
#define LNV_GL_BLEND_COLOR                    0x8005u
#define LNV_GL_COLOR_WRITEMASK                0x0C23u
#define LNV_GL_CULL_FACE_MODE                 0x0B45u
#define LNV_GL_FRONT_FACE                     0x0B46u
#define LNV_GL_DEPTH_FUNC                     0x0B74u
#define LNV_GL_DEPTH_WRITEMASK                0x0B72u
#define LNV_GL_POLYGON_OFFSET_FACTOR          0x8038u
#define LNV_GL_POLYGON_OFFSET_UNITS           0x2A00u
#define LNV_GL_STENCIL_FUNC                   0x0B92u
#define LNV_GL_STENCIL_REF                    0x0B97u
#define LNV_GL_STENCIL_VALUE_MASK             0x0B93u
#define LNV_GL_STENCIL_FAIL                   0x0B94u
#define LNV_GL_STENCIL_PASS_DEPTH_FAIL        0x0B95u
#define LNV_GL_STENCIL_PASS_DEPTH_PASS        0x0B96u
#define LNV_GL_STENCIL_WRITEMASK              0x0B98u
#define LNV_GL_STENCIL_BACK_FUNC              0x8800u
#define LNV_GL_STENCIL_BACK_REF               0x8CA3u
#define LNV_GL_STENCIL_BACK_VALUE_MASK        0x8CA4u
#define LNV_GL_STENCIL_BACK_FAIL              0x8801u
#define LNV_GL_STENCIL_BACK_PASS_DEPTH_FAIL   0x8802u
#define LNV_GL_STENCIL_BACK_PASS_DEPTH_PASS   0x8803u
#define LNV_GL_STENCIL_BACK_WRITEMASK         0x8CA5u
#define LNV_GL_ACTIVE_TEXTURE                 0x84E0u
#define LNV_GL_TEXTURE_BINDING_2D             0x8069u
#define LNV_GL_TEXTURE_BINDING_2D_ARRAY       0x8C1Du
#define LNV_GL_TEXTURE_BINDING_CUBE_MAP       0x8514u
#define LNV_GL_TEXTURE_BINDING_CUBE_MAP_ARRAY 0x900Au
#define LNV_GL_SAMPLER_BINDING                0x8919u

/* ==== Function pointer table ================================================================== */

typedef struct LnvGlProcs_ {
    /* Core queries & state */
    LnvGLenum (LNV_GL_APIENTRY *GetError)(void);
    const LnvGLubyte *(LNV_GL_APIENTRY *GetString)(LnvGLenum name);
    const LnvGLubyte *(LNV_GL_APIENTRY *GetStringi)(LnvGLenum name, LnvGLuint index);
    void (LNV_GL_APIENTRY *GetIntegerv)(LnvGLenum pname, LnvGLint *data);
    void (LNV_GL_APIENTRY *GetFloatv)(LnvGLenum pname, LnvGLfloat *data);
    void (LNV_GL_APIENTRY *GetBooleanv)(LnvGLenum pname, LnvGLboolean *data);
    void (LNV_GL_APIENTRY *GetIntegeri_v)(LnvGLenum target, LnvGLuint index, LnvGLint *data);
    void (LNV_GL_APIENTRY *GetInteger64i_v)(LnvGLenum target, LnvGLuint index, LnvGLint64 *data);
    LnvGLboolean (LNV_GL_APIENTRY *IsEnabled)(LnvGLenum cap);
    LnvGLboolean (LNV_GL_APIENTRY *IsEnabledi)(LnvGLenum target, LnvGLuint index);
    void (LNV_GL_APIENTRY *GetBooleani_v)(LnvGLenum target, LnvGLuint index, LnvGLboolean *data);
    void (LNV_GL_APIENTRY *Enable)(LnvGLenum cap);
    void (LNV_GL_APIENTRY *Disable)(LnvGLenum cap);
    void (LNV_GL_APIENTRY *Flush)(void);
    void (LNV_GL_APIENTRY *Finish)(void);
    void (LNV_GL_APIENTRY *Viewport)(LnvGLint x, LnvGLint y, LnvGLsizei width, LnvGLsizei height);
    void (LNV_GL_APIENTRY *DepthRangef)(LnvGLfloat n, LnvGLfloat f);
    void (LNV_GL_APIENTRY *DepthRange)(double n, double f);
    void (LNV_GL_APIENTRY *PolygonOffset)(LnvGLfloat factor, LnvGLfloat units);
    void (LNV_GL_APIENTRY *Scissor)(LnvGLint x, LnvGLint y, LnvGLsizei width, LnvGLsizei height);
    void (LNV_GL_APIENTRY *ColorMask)(LnvGLboolean r, LnvGLboolean g, LnvGLboolean b, LnvGLboolean a);
    void (LNV_GL_APIENTRY *DepthMask)(LnvGLboolean flag);
    void (LNV_GL_APIENTRY *StencilMask)(LnvGLuint mask);
    void (LNV_GL_APIENTRY *ClearColor)(LnvGLfloat r, LnvGLfloat g, LnvGLfloat b, LnvGLfloat a);
    void (LNV_GL_APIENTRY *ClearDepthf)(LnvGLfloat d);
    void (LNV_GL_APIENTRY *ClearStencil)(LnvGLint s);
    void (LNV_GL_APIENTRY *Clear)(LnvGLbitfield mask);
    void (LNV_GL_APIENTRY *ClearBufferfv)(LnvGLenum buffer, LnvGLint drawbuffer, const LnvGLfloat *value);
    void (LNV_GL_APIENTRY *ClearBufferuiv)(LnvGLenum buffer, LnvGLint drawbuffer, const LnvGLuint *value);
    void (LNV_GL_APIENTRY *ClearBufferfi)(LnvGLenum buffer, LnvGLint drawbuffer, LnvGLfloat depth, LnvGLint stencil);
    void (LNV_GL_APIENTRY *BlendFuncSeparate)(LnvGLenum srgb, LnvGLenum drgb, LnvGLenum sa, LnvGLenum da);
    void (LNV_GL_APIENTRY *BlendEquationSeparate)(LnvGLenum modeRGB, LnvGLenum modeAlpha);
    void (LNV_GL_APIENTRY *BlendColor)(LnvGLfloat r, LnvGLfloat g, LnvGLfloat b, LnvGLfloat a);
    void (LNV_GL_APIENTRY *CullFace)(LnvGLenum mode);
    void (LNV_GL_APIENTRY *FrontFace)(LnvGLenum mode);
    void (LNV_GL_APIENTRY *DepthFunc)(LnvGLenum func);
    void (LNV_GL_APIENTRY *StencilFuncSeparate)(LnvGLenum face, LnvGLenum func, LnvGLint ref, LnvGLuint mask);
    void (LNV_GL_APIENTRY *StencilOpSeparate)(LnvGLenum face, LnvGLenum sfail, LnvGLenum dpfail, LnvGLenum dppass);
    void (LNV_GL_APIENTRY *StencilMaskSeparate)(LnvGLenum face, LnvGLuint mask);
    void (LNV_GL_APIENTRY *PixelStorei)(LnvGLenum pname, LnvGLint param);

    /* Buffers */
    void (LNV_GL_APIENTRY *GenBuffers)(LnvGLsizei n, LnvGLuint *buffers);
    void (LNV_GL_APIENTRY *DeleteBuffers)(LnvGLsizei n, const LnvGLuint *buffers);
    void (LNV_GL_APIENTRY *BindBuffer)(LnvGLenum target, LnvGLuint buffer);
    void (LNV_GL_APIENTRY *BindBufferBase)(LnvGLenum target, LnvGLuint index, LnvGLuint buffer);
    void (LNV_GL_APIENTRY *BindBufferRange)(LnvGLenum target, LnvGLuint index, LnvGLuint buffer,
                                            LnvGLintptr offset, LnvGLsizeiptr size);
    void (LNV_GL_APIENTRY *BufferData)(LnvGLenum target, LnvGLsizeiptr size, const void *data, LnvGLenum usage);
    void (LNV_GL_APIENTRY *BufferSubData)(LnvGLenum target, LnvGLintptr offset, LnvGLsizeiptr size, const void *data);
    void (LNV_GL_APIENTRY *CopyBufferSubData)(LnvGLenum readTarget, LnvGLenum writeTarget,
                                              LnvGLintptr readOffset, LnvGLintptr writeOffset, LnvGLsizeiptr size);
    void *(LNV_GL_APIENTRY *MapBufferRange)(LnvGLenum target, LnvGLintptr offset, LnvGLsizeiptr length, LnvGLbitfield access);
    LnvGLboolean (LNV_GL_APIENTRY *UnmapBuffer)(LnvGLenum target);

    /* Vertex arrays & drawing */
    void (LNV_GL_APIENTRY *GenVertexArrays)(LnvGLsizei n, LnvGLuint *arrays);
    void (LNV_GL_APIENTRY *DeleteVertexArrays)(LnvGLsizei n, const LnvGLuint *arrays);
    void (LNV_GL_APIENTRY *BindVertexArray)(LnvGLuint array);
    void (LNV_GL_APIENTRY *EnableVertexAttribArray)(LnvGLuint index);
    void (LNV_GL_APIENTRY *DisableVertexAttribArray)(LnvGLuint index);
    void (LNV_GL_APIENTRY *VertexAttribPointer)(LnvGLuint index, LnvGLint size, LnvGLenum type,
                                                LnvGLboolean normalized, LnvGLsizei stride, const void *pointer);
    void (LNV_GL_APIENTRY *VertexAttribIPointer)(LnvGLuint index, LnvGLint size, LnvGLenum type,
                                                 LnvGLsizei stride, const void *pointer);
    void (LNV_GL_APIENTRY *VertexAttribDivisor)(LnvGLuint index, LnvGLuint divisor);
    void (LNV_GL_APIENTRY *DrawArraysInstanced)(LnvGLenum mode, LnvGLint first, LnvGLsizei count, LnvGLsizei instancecount);
    void (LNV_GL_APIENTRY *DrawElementsInstanced)(LnvGLenum mode, LnvGLsizei count, LnvGLenum type,
                                                  const void *indices, LnvGLsizei instancecount);

    /* Textures & samplers */
    void (LNV_GL_APIENTRY *GenTextures)(LnvGLsizei n, LnvGLuint *textures);
    void (LNV_GL_APIENTRY *DeleteTextures)(LnvGLsizei n, const LnvGLuint *textures);
    void (LNV_GL_APIENTRY *ActiveTexture)(LnvGLenum texture);
    void (LNV_GL_APIENTRY *BindTexture)(LnvGLenum target, LnvGLuint texture);
    void (LNV_GL_APIENTRY *TexParameteri)(LnvGLenum target, LnvGLenum pname, LnvGLint param);
    void (LNV_GL_APIENTRY *TexStorage2D)(LnvGLenum target, LnvGLsizei levels, LnvGLenum internalformat,
                                         LnvGLsizei width, LnvGLsizei height);
    void (LNV_GL_APIENTRY *TexStorage3D)(LnvGLenum target, LnvGLsizei levels, LnvGLenum internalformat,
                                         LnvGLsizei width, LnvGLsizei height, LnvGLsizei depth);
    void (LNV_GL_APIENTRY *TexImage2D)(LnvGLenum target, LnvGLint level, LnvGLint internalformat,
                                       LnvGLsizei width, LnvGLsizei height, LnvGLint border,
                                       LnvGLenum format, LnvGLenum type, const void *pixels);
    void (LNV_GL_APIENTRY *TexImage3D)(LnvGLenum target, LnvGLint level, LnvGLint internalformat,
                                       LnvGLsizei width, LnvGLsizei height, LnvGLsizei depth, LnvGLint border,
                                       LnvGLenum format, LnvGLenum type, const void *pixels);
    void (LNV_GL_APIENTRY *TexSubImage2D)(LnvGLenum target, LnvGLint level, LnvGLint xoffset, LnvGLint yoffset,
                                          LnvGLsizei width, LnvGLsizei height, LnvGLenum format, LnvGLenum type,
                                          const void *pixels);
    void (LNV_GL_APIENTRY *TexSubImage3D)(LnvGLenum target, LnvGLint level, LnvGLint xoffset, LnvGLint yoffset,
                                          LnvGLint zoffset, LnvGLsizei width, LnvGLsizei height, LnvGLsizei depth,
                                          LnvGLenum format, LnvGLenum type, const void *pixels);
    void (LNV_GL_APIENTRY *ReadPixels)(LnvGLint x, LnvGLint y, LnvGLsizei width, LnvGLsizei height,
                                       LnvGLenum format, LnvGLenum type, void *pixels);
    void (LNV_GL_APIENTRY *GenSamplers)(LnvGLsizei n, LnvGLuint *samplers);
    void (LNV_GL_APIENTRY *DeleteSamplers)(LnvGLsizei n, const LnvGLuint *samplers);
    void (LNV_GL_APIENTRY *BindSampler)(LnvGLuint unit, LnvGLuint sampler);
    void (LNV_GL_APIENTRY *SamplerParameteri)(LnvGLuint sampler, LnvGLenum pname, LnvGLint param);
    void (LNV_GL_APIENTRY *SamplerParameterf)(LnvGLuint sampler, LnvGLenum pname, LnvGLfloat param);

    /* Framebuffers & renderbuffers */
    void (LNV_GL_APIENTRY *GenFramebuffers)(LnvGLsizei n, LnvGLuint *framebuffers);
    void (LNV_GL_APIENTRY *DeleteFramebuffers)(LnvGLsizei n, const LnvGLuint *framebuffers);
    void (LNV_GL_APIENTRY *BindFramebuffer)(LnvGLenum target, LnvGLuint framebuffer);
    LnvGLenum (LNV_GL_APIENTRY *CheckFramebufferStatus)(LnvGLenum target);
    void (LNV_GL_APIENTRY *FramebufferTexture2D)(LnvGLenum target, LnvGLenum attachment, LnvGLenum textarget,
                                                 LnvGLuint texture, LnvGLint level);
    void (LNV_GL_APIENTRY *FramebufferTextureLayer)(LnvGLenum target, LnvGLenum attachment, LnvGLuint texture,
                                                    LnvGLint level, LnvGLint layer);
    void (LNV_GL_APIENTRY *FramebufferRenderbuffer)(LnvGLenum target, LnvGLenum attachment, LnvGLenum rbt,
                                                    LnvGLuint renderbuffer);
    void (LNV_GL_APIENTRY *DrawBuffers)(LnvGLsizei n, const LnvGLenum *bufs);
    void (LNV_GL_APIENTRY *ReadBuffer)(LnvGLenum src);
    void (LNV_GL_APIENTRY *BlitFramebuffer)(LnvGLint sx0, LnvGLint sy0, LnvGLint sx1, LnvGLint sy1,
                                            LnvGLint dx0, LnvGLint dy0, LnvGLint dx1, LnvGLint dy1,
                                            LnvGLbitfield mask, LnvGLenum filter);
    void (LNV_GL_APIENTRY *GenRenderbuffers)(LnvGLsizei n, LnvGLuint *renderbuffers);
    void (LNV_GL_APIENTRY *DeleteRenderbuffers)(LnvGLsizei n, const LnvGLuint *renderbuffers);
    void (LNV_GL_APIENTRY *BindRenderbuffer)(LnvGLenum target, LnvGLuint renderbuffer);
    void (LNV_GL_APIENTRY *RenderbufferStorage)(LnvGLenum target, LnvGLenum internalformat,
                                                LnvGLsizei width, LnvGLsizei height);
    void (LNV_GL_APIENTRY *RenderbufferStorageMultisample)(LnvGLenum target, LnvGLsizei samples,
                                                           LnvGLenum internalformat, LnvGLsizei width, LnvGLsizei height);

    /* Shaders & programs */
    LnvGLuint (LNV_GL_APIENTRY *CreateShader)(LnvGLenum type);
    void (LNV_GL_APIENTRY *DeleteShader)(LnvGLuint shader);
    void (LNV_GL_APIENTRY *ShaderSource)(LnvGLuint shader, LnvGLsizei count, const LnvGLchar *const *string,
                                         const LnvGLint *length);
    void (LNV_GL_APIENTRY *CompileShader)(LnvGLuint shader);
    void (LNV_GL_APIENTRY *GetShaderiv)(LnvGLuint shader, LnvGLenum pname, LnvGLint *params);
    void (LNV_GL_APIENTRY *GetShaderInfoLog)(LnvGLuint shader, LnvGLsizei bufSize, LnvGLsizei *length, LnvGLchar *infoLog);
    LnvGLuint (LNV_GL_APIENTRY *CreateProgram)(void);
    void (LNV_GL_APIENTRY *DeleteProgram)(LnvGLuint program);
    void (LNV_GL_APIENTRY *AttachShader)(LnvGLuint program, LnvGLuint shader);
    void (LNV_GL_APIENTRY *LinkProgram)(LnvGLuint program);
    void (LNV_GL_APIENTRY *GetProgramiv)(LnvGLuint program, LnvGLenum pname, LnvGLint *params);
    void (LNV_GL_APIENTRY *GetProgramInfoLog)(LnvGLuint program, LnvGLsizei bufSize, LnvGLsizei *length, LnvGLchar *infoLog);
    void (LNV_GL_APIENTRY *UseProgram)(LnvGLuint program);
    LnvGLuint (LNV_GL_APIENTRY *GetUniformBlockIndex)(LnvGLuint program, const LnvGLchar *uniformBlockName);
    void (LNV_GL_APIENTRY *UniformBlockBinding)(LnvGLuint program, LnvGLuint uniformBlockIndex, LnvGLuint uniformBlockBinding);
    LnvGLint (LNV_GL_APIENTRY *GetUniformLocation)(LnvGLuint program, const LnvGLchar *name);
    void (LNV_GL_APIENTRY *GetActiveUniform)(LnvGLuint program, LnvGLuint index, LnvGLsizei bufSize, LnvGLsizei *length,
                                             LnvGLint *size, LnvGLenum *type, LnvGLchar *name);
    void (LNV_GL_APIENTRY *Uniform1i)(LnvGLint location, LnvGLint v0);
    void (LNV_GL_APIENTRY *Uniform4fv)(LnvGLint location, LnvGLsizei count, const LnvGLfloat *value);

    /* Sync */
    LnvGLsync (LNV_GL_APIENTRY *FenceSync)(LnvGLenum condition, LnvGLbitfield flags);
    void (LNV_GL_APIENTRY *DeleteSync)(LnvGLsync sync);
    LnvGLenum (LNV_GL_APIENTRY *ClientWaitSync)(LnvGLsync sync, LnvGLbitfield flags, LnvGLuint64 timeout);

    /* Optional extension / desktop-version entry points */
    void (LNV_GL_APIENTRY *ClearDepth)(double d);
    void (LNV_GL_APIENTRY *ClipControl)(LnvGLenum origin, LnvGLenum depth);
    void (LNV_GL_APIENTRY *DrawElementsInstancedBaseVertex)(LnvGLenum mode, LnvGLsizei count, LnvGLenum type,
                                                            const void *indices, LnvGLsizei instancecount,
                                                            LnvGLint basevertex);
    void (LNV_GL_APIENTRY *Enablei)(LnvGLenum target, LnvGLuint index);
    void (LNV_GL_APIENTRY *Disablei)(LnvGLenum target, LnvGLuint index);
    void (LNV_GL_APIENTRY *BlendFuncSeparatei)(LnvGLuint buf, LnvGLenum srgb, LnvGLenum drgb, LnvGLenum sa, LnvGLenum da);
    void (LNV_GL_APIENTRY *BlendEquationSeparatei)(LnvGLuint buf, LnvGLenum modeRGB, LnvGLenum modeAlpha);
    void (LNV_GL_APIENTRY *ColorMaski)(LnvGLuint buf, LnvGLboolean r, LnvGLboolean g, LnvGLboolean b, LnvGLboolean a);
    void (LNV_GL_APIENTRY *InvalidateFramebuffer)(LnvGLenum target, LnvGLsizei numAttachments,
                                                  const LnvGLenum *attachments);
    void (LNV_GL_APIENTRY *GetInternalformativ)(LnvGLenum target, LnvGLenum internalformat, LnvGLenum pname,
                                                LnvGLsizei bufSize, LnvGLint *params);
    LnvGLenum (LNV_GL_APIENTRY *GetGraphicsResetStatus)(void);
    void (LNV_GL_APIENTRY *GenQueries)(LnvGLsizei n, LnvGLuint *ids);
    void (LNV_GL_APIENTRY *DeleteQueries)(LnvGLsizei n, const LnvGLuint *ids);
    void (LNV_GL_APIENTRY *QueryCounter)(LnvGLuint id, LnvGLenum target);
    void (LNV_GL_APIENTRY *GetQueryiv)(LnvGLenum target, LnvGLenum pname, LnvGLint *params);
    void (LNV_GL_APIENTRY *GetQueryObjectui64v)(LnvGLuint id, LnvGLenum pname, LnvGLuint64 *params);
} LnvGlProcs_;

typedef struct LnvGlProbe_ {
    bool is_es;
    int major;
    int minor;
    bool software;
    char renderer[128];
    char vendor[64];
    char version[128];
    /* Core limits */
    uint32_t max_texture_2d;
    uint32_t max_array_layers;
    uint32_t max_cube_size;
    uint32_t max_uniform_block_size;
    uint32_t max_vs_uniform_blocks;
    uint32_t max_fs_uniform_blocks;
    uint32_t max_vs_textures;
    uint32_t max_fs_textures;
    uint32_t max_color_attachments;
    uint32_t max_draw_buffers;
    uint32_t max_msaa_samples;
    uint32_t max_integer_samples;
    uint32_t uniform_offset_alignment;
    uint32_t max_anisotropy;
    /* Optional feature/extension flags */
    bool has_tex_storage;
    bool has_clip_control;
    bool has_base_vertex;
    bool has_independent_blend;
    bool has_anisotropy;
    bool has_cube_array;
    bool has_bgra8;
    bool has_bgra8_storage;
    bool has_norm16;
    bool has_color_buffer_float;
    bool has_color_buffer_half_float;
    bool has_float_blend;
    bool has_texture_float_linear;
    bool has_texture_half_float_linear;
    uint32_t timestamp_bits;         /* of GL_TIMESTAMP, in ns; 0: there are none, or too few to be of use */
} LnvGlProbe_;

typedef void *(*LnvGlGetProcFn_)(const char *name, void *user);

typedef struct LnvGlPlatformCtx_ LnvGlPlatformCtx_;
struct LnvGlPlatformCtx_ {
    bool is_es;
    bool has_robustness;
    bool has_srgb_swapchain;
    bool has_p3_swapchain;       /* swapchain_set_p3 can work, on an Android window */
    bool has_transparent_swapchain; /* Linux GLX/EGL: driver exposes 32-bit/alpha-8 window config (RFC-0030) */
    bool has_window_surface;
    bool has_display_times;      /* swapchain_wait and the two for feedback do something */
    LnvGlGetProcFn_ get_proc;
    void *get_proc_user;
    void (*destroy)(LnvGlPlatformCtx_ *self);
    bool (*is_current)(LnvGlPlatformCtx_ *self);
    bool (*make_current)(LnvGlPlatformCtx_ *self);
    /* Optional swapchain surface hooks (Part 2 / 3b). */
    LnvResult (*swapchain_create)(LnvGlPlatformCtx_ *self, LnvContext *ctx, const LnvNativeSurface *surface,
                                  uint32_t width, uint32_t height, bool srgb, bool premul, void **out_sc);
    void (*swapchain_destroy)(LnvGlPlatformCtx_ *self, void *sc);
    LnvResult (*swapchain_resize)(LnvGlPlatformCtx_ *self, void *sc, uint32_t width, uint32_t height);
    bool (*swapchain_query_size)(LnvGlPlatformCtx_ *self, void *sc, uint32_t *out_w, uint32_t *out_h);
    LnvResult (*swapchain_make_current)(LnvGlPlatformCtx_ *self, LnvContext *ctx, void *sc);
    LnvResult (*swapchain_present)(LnvGlPlatformCtx_ *self, LnvContext *ctx, void *sc);
    /* What is in it is in Display P3 (RFC-0055), with the curve applied, or sRGB again; `srgb` is that of swapchain_create. When it fails the
     * window is as it was. NULL: it stays as it was created. */
    LnvResult (*swapchain_set_p3)(LnvGlPlatformCtx_ *self, LnvContext *ctx, void *sc, bool p3, bool srgb);
    /* When a present is seen, and to wait for that before the next one begins; NULL where nothing says it. */
    LnvResult (*swapchain_wait)(LnvGlPlatformCtx_ *self, void *sc, int64_t timeout_ns);
    LnvResult (*swapchain_set_present_feedback)(LnvGlPlatformCtx_ *self, void *sc, bool enabled, uint64_t present_count);
    uint32_t (*swapchain_poll_present_feedback)(LnvGlPlatformCtx_ *self, void *sc, LnvGpuPresentFeedback *out, uint32_t capacity);
};

LnvResult lnv_gles3_load_and_probe_(LnvContext *ctx, LnvGlGetProcFn_ get_proc, void *user,
                                    LnvGlProcs_ *out_procs, LnvGlProbe_ *out_probe);

#if defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)
LnvResult lnv_gles3_ctx_create_egl_(LnvContext *ctx, uint32_t device_flags,
                                    const LnvNativeSurface *compat_surface, LnvGlPlatformCtx_ **out_ctx);
#endif
#if defined(LNV_PLATFORM_LINUX)
LnvResult lnv_gles3_ctx_create_glx_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx);
bool lnv_gles3_glx_test_xerr_forwarding_(void);
#endif
#if defined(LNV_PLATFORM_WINDOWS)
LnvResult lnv_gles3_ctx_create_wgl_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx);
#endif

/* Internal test-only hooks (not LNV_API; never exported by shared library). */
typedef struct LnvGles3CacheStats_ {
    uint32_t prog_binds;
    uint32_t vao_binds;
    uint32_t buf_binds;
    uint32_t ubo_binds;
    uint32_t tex_binds;
    uint32_t smp_binds;
    uint32_t attrib_updates;
} LnvGles3CacheStats_;

typedef void (*LnvGles3InvalidateFbHook_)(LnvGLenum target, LnvGLsizei count, const LnvGLenum *attachments, void *user);

void lnv_gles3_force_make_current_fail_for_test_(LnvGpuDevice *dev, bool fail);
void lnv_gles3_set_plat_make_current_fail_for_test_(LnvGpuDevice *dev);
bool lnv_gles3_handles_zero_for_test_(const LnvGpuDevice *dev);
void lnv_gles3_force_no_base_vertex_for_test_(LnvGpuDevice *dev, bool disable);
void lnv_gles3_cache_stats_reset_for_test_(LnvGpuDevice *dev);
void lnv_gles3_cache_stats_get_for_test_(const LnvGpuDevice *dev, LnvGles3CacheStats_ *out);
void lnv_gles3_invalidate_cache_for_test_(LnvGpuDevice *dev);
void lnv_gles3_set_embedded_for_test_(LnvGpuDevice *dev, bool embedded);
void lnv_gles3_set_cache_enabled_for_test_(LnvGpuDevice *dev, bool enabled);
void lnv_gles3_set_invalidate_fb_hook_for_test_(LnvGpuDevice *dev, LnvGles3InvalidateFbHook_ fn, void *user);
void lnv_gles3_capture_next_present_for_test_(LnvGpuDevice *dev, unsigned char *dst_top_down, uint32_t w, uint32_t h);
bool lnv_gles3_has_window_surface_for_test_(const LnvGpuDevice *dev);

#endif /* LUNIVECT_SRC_GPU_GLES3_GL_DEFS_H */
