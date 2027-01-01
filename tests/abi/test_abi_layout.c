/*
 * Lunivect 1.0 ABI compile-time struct layout lock (T4S-ABI-01, ADR-0018, RFC-0021).
 * SPDX-License-Identifier: MIT
 *
 * Compiled as both C17 (this file directly) and C++17 (test_abi_layout_cpp.cpp) to prove
 * that every 1.0 stable layout-locked type has identical sizeof, alignof, and field offsets
 * across compilers, C17/C++17 modes, and all Tier 1 64-bit platforms (Windows x64 LLP64,
 * Linux x64 LP64, macOS arm64 LP64, Android arm64 LP64).
 *
 * Coverage:
 *   1. All 6 RFC-0021 structs (5 Group-B host interface tables + LnvGlyphRasterDesc):
 *      size == 0 offset, LNV_*_SIZE_1_0 frozen constants, and every 1.0 field offset.
 *   2. All 6 Group-A stable host interface tables (size-extensible in 1.x):
 *      size == 0 offset, sizeof >= 1.0 baseline, and every 1.0 field offset.
 *   3. All 15 Category-4 stable generative handles: 8-byte layout lock.
 *   4. All Category-3 stable fixed-layout structs and unions across every 1.0 stable
 *      public header (core, gpu, image, render2d, platform, text, animation, audio,
 *      ui, layout, app). Experimental types (media, game2d, timeline, LnvYuvColorSpace,
 *      etc.) are intentionally excluded per specs/1.0-stable-scope.md.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/gpu_d3d12.h"
#include "lunivect/image.h"
#include "lunivect/render2d.h"
#include "lunivect/platform.h"
#include "lunivect/text.h"
#include "lunivect/animation.h"
#include "lunivect/audio.h"
#include "lunivect/ui.h"
#include "lunivect/layout.h"
#include "lunivect/app.h"

#define LNV_ABI_SIZE_ALIGN(T, sz, al)                                       \
    LNV_STATIC_ASSERT(sizeof(T) == (sz), #T " sizeof changed (1.0 ABI)");   \
    LNV_STATIC_ASSERT(LNV_ALIGNOF(T) == (al), #T " alignof changed (1.0 ABI)")

#define LNV_ABI_MIN_SIZE_ALIGN(T, min_sz, al)                                   \
    LNV_STATIC_ASSERT(sizeof(T) >= (min_sz), #T " shrank below 1.0 ABI size");  \
    LNV_STATIC_ASSERT(LNV_ALIGNOF(T) == (al), #T " alignof changed (1.0 ABI)")

#define LNV_ABI_FIELD(T, field, off)                                        \
    LNV_STATIC_ASSERT(offsetof(T, field) == (off), #T "." #field " offset changed (1.0 ABI)")

#define LNV_ABI_HANDLE(T)                                                   \
    LNV_STATIC_ASSERT(sizeof(T) == 8u, #T " generative handle must be 8 bytes (1.0 ABI)")

#define LNV_ABI_SIZE_HEADER(T)                                              \
    LNV_STATIC_ASSERT(offsetof(T, size) == 0u, #T ".size must be at offset 0 (1.0 ABI)"); \
    LNV_STATIC_ASSERT(sizeof(((const T *)0)->size) == 4u, #T ".size must be uint32_t")

/* ============================================================================================
 * 1. RFC-0021: 5 Group-B host interface tables + LnvGlyphRasterDesc (unconditional invariants)
 * ============================================================================================ */

LNV_ABI_SIZE_HEADER(LnvAllocator);
LNV_ABI_SIZE_HEADER(LnvFileSystem);
LNV_ABI_SIZE_HEADER(LnvJobExecutor);
LNV_ABI_SIZE_HEADER(LnvLogSink);
LNV_ABI_SIZE_HEADER(LnvPlatformHostServices);
LNV_ABI_SIZE_HEADER(LnvGlyphRasterDesc);

LNV_STATIC_ASSERT(LNV_ALLOCATOR_SIZE_1_0 <= sizeof(LnvAllocator),
                  "LNV_ALLOCATOR_SIZE_1_0 must not exceed sizeof(LnvAllocator)");
LNV_STATIC_ASSERT(LNV_FILE_SYSTEM_SIZE_1_0 <= sizeof(LnvFileSystem),
                  "LNV_FILE_SYSTEM_SIZE_1_0 must not exceed sizeof(LnvFileSystem)");
LNV_STATIC_ASSERT(LNV_JOB_EXECUTOR_SIZE_1_0 <= sizeof(LnvJobExecutor),
                  "LNV_JOB_EXECUTOR_SIZE_1_0 must not exceed sizeof(LnvJobExecutor)");
LNV_STATIC_ASSERT(LNV_LOG_SINK_SIZE_1_0 <= sizeof(LnvLogSink),
                  "LNV_LOG_SINK_SIZE_1_0 must not exceed sizeof(LnvLogSink)");
LNV_STATIC_ASSERT(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 <= sizeof(LnvPlatformHostServices),
                  "LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 must not exceed sizeof(LnvPlatformHostServices)");
LNV_STATIC_ASSERT(LNV_GLYPH_RASTER_DESC_SIZE_1_0 <= sizeof(LnvGlyphRasterDesc),
                  "LNV_GLYPH_RASTER_DESC_SIZE_1_0 must not exceed sizeof(LnvGlyphRasterDesc)");

/* LnvGlyphRasterDesc contains only 32-bit/8-bit fixed-width fields (identical on 32- and 64-bit). */
LNV_ABI_MIN_SIZE_ALIGN(LnvGlyphRasterDesc, 32u, 4u);
LNV_STATIC_ASSERT(LNV_GLYPH_RASTER_DESC_SIZE_1_0 == 32u, "LNV_GLYPH_RASTER_DESC_SIZE_1_0 frozen at 32");
LNV_ABI_FIELD(LnvGlyphRasterDesc, size, 0u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, size_px, 4u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, subpixel_x, 8u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, synthesis, 12u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, mode, 16u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, hinting, 20u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, foreground, 24u);
LNV_ABI_FIELD(LnvGlyphRasterDesc, palette, 28u);

/* ============================================================================================
 * 2. Group-A stable host interface tables (unconditional size-header invariants)
 * ============================================================================================ */

LNV_ABI_SIZE_HEADER(LnvUiHostServices);
LNV_ABI_SIZE_HEADER(LnvModelVtbl);
LNV_ABI_SIZE_HEADER(LnvListModelVtbl);
LNV_ABI_SIZE_HEADER(LnvListViewDelegate);
LNV_ABI_SIZE_HEADER(LnvWidgetCallbacks);
LNV_ABI_SIZE_HEADER(LnvLayoutResolveHooks);

/* ============================================================================================
 * 3. Category-4 stable generative handles (always 8 bytes)
 * ============================================================================================ */

LNV_ABI_HANDLE(LnvGpuBuffer);
LNV_ABI_HANDLE(LnvGpuTexture);
LNV_ABI_HANDLE(LnvGpuSampler);
LNV_ABI_HANDLE(LnvGpuShader);
LNV_ABI_HANDLE(LnvGpuPipeline);
LNV_ABI_HANDLE(LnvGpuComputePipeline);
LNV_ABI_HANDLE(LnvRender2DShader);
LNV_ABI_HANDLE(LnvRender2DImage);
LNV_ABI_HANDLE(LnvAnim);
LNV_ABI_HANDLE(LnvAudioStream);
LNV_ABI_HANDLE(LnvAudioBus);
LNV_ABI_HANDLE(LnvAudioDsp);
LNV_ABI_HANDLE(LnvAudioTap);
LNV_ABI_HANDLE(LnvNode);
LNV_ABI_HANDLE(LnvCommand);
LNV_ABI_HANDLE(LnvSubscription);

/* ============================================================================================
 * 4. Category-3 pointer-free fixed-layout structs (align <= 4: identical on 32-bit and 64-bit)
 * ============================================================================================ */

/* core/atomic.h & core/thread.h */
LNV_ABI_SIZE_ALIGN(LnvAtomicU32, 4u, 4u);
LNV_ABI_SIZE_ALIGN(LnvOnce, 4u, 4u);
LNV_ABI_SIZE_ALIGN(LnvCpuInfo, 8u, 4u);
LNV_ABI_FIELD(LnvCpuInfo, logical_cores, 0u);
LNV_ABI_FIELD(LnvCpuInfo, physical_cores, 4u);

/* core/event.h */
LNV_ABI_SIZE_ALIGN(LnvKeyEventData, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvWindowEventData, 28u, 4u);

/* core/math.h */
LNV_ABI_SIZE_ALIGN(LnvVec2, 8u, 4u);
LNV_ABI_FIELD(LnvVec2, x, 0u);
LNV_ABI_FIELD(LnvVec2, y, 4u);

LNV_ABI_SIZE_ALIGN(LnvVec3, 12u, 4u);
LNV_ABI_FIELD(LnvVec3, x, 0u);
LNV_ABI_FIELD(LnvVec3, y, 4u);
LNV_ABI_FIELD(LnvVec3, z, 8u);

LNV_ABI_SIZE_ALIGN(LnvVec4, 16u, 4u);
LNV_ABI_FIELD(LnvVec4, x, 0u);
LNV_ABI_FIELD(LnvVec4, y, 4u);
LNV_ABI_FIELD(LnvVec4, z, 8u);
LNV_ABI_FIELD(LnvVec4, w, 12u);

LNV_ABI_SIZE_ALIGN(LnvQuat, 16u, 4u);
LNV_ABI_FIELD(LnvQuat, x, 0u);
LNV_ABI_FIELD(LnvQuat, y, 4u);
LNV_ABI_FIELD(LnvQuat, z, 8u);
LNV_ABI_FIELD(LnvQuat, w, 12u);

LNV_ABI_SIZE_ALIGN(LnvRect, 16u, 4u);
LNV_ABI_FIELD(LnvRect, x, 0u);
LNV_ABI_FIELD(LnvRect, y, 4u);
LNV_ABI_FIELD(LnvRect, w, 8u);
LNV_ABI_FIELD(LnvRect, h, 12u);

LNV_ABI_SIZE_ALIGN(LnvInsets, 16u, 4u);
LNV_ABI_FIELD(LnvInsets, left, 0u);
LNV_ABI_FIELD(LnvInsets, top, 4u);
LNV_ABI_FIELD(LnvInsets, right, 8u);
LNV_ABI_FIELD(LnvInsets, bottom, 12u);

LNV_ABI_SIZE_ALIGN(LnvMat3, 36u, 4u);
LNV_ABI_SIZE_ALIGN(LnvMat4, 64u, 4u);

LNV_ABI_SIZE_ALIGN(LnvColor, 16u, 4u);
LNV_ABI_FIELD(LnvColor, r, 0u);
LNV_ABI_FIELD(LnvColor, g, 4u);
LNV_ABI_FIELD(LnvColor, b, 8u);
LNV_ABI_FIELD(LnvColor, a, 12u);

LNV_ABI_SIZE_ALIGN(LnvColor8, 4u, 1u);
LNV_ABI_FIELD(LnvColor8, r, 0u);
LNV_ABI_FIELD(LnvColor8, g, 1u);
LNV_ABI_FIELD(LnvColor8, b, 2u);
LNV_ABI_FIELD(LnvColor8, a, 3u);

/* gpu.h */
LNV_ABI_SIZE_ALIGN(LnvGpuTextureRegion, 24u, 4u);
LNV_ABI_SIZE_ALIGN(LnvGpuBindingDecl, 20u, 4u);
LNV_ABI_SIZE_ALIGN(LnvGpuVertexBufferLayout, 8u, 4u);
LNV_ABI_FIELD(LnvGpuVertexBufferLayout, stride, 0u);
LNV_ABI_FIELD(LnvGpuVertexBufferLayout, step, 4u);
LNV_ABI_SIZE_ALIGN(LnvGpuVertexAttribute, 16u, 4u);
LNV_ABI_FIELD(LnvGpuVertexAttribute, location, 0u);
LNV_ABI_FIELD(LnvGpuVertexAttribute, format, 4u);
LNV_ABI_FIELD(LnvGpuVertexAttribute, offset, 8u);
LNV_ABI_FIELD(LnvGpuVertexAttribute, buffer, 12u);
LNV_ABI_SIZE_ALIGN(LnvGpuBlendState, 28u, 4u);
LNV_ABI_SIZE_ALIGN(LnvGpuColorTarget, 36u, 4u);
LNV_ABI_SIZE_ALIGN(LnvGpuDrawIndirectArgs, 16u, 4u);
LNV_ABI_FIELD(LnvGpuDrawIndirectArgs, vertex_count, 0u);
LNV_ABI_FIELD(LnvGpuDrawIndirectArgs, instance_count, 4u);
LNV_ABI_FIELD(LnvGpuDrawIndirectArgs, first_vertex, 8u);
LNV_ABI_FIELD(LnvGpuDrawIndirectArgs, first_instance, 12u);
LNV_ABI_SIZE_ALIGN(LnvGpuDrawIndexedIndirectArgs, 20u, 4u);
LNV_ABI_FIELD(LnvGpuDrawIndexedIndirectArgs, index_count, 0u);
LNV_ABI_FIELD(LnvGpuDrawIndexedIndirectArgs, instance_count, 4u);
LNV_ABI_FIELD(LnvGpuDrawIndexedIndirectArgs, first_index, 8u);
LNV_ABI_FIELD(LnvGpuDrawIndexedIndirectArgs, base_vertex, 12u);
LNV_ABI_FIELD(LnvGpuDrawIndexedIndirectArgs, first_instance, 16u);
LNV_ABI_SIZE_ALIGN(LnvGpuDispatchIndirectArgs, 12u, 4u);
LNV_ABI_FIELD(LnvGpuDispatchIndirectArgs, groups_x, 0u);
LNV_ABI_FIELD(LnvGpuDispatchIndirectArgs, groups_y, 4u);
LNV_ABI_FIELD(LnvGpuDispatchIndirectArgs, groups_z, 8u);

/* image.h */
LNV_ABI_SIZE_ALIGN(LnvImageInfo, 16u, 4u);

/* render2d.h */
LNV_ABI_SIZE_ALIGN(LnvCornerRadii, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvGradientStop, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvStroke, 20u, 4u);
LNV_ABI_SIZE_ALIGN(LnvBoxShadow, 20u, 4u);

/* platform.h */
LNV_ABI_SIZE_ALIGN(LnvPlatformCaps, 80u, 4u);
LNV_ABI_FIELD(LnvPlatformCaps, backend, 0u);
LNV_ABI_FIELD(LnvPlatformCaps, backend_name, 4u);
LNV_ABI_FIELD(LnvPlatformCaps, video_driver, 36u);
LNV_ABI_FIELD(LnvPlatformCaps, event_time, 68u);
LNV_ABI_FIELD(LnvPlatformCaps, windows, 72u);
LNV_ABI_FIELD(LnvPlatformCaps, clipboard, 73u);
LNV_ABI_FIELD(LnvPlatformCaps, file_dialogs, 74u);
LNV_ABI_FIELD(LnvPlatformCaps, cursors, 75u);
LNV_ABI_FIELD(LnvPlatformCaps, text_input, 76u);
LNV_ABI_FIELD(LnvPlatformCaps, fullscreen, 77u);
LNV_ABI_SIZE_ALIGN(LnvDisplayInfo, 108u, 4u);

/* text.h */
LNV_ABI_SIZE_ALIGN(LnvFontVariation, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvFontFeature, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvFontMetrics, 36u, 4u);
LNV_ABI_SIZE_ALIGN(LnvTextMetrics, 24u, 4u);
LNV_ABI_SIZE_ALIGN(LnvTextDecorationRect, 28u, 4u);
LNV_ABI_SIZE_ALIGN(LnvTextCaret, 40u, 4u);

/* animation.h (stable base types only; timeline types are experimental) */
LNV_ABI_SIZE_ALIGN(LnvEasing, 28u, 4u);
LNV_ABI_SIZE_ALIGN(LnvSpringParams, 20u, 4u);
LNV_ABI_SIZE_ALIGN(LnvSpringSample, 12u, 4u);
LNV_ABI_SIZE_ALIGN(LnvTransform2D, 24u, 4u);
LNV_ABI_SIZE_ALIGN(LnvAnimValue, 28u, 4u);
LNV_ABI_SIZE_ALIGN(LnvKeyframe, 60u, 4u);

/* audio.h (stable base types only) */
LNV_ABI_SIZE_ALIGN(LnvAudioSpec, 16u, 4u);
LNV_ABI_FIELD(LnvAudioSpec, format, 0u);
LNV_ABI_FIELD(LnvAudioSpec, sample_rate, 4u);
LNV_ABI_FIELD(LnvAudioSpec, channels, 8u);
LNV_ABI_FIELD(LnvAudioSpec, valid_bits, 12u);
LNV_ABI_SIZE_ALIGN(LnvAudioDeviceInfo, 524u, 4u);
LNV_ABI_SIZE_ALIGN(LnvAudioEqBand, 20u, 4u);
LNV_ABI_SIZE_ALIGN(LnvAudioLimiterParams, 12u, 4u);

/* ui.h */
LNV_ABI_SIZE_ALIGN(LnvLength, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvThickness, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvConstraints, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvMeasureResult, 12u, 4u);
LNV_ABI_FIELD(LnvMeasureResult, size, 0u);
LNV_ABI_FIELD(LnvMeasureResult, baseline, 8u);
LNV_ABI_SIZE_ALIGN(LnvFocusEventArgs, 4u, 4u);
LNV_ABI_SIZE_ALIGN(LnvClickEventArgs, 12u, 4u);
LNV_ABI_SIZE_ALIGN(LnvScrollEventArgs, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvShortcut, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvPopupClosedEventArgs, 4u, 4u);
LNV_ABI_SIZE_ALIGN(LnvListChange, 16u, 4u);
LNV_ABI_SIZE_ALIGN(LnvListSelectionEventArgs, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvSplitResizeEventArgs, 12u, 4u);
LNV_ABI_SIZE_ALIGN(LnvDialogCloseEventArgs, 8u, 4u);
LNV_ABI_SIZE_ALIGN(LnvTabChangeEventArgs, 8u, 4u);

/* layout.h */
LNV_ABI_SIZE_ALIGN(LnvLayoutPatchStats, 16u, 4u);

/* ============================================================================================
 * 5. 64-bit ABI locks (Tier 1: Windows x64 LLP64, Linux x64 LP64, macOS arm64, Android arm64)
 *    All public stable structs avoid `long`, so 64-bit sizes/alignments/offsets are identical
 *    across LLP64 and LP64.
 * ============================================================================================ */

#if defined(UINTPTR_MAX) && UINTPTR_MAX == UINT64_MAX

/* ---- 5.1 RFC-0021 Group-B host interface tables (1.0 frozen offsets & MIN_SIZE_1_0) ---- */

LNV_ABI_MIN_SIZE_ALIGN(LnvAllocator, 40u, 8u);
LNV_STATIC_ASSERT(LNV_ALLOCATOR_SIZE_1_0 == 40u, "LNV_ALLOCATOR_SIZE_1_0 frozen at 40 on 64-bit");
LNV_ABI_FIELD(LnvAllocator, size, 0u);
LNV_ABI_FIELD(LnvAllocator, alloc, 8u);
LNV_ABI_FIELD(LnvAllocator, realloc, 16u);
LNV_ABI_FIELD(LnvAllocator, free, 24u);
LNV_ABI_FIELD(LnvAllocator, user, 32u);

LNV_ABI_MIN_SIZE_ALIGN(LnvFileSystem, 72u, 8u);
LNV_STATIC_ASSERT(LNV_FILE_SYSTEM_SIZE_1_0 == 72u, "LNV_FILE_SYSTEM_SIZE_1_0 frozen at 72 on 64-bit");
LNV_ABI_FIELD(LnvFileSystem, size, 0u);
LNV_ABI_FIELD(LnvFileSystem, open_read, 8u);
LNV_ABI_FIELD(LnvFileSystem, read, 16u);
LNV_ABI_FIELD(LnvFileSystem, file_size, 24u);
LNV_ABI_FIELD(LnvFileSystem, close, 32u);
LNV_ABI_FIELD(LnvFileSystem, user, 40u);
LNV_ABI_FIELD(LnvFileSystem, map, 48u);
LNV_ABI_FIELD(LnvFileSystem, unmap, 56u);
LNV_ABI_FIELD(LnvFileSystem, seek, 64u);

LNV_ABI_MIN_SIZE_ALIGN(LnvJobExecutor, 40u, 8u);
LNV_STATIC_ASSERT(LNV_JOB_EXECUTOR_SIZE_1_0 == 40u, "LNV_JOB_EXECUTOR_SIZE_1_0 frozen at 40 on 64-bit");
LNV_ABI_FIELD(LnvJobExecutor, size, 0u);
LNV_ABI_FIELD(LnvJobExecutor, submit, 8u);
LNV_ABI_FIELD(LnvJobExecutor, help, 16u);
LNV_ABI_FIELD(LnvJobExecutor, concurrency, 24u);
LNV_ABI_FIELD(LnvJobExecutor, self, 32u);

LNV_ABI_MIN_SIZE_ALIGN(LnvLogSink, 32u, 8u);
LNV_STATIC_ASSERT(LNV_LOG_SINK_SIZE_1_0 == 28u, "LNV_LOG_SINK_SIZE_1_0 frozen at 28 on 64-bit");
LNV_ABI_FIELD(LnvLogSink, size, 0u);
LNV_ABI_FIELD(LnvLogSink, write, 8u);
LNV_ABI_FIELD(LnvLogSink, user, 16u);
LNV_ABI_FIELD(LnvLogSink, min_level, 24u);

LNV_ABI_MIN_SIZE_ALIGN(LnvPlatformHostServices, 48u, 8u);
LNV_STATIC_ASSERT(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 == 48u,
                  "LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 frozen at 48 on 64-bit");
LNV_ABI_FIELD(LnvPlatformHostServices, size, 0u);
LNV_ABI_FIELD(LnvPlatformHostServices, user, 8u);
LNV_ABI_FIELD(LnvPlatformHostServices, set_clipboard_text, 16u);
LNV_ABI_FIELD(LnvPlatformHostServices, get_clipboard_text, 24u);
LNV_ABI_FIELD(LnvPlatformHostServices, set_cursor, 32u);
LNV_ABI_FIELD(LnvPlatformHostServices, set_text_input, 40u);

/* ---- 5.2 Group-A stable host interface tables (1.0 frozen field offsets; size-extensible) ---- */

LNV_ABI_MIN_SIZE_ALIGN(LnvUiHostServices, 64u, 8u);
LNV_ABI_FIELD(LnvUiHostServices, size, 0u);
LNV_ABI_FIELD(LnvUiHostServices, user, 8u);
LNV_ABI_FIELD(LnvUiHostServices, set_clipboard_text, 16u);
LNV_ABI_FIELD(LnvUiHostServices, get_clipboard_text, 24u);
LNV_ABI_FIELD(LnvUiHostServices, set_cursor, 32u);
LNV_ABI_FIELD(LnvUiHostServices, set_text_input, 40u);
LNV_ABI_FIELD(LnvUiHostServices, open_url, 48u);
LNV_ABI_FIELD(LnvUiHostServices, request_frame, 56u);

LNV_ABI_MIN_SIZE_ALIGN(LnvModelVtbl, 40u, 8u);
LNV_ABI_FIELD(LnvModelVtbl, size, 0u);
LNV_ABI_FIELD(LnvModelVtbl, get, 8u);
LNV_ABI_FIELD(LnvModelVtbl, set, 16u);
LNV_ABI_FIELD(LnvModelVtbl, subscribe, 24u);
LNV_ABI_FIELD(LnvModelVtbl, unsubscribe, 32u);

LNV_ABI_MIN_SIZE_ALIGN(LnvListModelVtbl, 56u, 8u);
LNV_ABI_FIELD(LnvListModelVtbl, size, 0u);
LNV_ABI_FIELD(LnvListModelVtbl, count, 8u);
LNV_ABI_FIELD(LnvListModelVtbl, item_key, 16u);
LNV_ABI_FIELD(LnvListModelVtbl, item_view_type, 24u);
LNV_ABI_FIELD(LnvListModelVtbl, index_of_key, 32u);
LNV_ABI_FIELD(LnvListModelVtbl, subscribe, 40u);
LNV_ABI_FIELD(LnvListModelVtbl, unsubscribe, 48u);

LNV_ABI_MIN_SIZE_ALIGN(LnvListViewDelegate, 40u, 8u);
LNV_ABI_FIELD(LnvListViewDelegate, size, 0u);
LNV_ABI_FIELD(LnvListViewDelegate, create_item, 8u);
LNV_ABI_FIELD(LnvListViewDelegate, bind_item, 16u);
LNV_ABI_FIELD(LnvListViewDelegate, unbind_item, 24u);
LNV_ABI_FIELD(LnvListViewDelegate, user, 32u);

LNV_ABI_MIN_SIZE_ALIGN(LnvWidgetCallbacks, 120u, 8u);
LNV_ABI_FIELD(LnvWidgetCallbacks, size, 0u);
LNV_ABI_FIELD(LnvWidgetCallbacks, init, 8u);
LNV_ABI_FIELD(LnvWidgetCallbacks, fini, 16u);
LNV_ABI_FIELD(LnvWidgetCallbacks, measure, 24u);
LNV_ABI_FIELD(LnvWidgetCallbacks, arrange, 32u);
LNV_ABI_FIELD(LnvWidgetCallbacks, draw, 40u);
LNV_ABI_FIELD(LnvWidgetCallbacks, event, 48u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantics, 56u);
LNV_ABI_FIELD(LnvWidgetCallbacks, property_changed, 64u);
LNV_ABI_FIELD(LnvWidgetCallbacks, hit_test, 72u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantic_virtual_children, 80u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantic_info, 88u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantic_action, 96u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantic_focused_sub_id, 104u);
LNV_ABI_FIELD(LnvWidgetCallbacks, semantic_hit_test_sub_id, 112u);

LNV_ABI_MIN_SIZE_ALIGN(LnvLayoutResolveHooks, 32u, 8u);
LNV_ABI_FIELD(LnvLayoutResolveHooks, size, 0u);
LNV_ABI_FIELD(LnvLayoutResolveHooks, user, 8u);
LNV_ABI_FIELD(LnvLayoutResolveHooks, resolve_image, 16u);
LNV_ABI_FIELD(LnvLayoutResolveHooks, resolve_tr, 24u);

/* ---- 5.3 Category-4 generative handle alignment on 64-bit ---- */

LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuBuffer) == 8u, "LnvGpuBuffer alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuTexture) == 8u, "LnvGpuTexture alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuSampler) == 8u, "LnvGpuSampler alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuShader) == 8u, "LnvGpuShader alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuPipeline) == 8u, "LnvGpuPipeline alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvGpuComputePipeline) == 8u, "LnvGpuComputePipeline alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvRender2DShader) == 8u, "LnvRender2DShader alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvRender2DImage) == 8u, "LnvRender2DImage alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvAnim) == 8u, "LnvAnim alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvAudioStream) == 8u, "LnvAudioStream alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvAudioBus) == 8u, "LnvAudioBus alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvAudioDsp) == 8u, "LnvAudioDsp alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvAudioTap) == 8u, "LnvAudioTap alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvNode) == 8u, "LnvNode alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvCommand) == 8u, "LnvCommand alignof");
LNV_STATIC_ASSERT(LNV_ALIGNOF(LnvSubscription) == 8u, "LnvSubscription alignof");

/* ---- 5.4 Category-3 fixed-layout structs & unions with 8-byte alignment ---- */

/* core/alloc.h */
LNV_ABI_SIZE_ALIGN(LnvAllocStats, 40u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTrackingAllocator, 120u, 8u);
LNV_ABI_FIELD(LnvTrackingAllocator, iface, 0u);
LNV_ABI_FIELD(LnvTrackingAllocator, stats_, 64u);

/* core/atomic.h */
LNV_ABI_SIZE_ALIGN(LnvAtomicU64, 8u, 8u);
LNV_ABI_SIZE_ALIGN(LnvAtomicPtr, 8u, 8u);

/* core/base.h */
LNV_ABI_SIZE_ALIGN(LnvStr, 16u, 8u);
LNV_ABI_FIELD(LnvStr, ptr, 0u);
LNV_ABI_FIELD(LnvStr, len, 8u);

/* core/containers.h */
LNV_ABI_SIZE_ALIGN(LnvVec, 48u, 8u);
LNV_ABI_FIELD(LnvVec, data, 0u);
LNV_ABI_FIELD(LnvVec, count, 8u);
LNV_ABI_FIELD(LnvVec, allocator, 40u);
LNV_ABI_SIZE_ALIGN(LnvHashMapU64, 48u, 8u);
LNV_ABI_FIELD(LnvHashMapU64, keys_, 0u);
LNV_ABI_FIELD(LnvHashMapU64, allocator, 40u);
LNV_ABI_SIZE_ALIGN(LnvSpscRing, 160u, 8u);
LNV_ABI_FIELD(LnvSpscRing, head_, 0u);
LNV_ABI_FIELD(LnvSpscRing, tail_, 64u);
LNV_ABI_FIELD(LnvSpscRing, buffer_, 128u);
LNV_ABI_SIZE_ALIGN(LnvMpmcQueue, 168u, 8u);
LNV_ABI_FIELD(LnvMpmcQueue, enqueue_pos_, 0u);
LNV_ABI_FIELD(LnvMpmcQueue, dequeue_pos_, 64u);
LNV_ABI_FIELD(LnvMpmcQueue, cells_, 128u);

/* core/diag.h */
LNV_ABI_SIZE_ALIGN(LnvDiagSample, 24u, 8u);

/* core/event.h */
LNV_ABI_SIZE_ALIGN(LnvTextEventData, 8u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTextEditingEventData, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvPointerEventData, 56u, 8u);
LNV_ABI_SIZE_ALIGN(LnvDropEventData, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvFileDialogEventData, 32u, 8u);
LNV_ABI_SIZE_ALIGN(LnvUserEventData, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvEvent, 72u, 8u);
LNV_ABI_FIELD(LnvEvent, type, 0u);
LNV_ABI_FIELD(LnvEvent, window_id, 4u);
LNV_ABI_FIELD(LnvEvent, timestamp_ns, 8u);
LNV_ABI_FIELD(LnvEvent, u, 16u);

/* core/fs.h (LnvDirFileSystem is opaque since 2026-12-21 A1) */
LNV_ABI_SIZE_ALIGN(LnvFileView, 40u, 8u);
LNV_ABI_FIELD(LnvFileView, data, 0u);
LNV_ABI_FIELD(LnvFileView, size, 8u);
LNV_ABI_FIELD(LnvFileView, mapped_, 32u);

/* core/job.h */
LNV_ABI_SIZE_ALIGN(LnvJob, 40u, 8u);
LNV_ABI_FIELD(LnvJob, fn, 0u);
LNV_ABI_FIELD(LnvJob, user, 8u);
LNV_ABI_FIELD(LnvJob, priority, 16u);
LNV_ABI_FIELD(LnvJob, group, 24u);
LNV_ABI_FIELD(LnvJob, next_, 32u);
LNV_ABI_SIZE_ALIGN(LnvJobGroup, 144u, 8u);
LNV_ABI_FIELD(LnvJobGroup, pending_, 0u);
LNV_ABI_FIELD(LnvJobGroup, finishing_, 4u);
LNV_ABI_FIELD(LnvJobGroup, waiters_, 8u);
LNV_ABI_FIELD(LnvJobGroup, mutex_, 16u);
LNV_ABI_FIELD(LnvJobGroup, cond_, 80u);

/* core/log.h */
LNV_ABI_SIZE_ALIGN(LnvLogRecord, 72u, 8u);
LNV_ABI_SIZE_ALIGN(LnvLogEvent, 40u, 8u);
LNV_ABI_SIZE_ALIGN(LnvLogRing, 176u, 8u);
LNV_ABI_FIELD(LnvLogRing, ring_, 0u);
LNV_ABI_FIELD(LnvLogRing, dropped_, 160u);
LNV_ABI_FIELD(LnvLogRing, module, 168u);

/* core/memory.h */
LNV_ABI_SIZE_ALIGN(LnvArena, 48u, 8u);
LNV_ABI_FIELD(LnvArena, allocator, 0u);
LNV_ABI_FIELD(LnvArena, total_reserved_, 40u);
LNV_ABI_SIZE_ALIGN(LnvArenaMark, 16u, 8u);
LNV_ABI_FIELD(LnvArenaMark, block_, 0u);
LNV_ABI_FIELD(LnvArenaMark, used_, 8u);
LNV_ABI_SIZE_ALIGN(LnvPool, 64u, 8u);
LNV_ABI_FIELD(LnvPool, allocator, 0u);
LNV_ABI_FIELD(LnvPool, capacity_, 56u);
LNV_ABI_SIZE_ALIGN(LnvHandleTable, 72u, 8u);
LNV_ABI_FIELD(LnvHandleTable, allocator, 0u);
LNV_ABI_FIELD(LnvHandleTable, chunks_, 64u);

/* core/native.h */
LNV_ABI_SIZE_ALIGN(LnvNativeSurface, 40u, 8u);
LNV_ABI_FIELD(LnvNativeSurface, kind, 0u);
LNV_ABI_FIELD(LnvNativeSurface, display, 8u);
LNV_ABI_FIELD(LnvNativeSurface, window, 16u);
LNV_ABI_FIELD(LnvNativeSurface, window_id, 24u);
LNV_ABI_FIELD(LnvNativeSurface, layer, 32u);

/* core/pak.h & core/path.h */
LNV_ABI_SIZE_ALIGN(LnvPakEntryInfo, 32u, 8u);
LNV_ABI_SIZE_ALIGN(LnvPathData, 32u, 8u);

/* core/text.h */
LNV_ABI_SIZE_ALIGN(LnvStrBuf, 32u, 8u);
LNV_ABI_FIELD(LnvStrBuf, data, 0u);
LNV_ABI_FIELD(LnvStrBuf, len, 8u);
LNV_ABI_FIELD(LnvStrBuf, capacity, 16u);
LNV_ABI_FIELD(LnvStrBuf, allocator, 24u);
LNV_ABI_SIZE_ALIGN(LnvStrIntern, 152u, 8u);
LNV_ABI_FIELD(LnvStrIntern, arena_, 0u);
LNV_ABI_FIELD(LnvStrIntern, seed_, 144u);

/* core/thread.h */
LNV_ABI_SIZE_ALIGN(LnvMutex, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvCondVar, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvSemaphore, 136u, 8u);
LNV_ABI_FIELD(LnvSemaphore, mutex_, 0u);
LNV_ABI_FIELD(LnvSemaphore, cond_, 64u);
LNV_ABI_FIELD(LnvSemaphore, count_, 128u);

/* core/time.h */
LNV_ABI_SIZE_ALIGN(LnvClockMap, 4216u, 8u);
LNV_ABI_FIELD(LnvClockMap, anchor_h_ns, 0u);
LNV_ABI_FIELD(LnvClockMap, rejected_count_, 4208u);

/* RFC-0022 B-03: public *_COUNT sentinels must not be exposed in public headers. */
#if defined(LNV_GPU_FORMAT_COUNT) || defined(LNV_GPU_SHADER_FORMAT_COUNT) || defined(LNV_GPU_PRESENT_MODE_COUNT) || \
    defined(LNV_GPU_VERTEX_FORMAT_COUNT) || defined(LNV_GPU_BLEND_FACTOR_COUNT) || defined(LNV_NATIVE_SURFACE_KIND_COUNT)
#  error "RFC-0022 B-03 violation: *_COUNT sentinel macro leaked into public headers"
#endif

/* gpu.h */
LNV_ABI_SIZE_ALIGN(LnvGpuFormatInfo, 24u, 8u);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuCaps, 328u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_CAPS_SIZE_1_0 == 324u, "LnvGpuCaps 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuCaps, size, 0u);
LNV_ABI_FIELD(LnvGpuCaps, backend, 4u);
LNV_ABI_FIELD(LnvGpuCaps, vendor_id, 8u);
LNV_ABI_FIELD(LnvGpuCaps, device_id, 12u);
LNV_ABI_FIELD(LnvGpuCaps, device_name, 16u);
LNV_ABI_FIELD(LnvGpuCaps, driver_version, 144u);
LNV_ABI_FIELD(LnvGpuCaps, shader_format, 208u);
LNV_ABI_FIELD(LnvGpuCaps, max_texture_2d, 212u);
LNV_ABI_FIELD(LnvGpuCaps, max_texture_array_layers, 216u);
LNV_ABI_FIELD(LnvGpuCaps, max_msaa_samples, 220u);
LNV_ABI_FIELD(LnvGpuCaps, uniform_offset_alignment, 224u);
LNV_ABI_FIELD(LnvGpuCaps, present_modes, 228u);
LNV_ABI_FIELD(LnvGpuCaps, software, 232u);
LNV_ABI_FIELD(LnvGpuCaps, timestamp_queries, 233u);
LNV_ABI_FIELD(LnvGpuCaps, bc_compression, 234u);
LNV_ABI_FIELD(LnvGpuCaps, astc_compression, 235u);
LNV_ABI_FIELD(LnvGpuCaps, hdr_output, 236u);
LNV_ABI_FIELD(LnvGpuCaps, external_texture_nv12, 237u);
LNV_ABI_FIELD(LnvGpuCaps, tearing_supported, 238u);
LNV_ABI_FIELD(LnvGpuCaps, present_wait, 239u);
LNV_ABI_FIELD(LnvGpuCaps, dedicated_video_memory, 240u);
LNV_ABI_FIELD(LnvGpuCaps, shared_system_memory, 248u);
LNV_ABI_FIELD(LnvGpuCaps, features, 256u);
LNV_ABI_FIELD(LnvGpuCaps, max_uniform_block_size, 264u);
LNV_ABI_FIELD(LnvGpuCaps, max_uniform_blocks_per_stage, 268u);
LNV_ABI_FIELD(LnvGpuCaps, max_sampled_textures_per_stage, 272u);
LNV_ABI_FIELD(LnvGpuCaps, max_samplers_per_stage, 276u);
LNV_ABI_FIELD(LnvGpuCaps, max_anisotropy, 280u);
LNV_ABI_FIELD(LnvGpuCaps, storage_offset_alignment, 284u);
LNV_ABI_FIELD(LnvGpuCaps, max_storage_buffers_per_stage, 288u);
LNV_ABI_FIELD(LnvGpuCaps, max_storage_textures_per_stage, 292u);
LNV_ABI_FIELD(LnvGpuCaps, max_compute_workgroup_size, 296u);
LNV_ABI_FIELD(LnvGpuCaps, max_compute_workgroup_invocations, 308u);
LNV_ABI_FIELD(LnvGpuCaps, max_compute_workgroups, 312u);
LNV_ABI_SIZE_ALIGN(LnvGpuFrameInfo, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGpuTransient, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGpuTextureData, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGpuStencilFaceState, 16u, 4u);
LNV_ABI_FIELD(LnvGpuStencilFaceState, compare, 0u);
LNV_ABI_FIELD(LnvGpuStencilFaceState, fail_op, 4u);
LNV_ABI_FIELD(LnvGpuStencilFaceState, depth_fail_op, 8u);
LNV_ABI_FIELD(LnvGpuStencilFaceState, pass_op, 12u);
LNV_ABI_SIZE_ALIGN(LnvGpuDepthStencilState, 60u, 4u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, format, 0u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_test, 4u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_write, 5u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_compare, 8u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, stencil_test, 12u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, stencil_read_mask, 13u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, stencil_write_mask, 14u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, stencil_front, 16u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, stencil_back, 32u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_bias, 48u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_bias_slope_scale, 52u);
LNV_ABI_FIELD(LnvGpuDepthStencilState, depth_bias_clamp, 56u);
LNV_ABI_SIZE_ALIGN(LnvGpuColorAttachment, 56u, 8u);
LNV_ABI_FIELD(LnvGpuColorAttachment, texture, 0u);
LNV_ABI_FIELD(LnvGpuColorAttachment, load, 8u);
LNV_ABI_FIELD(LnvGpuColorAttachment, store, 12u);
LNV_ABI_FIELD(LnvGpuColorAttachment, clear, 16u);
LNV_ABI_FIELD(LnvGpuColorAttachment, mip_level, 32u);
LNV_ABI_FIELD(LnvGpuColorAttachment, array_layer, 36u);
LNV_ABI_FIELD(LnvGpuColorAttachment, resolve_texture, 40u);
LNV_ABI_FIELD(LnvGpuColorAttachment, resolve_mip, 48u);
LNV_ABI_FIELD(LnvGpuColorAttachment, resolve_layer, 52u);
LNV_ABI_SIZE_ALIGN(LnvGpuDepthStencilAttachment, 48u, 8u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, texture, 0u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, mip_level, 8u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, array_layer, 12u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, depth_load, 16u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, depth_store, 20u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, clear_depth, 24u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, stencil_load, 28u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, stencil_store, 32u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, clear_stencil, 36u);
LNV_ABI_FIELD(LnvGpuDepthStencilAttachment, depth_read_only, 40u);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuRenderPassDesc, 32u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 == 32u, "LnvGpuRenderPassDesc 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuRenderPassDesc, size, 0u);
LNV_ABI_FIELD(LnvGpuRenderPassDesc, color, 8u);
LNV_ABI_FIELD(LnvGpuRenderPassDesc, color_count, 16u);
LNV_ABI_FIELD(LnvGpuRenderPassDesc, depth_stencil, 24u);
LNV_ABI_SIZE_HEADER(LnvGpuComputePipelineDesc);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuComputePipelineDesc, 24u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 == 24u, "LnvGpuComputePipelineDesc 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuComputePipelineDesc, size, 0u);
LNV_ABI_FIELD(LnvGpuComputePipelineDesc, compute_shader, 8u);
LNV_ABI_FIELD(LnvGpuComputePipelineDesc, debug_name, 16u);
LNV_ABI_SIZE_ALIGN(LnvGpuBindGroupEntry, 56u, 8u);
LNV_ABI_FIELD(LnvGpuBindGroupEntry, mip_level, 48u);
LNV_ABI_FIELD(LnvGpuBindGroupEntry, array_layer, 52u);
LNV_ABI_SIZE_ALIGN(LnvGpuBindGroupDesc, 16u, 8u);
LNV_ABI_FIELD(LnvGpuBindGroupDesc, entries, 0u);
LNV_ABI_FIELD(LnvGpuBindGroupDesc, entry_count, 8u);
LNV_ABI_SIZE_ALIGN(LnvGpuTimingScope, 32u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGpuFrameTiming, 24u, 8u);

/* gpu_d3d12.h (ADR-0019 §6.1, RFC-0021) */
LNV_ABI_SIZE_HEADER(LnvGpuD3D12Import);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuD3D12Import, 32u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_D3D12_IMPORT_SIZE_1_0 == 32u, "LnvGpuD3D12Import 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuD3D12Import, size, 0u);
LNV_ABI_FIELD(LnvGpuD3D12Import, device, 8u);
LNV_ABI_FIELD(LnvGpuD3D12Import, node_mask, 16u);
LNV_ABI_FIELD(LnvGpuD3D12Import, flags, 20u);
LNV_ABI_FIELD(LnvGpuD3D12Import, timestamp_frequency, 24u);

LNV_ABI_SIZE_HEADER(LnvGpuD3D12TextureImport);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuD3D12TextureImport, 56u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_D3D12_TEXTURE_IMPORT_SIZE_1_0 == 56u, "LnvGpuD3D12TextureImport 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, size, 0u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, resource, 8u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, format, 16u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, width, 20u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, height, 24u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, mip_levels, 28u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, usage, 32u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, initial_state, 36u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, final_state, 40u);
LNV_ABI_FIELD(LnvGpuD3D12TextureImport, debug_name, 48u);

LNV_ABI_SIZE_HEADER(LnvGpuD3D12TexturePlaneImport);
LNV_ABI_MIN_SIZE_ALIGN(LnvGpuD3D12TexturePlaneImport, 40u, 8u);
LNV_STATIC_ASSERT(LNV_GPU_D3D12_TEXTURE_PLANE_IMPORT_SIZE_1_0 == 40u, "LnvGpuD3D12TexturePlaneImport 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, size, 0u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, resource, 8u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, view_format, 16u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, plane_index, 20u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, initial_state, 24u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, final_state, 28u);
LNV_ABI_FIELD(LnvGpuD3D12TexturePlaneImport, debug_name, 32u);

/* image.h */
LNV_ABI_SIZE_ALIGN(LnvImageLimits, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvImage, 40u, 8u);

/* render2d.h */
LNV_ABI_SIZE_ALIGN(LnvPaint, 48u, 8u);
/* An output structure with `size`, which may grow at its end (RFC-0021 4.2, kind 2). */
LNV_ABI_MIN_SIZE_ALIGN(LnvRender2DStats, 64u, 8u);
LNV_STATIC_ASSERT(LNV_RENDER2D_STATS_SIZE_1_0 == 60u, "LnvRender2DStats 1.0 frozen baseline size");
LNV_ABI_FIELD(LnvRender2DStats, size, 0u);
LNV_ABI_FIELD(LnvRender2DStats, batches, 4u);
LNV_ABI_FIELD(LnvRender2DStats, instances, 8u);
LNV_ABI_FIELD(LnvRender2DStats, texture_binds, 12u);
LNV_ABI_FIELD(LnvRender2DStats, layers, 16u);
LNV_ABI_FIELD(LnvRender2DStats, path_triangles, 20u);
LNV_ABI_FIELD(LnvRender2DStats, gradients, 24u);
LNV_ABI_FIELD(LnvRender2DStats, upload_bytes, 32u);
LNV_ABI_FIELD(LnvRender2DStats, atlas_layers_used, 40u);
LNV_ABI_FIELD(LnvRender2DStats, glyph_cache_hits, 48u);
LNV_ABI_FIELD(LnvRender2DStats, glyph_cache_misses, 52u);
LNV_ABI_FIELD(LnvRender2DStats, glyph_paths, 56u);
LNV_ABI_FIELD(LnvRender2DStats, filter_passes, 60u);
LNV_ABI_FIELD(LnvRender2DStats, dropped_commands, 64u);
LNV_ABI_FIELD(LnvRender2DStats, approximated_gradients, 68u);
LNV_ABI_FIELD(LnvRender2DStats, layer_textures, 72u);
LNV_ABI_FIELD(LnvRender2DStats, layer_bytes, 80u);
LNV_ABI_FIELD(LnvRender2DStats, end_ns, 88u);
LNV_ABI_FIELD(LnvRender2DStats, render_passes, 96u);

/* platform.h */
LNV_ABI_SIZE_ALIGN(LnvFileDialogFilter, 16u, 8u);

/* text.h */
LNV_ABI_SIZE_ALIGN(LnvFontSource, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvFontQuery, 40u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTextStyle, 96u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTextStyleRun, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTextLine, 48u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGlyphRun, 72u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTextPosition, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvGlyphBitmap, 40u, 8u);

/* animation.h (stable base types) */
LNV_ABI_SIZE_ALIGN(LnvAnimTrack, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvAnimCallbackInfo, 56u, 8u);

/* audio.h (stable base types) */
LNV_ABI_SIZE_ALIGN(LnvAudioChainInfo, 256u, 8u);
LNV_ABI_SIZE_ALIGN(LnvAudioPosition, 72u, 8u);
LNV_ABI_FIELD(LnvAudioPosition, content_ns, 0u);
LNV_ABI_FIELD(LnvAudioPosition, host_time_ns, 8u);
LNV_ABI_FIELD(LnvAudioPosition, frames_played, 16u);
LNV_ABI_FIELD(LnvAudioPosition, generation, 24u);
LNV_ABI_FIELD(LnvAudioPosition, playback_rate, 28u);
LNV_ABI_FIELD(LnvAudioPosition, device_latency_ns, 32u);
LNV_ABI_FIELD(LnvAudioPosition, dsp_latency_ns, 40u);
LNV_ABI_FIELD(LnvAudioPosition, clock_residual_ns, 48u);
LNV_ABI_FIELD(LnvAudioPosition, underrun_count, 56u);
LNV_ABI_FIELD(LnvAudioPosition, state, 64u);
LNV_ABI_SIZE_ALIGN(LnvAudioEvent, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvAudioMeter, 80u, 8u);

/* ui.h */
LNV_ABI_SIZE_ALIGN(LnvGridTrack, 24u, 8u);
LNV_ABI_FIELD(LnvGridTrack, size, 0u);
LNV_ABI_FIELD(LnvGridTrack, min_size, 8u);
LNV_ABI_FIELD(LnvGridTrack, max_size, 12u);
LNV_ABI_FIELD(LnvGridTrack, shared_group, 16u);
LNV_ABI_SIZE_ALIGN(LnvValue, 56u, 8u);
LNV_ABI_FIELD(LnvValue, type, 0u);
LNV_ABI_FIELD(LnvValue, u, 8u);
LNV_ABI_SIZE_ALIGN(LnvPropertyInfo, 104u, 8u);
LNV_ABI_SIZE_ALIGN(LnvModel, 8u, 8u);
LNV_ABI_FIELD(LnvModel, vtbl, 0u);
LNV_ABI_SIZE_ALIGN(LnvListModel, 8u, 8u);
LNV_ABI_FIELD(LnvListModel, vtbl, 0u);
LNV_ABI_SIZE_ALIGN(LnvUiEvent, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvDragEventArgs, 40u, 8u);
LNV_ABI_SIZE_ALIGN(LnvValueChangedEventArgs, 120u, 8u);
LNV_ABI_SIZE_ALIGN(LnvSemantics, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvSemanticId, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvSemanticEvent, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvThemeToken, 64u, 8u);
LNV_ABI_SIZE_ALIGN(LnvStyleSetter, 112u, 8u);
LNV_ABI_SIZE_ALIGN(LnvStyleRule, 40u, 8u);
LNV_ABI_SIZE_ALIGN(LnvWidgetSelf, 24u, 8u);
LNV_ABI_SIZE_ALIGN(LnvPropertyDesc, 96u, 8u);
LNV_ABI_FIELD(LnvPropertyDesc, name, 0u);
LNV_ABI_FIELD(LnvPropertyDesc, type, 8u);
LNV_ABI_FIELD(LnvPropertyDesc, flags, 12u);
LNV_ABI_FIELD(LnvPropertyDesc, default_value, 16u);
LNV_ABI_FIELD(LnvPropertyDesc, value_names, 72u);
LNV_ABI_FIELD(LnvPropertyDesc, value_name_count, 80u);
LNV_ABI_FIELD(LnvPropertyDesc, min_value, 84u);
LNV_ABI_FIELD(LnvPropertyDesc, max_value, 88u);
LNV_ABI_SIZE_ALIGN(LnvEventDesc, 16u, 8u);
LNV_ABI_FIELD(LnvEventDesc, name, 0u);
LNV_ABI_FIELD(LnvEventDesc, routing, 8u);
LNV_ABI_SIZE_ALIGN(LnvListItemEventArgs, 16u, 8u);
LNV_ABI_SIZE_ALIGN(LnvTabCloseEventArgs, 16u, 8u);

/* layout.h */
LNV_ABI_SIZE_ALIGN(LnvLayoutDiag, 56u, 8u);

/* app.h */
/* Only App makes one, and applications read it through a pointer: it may grow at its end (RFC-0055 made it 96), the rest stays. */
LNV_ABI_SIZE_ALIGN(LnvAppFrame, 96u, 8u);
LNV_ABI_FIELD(LnvAppFrame, window, 0u);
LNV_ABI_FIELD(LnvAppFrame, window_user, 8u);
LNV_ABI_FIELD(LnvAppFrame, device, 16u);
LNV_ABI_FIELD(LnvAppFrame, cmd, 24u);
LNV_ABI_FIELD(LnvAppFrame, target, 32u);
LNV_ABI_FIELD(LnvAppFrame, format, 40u);
LNV_ABI_FIELD(LnvAppFrame, width, 44u);
LNV_ABI_FIELD(LnvAppFrame, height, 48u);
LNV_ABI_FIELD(LnvAppFrame, scale, 52u);
LNV_ABI_FIELD(LnvAppFrame, frame_number, 56u);
LNV_ABI_FIELD(LnvAppFrame, present_time_ns, 64u);
LNV_ABI_FIELD(LnvAppFrame, refresh_interval_ns, 72u);
LNV_ABI_FIELD(LnvAppFrame, live_resize, 80u);
LNV_ABI_FIELD(LnvAppFrame, encoding, 84u);
LNV_ABI_FIELD(LnvAppFrame, white_nits, 88u);
LNV_ABI_FIELD(LnvAppFrame, headroom, 92u);
LNV_ABI_SIZE_ALIGN(LnvAppCallbacks, 24u, 8u);
LNV_ABI_FIELD(LnvAppCallbacks, user, 0u);
LNV_ABI_FIELD(LnvAppCallbacks, event, 8u);
LNV_ABI_FIELD(LnvAppCallbacks, frame, 16u);
LNV_ABI_SIZE_ALIGN(LnvAppCounters, 32u, 8u);
LNV_ABI_SIZE_ALIGN(LnvFrameStats, 80u, 8u);

#endif /* UINTPTR_MAX == UINT64_MAX */

int main(void)
{
#if defined(__cplusplus)
    const char *lang = "C++17";
#else
    const char *lang = "C17";
#endif
#if defined(UINTPTR_MAX) && UINTPTR_MAX == UINT64_MAX
    const char *bits = "64-bit";
#else
    const char *bits = "non-64-bit";
#endif
    printf("abi.layout (%s, %s): all 1.0 ABI static layout assertions passed\n", lang, bits);
    return 0;
}
