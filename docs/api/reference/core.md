# Module `core`

Generated from the headers below; do not edit.

## `lunivect/config.h`

Lunivect - compile-time configuration and portability macros.
SPDX-License-Identifier: MIT

This header has no dependencies other than the user configuration file named by
LNV_CONFIG_FILE (optional). It must stay valid as C17 and as C++17.
@stability stable

```c
#define LNV_INLINE static inline
```

```c
#define LNV_DEFAULT_ALIGN 16u
```

Default alignment of general-purpose allocations (bytes).

```c
#define LNV_CACHE_LINE 64u
```

Assumed cache line size for padding concurrent data structures.

## `lunivect/core.h`

Lunivect Core - umbrella header.
SPDX-License-Identifier: MIT
@stability stable

## `lunivect/core/alloc.h`

Lunivect Core - allocator interface and tracking allocator.
SPDX-License-Identifier: MIT

All heap memory in Lunivect goes through an LnvAllocator so that hosts can inject their
own allocator (docs/architecture/05-context-and-embedding.md). Sizes and alignments are
passed back on free/realloc, which enables sized deallocation and cheap tracking.
@stability stable

#### `LnvAllocator`

```c
typedef struct LnvAllocator {
    uint32_t size; /* = sizeof(LnvAllocator) */
    void *(*alloc)(void *user, size_t size, size_t align);
    void *(*realloc)(void *user, void *ptr, size_t old_size, size_t new_size, size_t align);
    void (*free)(void *user, void *ptr, size_t size, size_t align);
    void *user;
} LnvAllocator;
```

Allocator interface (RFC-0021 §3.2 / §4.2 class ③, frozen in 1.x).
Set `size = sizeof(LnvAllocator)` (or use lnv_allocator_init()). No trailing fields will be added
in 1.x so value-embedded wrappers such as `LnvTrackingAllocator` remain ABI-stable.
`align` is a power of two. `alloc` returns NULL on failure.
`realloc` returns NULL on failure and leaves the old block untouched.
`free` accepts NULL. Implementations used by more than one thread must be thread-safe.

#### `lnv_allocator_init`

```c
LNV_INLINE LnvAllocator lnv_allocator_init(void)
;
```

#### `lnv_default_allocator`

```c
LNV_API const LnvAllocator *lnv_default_allocator(void);
```

System allocator (malloc / aligned allocation). Thread-safe. Never NULL. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed allocator pointer.

#### `lnv_alloc`

```c
LNV_INLINE void *lnv_alloc(const LnvAllocator *a, size_t size, size_t align)
;
```

#### `lnv_realloc`

```c
LNV_INLINE void *lnv_realloc(const LnvAllocator *a, void *ptr, size_t old_size, size_t new_size, size_t align)
;
```

#### `lnv_free`

```c
LNV_INLINE void lnv_free(const LnvAllocator *a, void *ptr, size_t size, size_t align)
;
```

Release a block allocated from `a`. Accepts NULL `ptr`.
Contract (RFC-0021 §3.3 / OQ-4): if `a` has an invalid `size` (`< LNV_ALLOCATOR_SIZE_1_0`),
Debug builds assert via LNV_ASSERT, while Release builds safely skip the call without
out-of-bounds reads — which silently leaks `ptr`. Callers must initialize `a->size = sizeof(LnvAllocator)`.

#### `lnv_alloc_array`

```c
LNV_INLINE void *lnv_alloc_array(const LnvAllocator *a, size_t count, size_t elem_size, size_t align)
;
```

Allocate count*elem_size bytes with overflow check.

#### `LnvAllocStats`

```c
typedef struct LnvAllocStats {
    uint64_t live_bytes;
    uint64_t live_count;
    uint64_t peak_bytes;
    uint64_t total_count;   /* successful allocations, including reallocs */
    uint64_t failed_count;  /* failures, including injected ones */
} LnvAllocStats;
```

#### `LnvTrackingHeader_`

```c
typedef struct LnvTrackingHeader_ LnvTrackingHeader_;
```

#### `LnvTrackingAllocator`

```c
typedef struct LnvTrackingAllocator {
    LnvAllocator iface;
    const LnvAllocator *parent;
    void *lock_;                  /* internal LnvMutex, allocated from parent */
    LnvTrackingHeader_ *head_;
    LnvAllocStats stats_;
    uint64_t next_seq_;
    int64_t fail_after_;          /* < 0: disabled; otherwise successful allocations left before failing */
} LnvTrackingAllocator;
```

Wraps a parent allocator, counts allocations, records every live block (for leak
reports) and can inject failures to test out-of-memory paths. Thread-safe.
Use `&tracking.iface` wherever an LnvAllocator is expected.

#### `lnv_tracking_allocator_init`

```c
LNV_API LnvResult lnv_tracking_allocator_init(LnvTrackingAllocator *t, const LnvAllocator *parent);
```

@param parent NULL = default allocator. @thread any-thread (exclusive during init) @ownership Initializes caller-owned `t`; `parent` (if non-NULL) must outlive `t`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_tracking_allocator_destroy`

```c
LNV_API void lnv_tracking_allocator_destroy(LnvTrackingAllocator *t);
```

Releases internal state. Live blocks are NOT freed (they belong to the leaking code). @thread any-thread (exclusive) @ownership Releases internal state owned by `t`. @return None.

#### `lnv_tracking_allocator_stats`

```c
LNV_API void lnv_tracking_allocator_stats(LnvTrackingAllocator *t, LnvAllocStats *out_stats);
```

Copy current allocation statistics into `*out_stats`. @thread any-thread @ownership Borrows `t`; writes caller-owned `*out_stats`. @return None.

#### `lnv_tracking_allocator_fail_after`

```c
LNV_API void lnv_tracking_allocator_fail_after(LnvTrackingAllocator *t, int64_t count);
```

After `count` more successful allocations every allocation fails; count < 0 disables. @thread any-thread @ownership Borrows `t`. @return None.

#### `LnvLeakFn`

```c
typedef void (*LnvLeakFn)(void *user, const void *ptr, size_t size, uint64_t sequence);
```

Called on the thread that calls lnv_tracking_allocator_report, without the allocator's lock held:
 it may use the allocator. `ptr` identifies the block; another thread may free it meanwhile.

#### `lnv_tracking_allocator_report`

```c
LNV_API uint64_t lnv_tracking_allocator_report(LnvTrackingAllocator *t, LnvLeakFn fn, void *user);
```

Calls `fn` for every block live when the report starts and still live when reached (newest first;
 blocks allocated during the report are skipped). @thread any-thread @ownership Borrows `t` and `user`. @return number of blocks reported.

## `lunivect/core/android.h`

Lunivect Core - where Java is, on Android (RFC-0025 §8.5.2).
SPDX-License-Identifier: MIT

#### `lnv_android_set_java`

```c
LNV_API LnvResult lnv_android_set_java(void *java_vm, void *context);
```

Tell Lunivect where Java is. A program that starts with lnv_android_main does not need this: its platform does it.

One that uses only Lunivect::Audio, for example from a native library of its own Activity, calls it once before it opens an output. Then the
sound asks the system for the audio focus and stops for a call and when the headphones are pulled out. Without it the sound plays all the
same, over whatever else is playing. The class org.lunivect.audio.LnvAudioFocus has to be in the program; the AAR brings it along.

`java_vm` is the `JavaVM *`, `context` a `jobject` that is any `android.content.Context`, of which the application's is kept. Calling it again
changes nothing.
@thread any-thread
@ownership Borrows both during the call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO if Java does not answer, or LNV_ERR_UNSUPPORTED on other systems.
@stability experimental

## `lunivect/core/atomic.h`

Lunivect Core - atomic operations.
SPDX-License-Identifier: MIT

Why not <stdatomic.h>: it is not usable from C++17, and MSVC's C11 atomics support is
recent. These wrappers use __atomic builtins (GCC/Clang, including clang-cl) and the
Interlocked intrinsics on MSVC (same approach as the MSVC STL). Objects must be
naturally aligned, which the struct definitions guarantee.
@stability stable

#### `LnvMemoryOrder`

```c
typedef uint32_t LnvMemoryOrder;
```

```c
#define LNV_ORDER_RELAXED 0u
#define LNV_ORDER_ACQUIRE 2u
#define LNV_ORDER_RELEASE 3u
#define LNV_ORDER_ACQ_REL 4u
#define LNV_ORDER_SEQ_CST 5u
```

Values match the GCC __ATOMIC_* constants.

#### `LnvAtomicU32`

```c
typedef struct LnvAtomicU32 { volatile uint32_t v; } LnvAtomicU32;
```

#### `LnvAtomicU64`

```c
typedef struct LnvAtomicU64 { volatile uint64_t v; } LnvAtomicU64;
```

#### `LnvAtomicPtr`

```c
typedef struct LnvAtomicPtr { void *volatile v; } LnvAtomicPtr;
```

#### `lnv_atomic_failure_order_`

```c
LNV_INLINE int lnv_atomic_failure_order_(LnvMemoryOrder o)
;
```

#### `suffix`

```c
    LNV_INLINE T lnv_atomic_load_##suffix(const Atomic *a, LnvMemoryOrder o)                             \
;
```

#### `suffix`

```c
    LNV_INLINE void lnv_atomic_store_##suffix(Atomic *a, T value, LnvMemoryOrder o)                      \
;
```

#### `suffix`

```c
    LNV_INLINE T lnv_atomic_exchange_##suffix(Atomic *a, T value, LnvMemoryOrder o)                      \
;
```

#### `suffix`

```c
    LNV_INLINE bool lnv_atomic_cas_##suffix(Atomic *a, T *expected, T desired, LnvMemoryOrder o)         \
;
```

#### `lnv_atomic_fetch_add_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_add_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_fetch_sub_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_sub_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_fetch_or_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_or_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_fetch_and_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_and_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_fetch_add_u64`

```c
LNV_INLINE uint64_t lnv_atomic_fetch_add_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_fetch_sub_u64`

```c
LNV_INLINE uint64_t lnv_atomic_fetch_sub_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o);
```

#### `lnv_atomic_thread_fence`

```c
LNV_INLINE void lnv_atomic_thread_fence(LnvMemoryOrder o)
;
```

#### `lnv_cpu_relax`

```c
LNV_INLINE void lnv_cpu_relax(void)
;
```

#### `lnv_atomic_load_u32`

```c
LNV_INLINE uint32_t lnv_atomic_load_u32(const LnvAtomicU32 *a, LnvMemoryOrder o)
;
```

#### `lnv_atomic_store_u32`

```c
LNV_INLINE void lnv_atomic_store_u32(LnvAtomicU32 *a, uint32_t value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_exchange_u32`

```c
LNV_INLINE uint32_t lnv_atomic_exchange_u32(LnvAtomicU32 *a, uint32_t value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_cas_u32`

```c
LNV_INLINE bool lnv_atomic_cas_u32(LnvAtomicU32 *a, uint32_t *expected, uint32_t desired, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_add_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_add_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_sub_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_sub_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_or_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_or_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_and_u32`

```c
LNV_INLINE uint32_t lnv_atomic_fetch_and_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_load_u64`

```c
LNV_INLINE uint64_t lnv_atomic_load_u64(const LnvAtomicU64 *a, LnvMemoryOrder o)
;
```

#### `lnv_atomic_store_u64`

```c
LNV_INLINE void lnv_atomic_store_u64(LnvAtomicU64 *a, uint64_t value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_exchange_u64`

```c
LNV_INLINE uint64_t lnv_atomic_exchange_u64(LnvAtomicU64 *a, uint64_t value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_cas_u64`

```c
LNV_INLINE bool lnv_atomic_cas_u64(LnvAtomicU64 *a, uint64_t *expected, uint64_t desired, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_add_u64`

```c
LNV_INLINE uint64_t lnv_atomic_fetch_add_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_fetch_sub_u64`

```c
LNV_INLINE uint64_t lnv_atomic_fetch_sub_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o)
;
```

#### `lnv_atomic_load_ptr`

```c
LNV_INLINE void *lnv_atomic_load_ptr(const LnvAtomicPtr *a, LnvMemoryOrder o)
;
```

#### `lnv_atomic_store_ptr`

```c
LNV_INLINE void lnv_atomic_store_ptr(LnvAtomicPtr *a, void *value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_exchange_ptr`

```c
LNV_INLINE void *lnv_atomic_exchange_ptr(LnvAtomicPtr *a, void *value, LnvMemoryOrder o)
;
```

#### `lnv_atomic_cas_ptr`

```c
LNV_INLINE bool lnv_atomic_cas_ptr(LnvAtomicPtr *a, void **expected, void *desired, LnvMemoryOrder o)
;
```

#### `lnv_atomic_thread_fence`

```c
LNV_INLINE void lnv_atomic_thread_fence(LnvMemoryOrder o)
;
```

#### `lnv_cpu_relax`

```c
LNV_INLINE void lnv_cpu_relax(void)
;
```

## `lunivect/core/base.h`

Lunivect Core - basic types, result codes, assertions, version.
SPDX-License-Identifier: MIT
@stability stable

```c
#define LNV_VERSION_MAJOR 0
#define LNV_VERSION_MINOR 1
#define LNV_VERSION_PATCH 0
```

---- Version ------------------------------------------------------------

```c
#define LNV_VERSION LNV_MAKE_VERSION(LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH)
```

#### `lnv_version`

```c
LNV_API uint32_t lnv_version(void);
```

Runtime library version, encoded like LNV_MAKE_VERSION. Compare with LNV_VERSION to
detect a mismatch between headers and a dynamically linked library.
@thread any-thread
@ownership None.
@return Packed version integer.

#### `lnv_build_info`

```c
LNV_API const char *lnv_build_info(void);
```

Human-readable build description: version, compiler, architecture, build type.
@return Static string; never NULL.
@ownership Static storage duration (borrowed).
@thread any-thread

#### `LnvResult`

```c
typedef int32_t LnvResult;
```

0 = success, negative = error. Positive values are reserved.

#### `lnv_result_name`

```c
LNV_API const char *lnv_result_name(LnvResult result);
```

Symbolic name ("LNV_ERR_STALE_HANDLE"); "LNV_ERR_UNKNOWN" for unknown values. @thread any-thread @ownership None. @return Static NUL-terminated string.

#### `lnv_result_description`

```c
LNV_API const char *lnv_result_description(LnvResult result);
```

Short English description. @thread any-thread @ownership None. @return Static NUL-terminated string.

#### `LnvStr`

```c
typedef struct LnvStr {
    const char *ptr;
    size_t len;
} LnvStr;
```

UTF-8 string view. Not necessarily NUL-terminated.

#### `lnv_str_make`

```c
LNV_INLINE LnvStr lnv_str_make(const char *ptr, size_t len)
;
```

#### `LnvPanicHandler`

```c
typedef void (*LnvPanicHandler)(const char *file, int line, const char *message, void *user);
```

Panic callback signature. Invoked synchronously on whichever thread calls `lnv_panic` or trips
a failed `LNV_ASSERT` (any-thread; implementations must be thread-safe and avoid re-entering
Lunivect APIs).

#### `lnv_set_panic_handler`

```c
LNV_API void lnv_set_panic_handler(LnvPanicHandler handler, void *user);
```

Install a process-wide panic hook (e.g. to write a crash dump). This is the only
process-wide mutable setting in Core; set it once during start-up.
@thread any-thread
@ownership Borrows `user` until replaced or cleared.
@return None.

#### `lnv_panic`

```c
LNV_NORETURN LNV_API void lnv_panic(const char *file, int line, const char *message);
```

Report an unrecoverable internal error, call the panic hook, then abort(). @thread any-thread @ownership Borrows `file` and `message`. @return Does not return.

#### `lnv_verify_arg_failed_`

```c
LNV_API LnvResult lnv_verify_arg_failed_(const char *file, int line, const char *expression);
```

Internal: reports a failed LNV_VERIFY_ARG and returns LNV_ERR_INVALID_ARGUMENT. @thread any-thread @ownership Borrows `file` and `expression`. @return LNV_ERR_INVALID_ARGUMENT.

## `lunivect/core/color_ops.h`

Lunivect Core - perceptual color spaces and tonal palette ops (RFC-0029 Rev 2 §2.2).
SPDX-License-Identifier: MIT

Implements Oklab/OKLCH (Bjorn Ottosson revised sRGB matrices), perceptual mixing,
WCAG 2.x relative-luminance contrast, and an independent CAM16/CIE L* 13-tone palette.
@stability experimental

#### `LnvOklab`

```c
typedef struct LnvOklab {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float a;      /* green (-) to magenta (+) */
    float b;      /* blue (-) to yellow (+) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklab;
```

Perceptually uniform Oklab color (linear alpha). @stability experimental

#### `LnvOklch`

```c
typedef struct LnvOklch {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float C;      /* chroma >= 0 */
    float h_deg;  /* hue angle in [0, 360) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklch;
```

Polar form of Oklab (hue in degrees [0, 360)). @stability experimental

#### `LnvGradientSpace`

```c
typedef uint32_t LnvGradientSpace;
```

Gradient interpolation color space (used on LnvPaint / Render2D gradient extensions).

```c
#define LNV_GRADIENT_SPACE_SRGB   0u /* default: preserves existing Render2D behavior */
#define LNV_GRADIENT_SPACE_LINEAR 1u /* linear-light sRGB */
#define LNV_GRADIENT_SPACE_OKLAB  2u /* perceptually uniform Cartesian */
#define LNV_GRADIENT_SPACE_OKLCH  3u /* perceptually uniform polar (shorter-hue arc) */
```

#### `LnvTonalPalette`

```c
typedef struct LnvTonalPalette {
    uint32_t size;       /* = sizeof(LnvTonalPalette) */
    LnvColor8 tones[13];
} LnvTonalPalette;
```

Material 3-style 13-tone palette: 0,10,20,30,40,50,60,70,80,90,95,99,100. @stability experimental

#### `lnv_tonal_palette_default`

```c
LNV_INLINE LnvTonalPalette lnv_tonal_palette_default(void)
;
```

Return default-initialized LnvTonalPalette (`size` set, tones zeroed).
@thread any-thread
@ownership Pure value.
@return Default struct.
@stability experimental

#### `lnv_color_to_oklab`

```c
LNV_API LnvOklab lnv_color_to_oklab(LnvColor8 c);
```

Convert sRGB8 (alpha linear) to Oklab.
@thread any-thread
@ownership Pure value.
@return Oklab value (finite).
@stability experimental

#### `lnv_linear_to_oklab`

```c
LNV_API LnvOklab lnv_linear_to_oklab(LnvColor c);
```

Convert linear RGBA float (may exceed [0,1] for HDR) to Oklab; non-finite channels treated as 0.
@thread any-thread
@ownership Pure value.
@return Oklab value (finite).
@stability experimental

#### `lnv_oklab_to_color`

```c
LNV_API LnvColor8 lnv_oklab_to_color(LnvOklab lab);
```

Convert Oklab to clamped sRGB8 (gamut-clipped).
@thread any-thread
@ownership Pure value.
@return Clamped LnvColor8.
@stability experimental

#### `lnv_oklab_to_linear`

```c
LNV_API LnvColor lnv_oklab_to_linear(LnvOklab lab);
```

Convert Oklab to linear RGBA float (unclamped RGB for HDR/gamut checks; alpha clamped [0,1]).
@thread any-thread
@ownership Pure value.
@return Linear RGBA.
@stability experimental

#### `lnv_color_to_oklch`

```c
LNV_API LnvOklch lnv_color_to_oklch(LnvColor8 c);
```

Convert sRGB8 to OKLCH (achromatic hues canonicalized to 0.0f).
@thread any-thread
@ownership Pure value.
@return OKLCH value (finite).
@stability experimental

#### `lnv_oklch_to_color`

```c
LNV_API LnvColor8 lnv_oklch_to_color(LnvOklch lch);
```

Convert OKLCH to clamped sRGB8.
@thread any-thread
@ownership Pure value.
@return Clamped LnvColor8.
@stability experimental

#### `lnv_oklch_to_linear`

```c
LNV_API LnvColor lnv_oklch_to_linear(LnvOklch lch);
```

Convert OKLCH to linear RGBA float without clamping: colours that sRGB does not have get components outside of 0..1
(RFC-0055). The alpha is clamped to 0..1, a negative chroma counts as 0.
@thread any-thread
@ownership Pure value.
@return Linear RGBA.
@stability experimental

#### `lnv_color_p3`

```c
LNV_API LnvColor lnv_color_p3(float r, float g, float b, float a);
```

A colour of the Display P3 space as linear RGBA float (RFC-0055). `r`, `g`, `b` are what design tools and CSS
`color(display-p3 r g b)` show: 0..1 with the curve of sRGB. Colours that sRGB does not have get components outside of
0..1. The alpha is clamped to 0..1; what is not finite counts as 0.
@thread any-thread
@ownership Pure value.
@return Linear RGBA.
@stability experimental

#### `lnv_color_light`

```c
LNV_INLINE LnvColor lnv_color_light(LnvColor c, float times)
;
```

`c` with `times` as much light (RFC-0055): 1 = as it is, 2 = twice the light, one photographic stop. More light than white
shows on HDR windows, elsewhere as the nearest colour. The alpha stays.
@param times Less than 0 and NaN count as 0.
@thread any-thread
@ownership Pure value.
@return Linear RGBA.
@stability experimental

#### `lnv_color_fit_srgb8`

```c
LNV_API LnvColor8 lnv_color_fit_srgb8(LnvColor c);
```

The nearest colour that sRGB has (RFC-0055). What fits is only rounded, as lnv_color_to_srgb8 does. A more saturated colour
keeps its lightness and hue in OKLCH and loses chroma, the way CSS Color 4 maps gamuts; a brighter one is scaled down to
white first. Takes about a microsecond, so keep the result instead of calling this for every pixel.
@thread any-thread
@ownership Pure value.
@return sRGB colour; components that are not finite count as 0.
@stability experimental

#### `lnv_color_mix_oklab`

```c
LNV_API LnvColor8 lnv_color_mix_oklab(LnvColor8 a, LnvColor8 b, float t);
```

Perceptual mix in Oklab (premultiplied by alpha); t clamped to [0, 1], NaN -> 0.
@thread any-thread
@ownership Pure value.
@return Mixed sRGB8.
@stability experimental

#### `lnv_color_mix_oklch`

```c
LNV_API LnvColor8 lnv_color_mix_oklch(LnvColor8 a, LnvColor8 b, float t, bool shorter_hue);
```

Perceptual mix in OKLCH; t clamped to [0, 1], NaN -> 0; shorter_hue picks <= 180 deg arc.
When `shorter_hue` is false and both hues are identical, no full-circle wrap occurs (stays at that hue).
@thread any-thread
@ownership Pure value.
@return Mixed sRGB8.
@stability experimental

#### `lnv_color_adjust_lightness`

```c
LNV_API LnvColor8 lnv_color_adjust_lightness(LnvColor8 c, float delta_l);
```

Adjust OKLCH lightness by delta_l (NaN -> 0); returns clamped sRGB8.
@thread any-thread
@ownership Pure value.
@return Adjusted sRGB8.
@stability experimental

#### `lnv_color_contrast_ratio`

```c
LNV_API float lnv_color_contrast_ratio(LnvColor8 fg, LnvColor8 bg);
```

WCAG 2.x relative luminance contrast ratio in [1.0f, 21.0f]
(ignores alpha; treats inputs as opaque sRGB).
@thread any-thread
@ownership Pure value.
@return Ratio in [1, 21].
@stability experimental

#### `lnv_color_hct_palette_from_seed`

```c
LNV_API LnvResult lnv_color_hct_palette_from_seed(LnvColor8 seed, LnvTonalPalette *out_palette);
```

Generate a 13-tone HCT-style tonal palette from `seed` (independent C17 implementation from
published CAM16 / L* equations; does not copy Material Color Utilities code).
@thread any-thread
@ownership Writes caller-owned `*out_palette` (guarded by `out_palette->size >= sizeof(LnvTonalPalette)`).
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT (NULL or size too small).
@stability experimental

## `lunivect/core/containers.h`

Lunivect Core - containers: dynamic array, u64 hash map, lock-free queues.
SPDX-License-Identifier: MIT

LnvVec and LnvHashMapU64 are not synchronized. LnvSpscRing and LnvMpmcQueue are
lock-free for their documented producer/consumer counts and are [realtime-safe] after
initialization (no allocation, no locks).
@stability stable

#### `LnvVec`

```c
typedef struct LnvVec {
    void *data;
    size_t count;
    size_t capacity;
    size_t elem_size;
    size_t elem_align;
    const LnvAllocator *allocator;
} LnvVec;
```

---- Dynamic array (type-erased) ------------------------------------------------

#### `lnv_vec_init`

```c
LNV_API void lnv_vec_init(LnvVec *v, const LnvAllocator *allocator, size_t elem_size, size_t elem_align);
```

Initialize an empty dynamic array.
@param allocator NULL = default allocator. elem_align must be a power of two.
@thread owner-thread (unsynchronized)
@ownership Initializes caller-owned `v`; `allocator` (if non-NULL) must outlive `v`.
@return None.

#### `lnv_vec_destroy`

```c
LNV_API void lnv_vec_destroy(LnvVec *v);
```

Release the backing buffer of `v` and reset it to empty.
@thread owner-thread (unsynchronized)
@ownership Releases storage owned by `v`.
@return None.

#### `lnv_vec_reserve`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_reserve(LnvVec *v, size_t min_capacity);
```

Ensure `v` can hold at least `min_capacity` elements without reallocating.
@thread owner-thread (unsynchronized)
@ownership Borrows `v`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_resize`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_resize(LnvVec *v, size_t count);
```

Grow (new elements zeroed) or shrink `v` to `count`.
@thread owner-thread (unsynchronized)
@ownership Borrows `v`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_push`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_push(LnvVec *v, const void *elem);
```

Append a copy of `elem` to `v`. `elem` may be an element of `v`.
@thread owner-thread (unsynchronized)
@ownership Copies bytes from `elem` into `v`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_push_n`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_push_n(LnvVec *v, const void *elems, size_t n);
```

Append `n` contiguous elements from `elems` to `v`. They may be elements of `v`.
@thread owner-thread (unsynchronized)
@ownership Copies bytes from `elems` into `v`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_emplace`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_emplace(LnvVec *v, void **out_elem);
```

Append a zeroed element and return a pointer to it via `out_elem`.
@thread owner-thread (unsynchronized)
@ownership Returned `*out_elem` is borrowed from `v` and invalidated by reallocation or destroy.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_insert`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_insert(LnvVec *v, size_t index, const void *elem);
```

Insert a copy of `elem` at `index`, shifting subsequent elements right. `elem` may be an element of `v`.
@thread owner-thread (unsynchronized)
@ownership Copies bytes from `elem` into `v`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_vec_remove`

```c
LNV_API void lnv_vec_remove(LnvVec *v, size_t index);
```

Order-preserving removal at `index`.
@thread owner-thread (unsynchronized)
@ownership Borrows `v`.
@return None.

#### `lnv_vec_swap_remove`

```c
LNV_API void lnv_vec_swap_remove(LnvVec *v, size_t index);
```

O(1) removal; moves the last element into `index`.
@thread owner-thread (unsynchronized)
@ownership Borrows `v`.
@return None.

#### `lnv_vec_pop`

```c
LNV_API bool lnv_vec_pop(LnvVec *v, void *out_elem);
```

Pop the last element into `out_elem` (may be NULL).
@thread owner-thread (unsynchronized)
@ownership Copies removed element into caller-owned `out_elem` if non-NULL.
@return false if empty, true otherwise.

#### `lnv_vec_clear`

```c
LNV_API void lnv_vec_clear(LnvVec *v);
```

Remove all elements while retaining allocated capacity.
@thread owner-thread (unsynchronized)
@ownership Borrows `v`.
@return None.

#### `lnv_vec_at`

```c
LNV_INLINE void *lnv_vec_at(const LnvVec *v, size_t index)
;
```

#### `lnv_vec_at_sized_`

```c
LNV_INLINE void *lnv_vec_at_sized_(const LnvVec *v, size_t index, size_t elem_size)
;
```

For LNV_VEC_AT: debug builds check that the element type is as large as the one the array was made for.

#### `LnvHashMapU64`

```c
typedef struct LnvHashMapU64 {
    uint64_t *keys_;
    uint64_t *values_;
    uint32_t *dist_;     /* 0 = empty, otherwise probe distance + 1 (32-bit: can never overflow) */
    size_t capacity_;    /* power of two or 0 */
    size_t count_;
    const LnvAllocator *allocator;
} LnvHashMapU64;
```

---- Hash map: uint64 -> uint64 (Robin Hood, backward-shift deletion) -----------

#### `lnv_hashmap_u64_init`

```c
LNV_API void lnv_hashmap_u64_init(LnvHashMapU64 *m, const LnvAllocator *allocator);
```

Initialize an empty uint64 -> uint64 hash map.
@thread owner-thread (unsynchronized)
@ownership Initializes caller-owned `m`; `allocator` (if non-NULL) must outlive `m`.
@return None.

#### `lnv_hashmap_u64_destroy`

```c
LNV_API void lnv_hashmap_u64_destroy(LnvHashMapU64 *m);
```

Release all memory owned by `m`.
@thread owner-thread (unsynchronized)
@ownership Releases storage owned by `m`.
@return None.

#### `lnv_hashmap_u64_clear`

```c
LNV_API void lnv_hashmap_u64_clear(LnvHashMapU64 *m);
```

Remove all entries while retaining capacity.
@thread owner-thread (unsynchronized)
@ownership Borrows `m`.
@return None.

#### `lnv_hashmap_u64_reserve`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_hashmap_u64_reserve(LnvHashMapU64 *m, size_t count);
```

Reserve bucket capacity for at least `count` entries.
@thread owner-thread (unsynchronized)
@ownership Borrows `m`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_hashmap_u64_set`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_hashmap_u64_set(LnvHashMapU64 *m, uint64_t key, uint64_t value);
```

Insert or overwrite `key` with `value`. On LNV_ERR_OUT_OF_MEMORY the map is unchanged.
@thread owner-thread (unsynchronized)
@ownership Borrows `m`.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_hashmap_u64_get`

```c
LNV_API bool lnv_hashmap_u64_get(const LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
```

Look up `key` in `m`.
@thread owner-thread (unsynchronized; concurrent reads safe if unmodified)
@ownership Borrows `m`; writes `*out_value` if non-NULL and found.
@return true if found, false otherwise.

#### `lnv_hashmap_u64_remove`

```c
LNV_API bool lnv_hashmap_u64_remove(LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
```

Remove `key` from `m`.
@thread owner-thread (unsynchronized)
@ownership Borrows `m`; writes removed value to `*out_value` if non-NULL and found.
@return true if removed, false if not found.

#### `lnv_hashmap_u64_count`

```c
LNV_API size_t lnv_hashmap_u64_count(const LnvHashMapU64 *m);
```

Return the number of live entries in `m`.
@thread owner-thread (unsynchronized; concurrent reads safe if unmodified)
@ownership Borrows `m`.
@return Entry count.

#### `lnv_hashmap_u64_next`

```c
LNV_API bool lnv_hashmap_u64_next(const LnvHashMapU64 *m, size_t *cursor, uint64_t *out_key, uint64_t *out_value);
```

Iterate entries; start with `*cursor = 0`. Do not modify the map while iterating.
@thread owner-thread (unsynchronized)
@ownership Borrows `m`; updates `*cursor`, `*out_key`, and `*out_value`.
@return true if an entry was yielded, false when done.

#### `LnvSpscRing`

```c
typedef struct LnvSpscRing {
    LnvAtomicU64 head_;                           /* consumer position */
    unsigned char pad0_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64 tail_;                           /* producer position */
    unsigned char pad1_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    unsigned char *buffer_;
    size_t elem_size_;
    size_t mask_;
    const LnvAllocator *allocator;
} LnvSpscRing;
```

---- Single-producer single-consumer ring (fixed element size) -----------------

#### `lnv_spsc_ring_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_spsc_ring_init(LnvSpscRing *r, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
```

Initialize a single-producer single-consumer lock-free ring buffer.
@param capacity Rounded up to a power of two.
@thread owner-thread (exclusive during init)
@ownership Initializes caller-owned `r`; `allocator` (if non-NULL) must outlive `r`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_spsc_ring_destroy`

```c
LNV_API void lnv_spsc_ring_destroy(LnvSpscRing *r);
```

Release the ring buffer storage.
@thread owner-thread (exclusive; no producer/consumer in flight)
@ownership Releases storage owned by `r`.
@return None.

#### `lnv_spsc_ring_push`

```c
LNV_API bool lnv_spsc_ring_push(LnvSpscRing *r, const void *elem);
```

Push one element. [realtime-safe]
@thread single producer thread
@ownership Copies bytes from `elem` into `r`.
@return true on success, false if full.

#### `lnv_spsc_ring_pop`

```c
LNV_API bool lnv_spsc_ring_pop(LnvSpscRing *r, void *out_elem);
```

Pop one element. [realtime-safe]
@thread single consumer thread
@ownership Copies bytes from `r` into caller-owned `out_elem`.
@return true on success, false if empty.

#### `lnv_spsc_ring_count`

```c
LNV_API size_t lnv_spsc_ring_count(LnvSpscRing *r);
```

Approximate number of queued elements, 0 to capacity; exact only on the producer or consumer
thread while the other side is idle. [realtime-safe]
@thread any-thread
@ownership Borrows `r`.
@return Approximate queued element count.

#### `lnv_spsc_ring_capacity`

```c
LNV_API size_t lnv_spsc_ring_capacity(const LnvSpscRing *r);
```

Return the fixed slot capacity of `r`.
@thread any-thread (immutable after init)
@ownership Borrows `r`.
@return Element capacity.

#### `LnvMpmcQueue`

```c
typedef struct LnvMpmcQueue {
    LnvAtomicU64 enqueue_pos_;
    unsigned char pad0_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64 dequeue_pos_;
    unsigned char pad1_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    unsigned char *cells_;
    size_t cell_stride_;
    size_t elem_size_;
    size_t mask_;
    const LnvAllocator *allocator;
} LnvMpmcQueue;
```

---- Bounded multi-producer multi-consumer queue (D. Vyukov's algorithm) -------

#### `lnv_mpmc_queue_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_mpmc_queue_init(LnvMpmcQueue *q, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
```

Initialize a bounded multi-producer multi-consumer lock-free queue.
@param capacity Rounded up to a power of two, minimum 2.
@thread owner-thread (exclusive during init)
@ownership Initializes caller-owned `q`; `allocator` (if non-NULL) must outlive `q`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_mpmc_queue_destroy`

```c
LNV_API void lnv_mpmc_queue_destroy(LnvMpmcQueue *q);
```

Release queue storage.
@thread owner-thread (exclusive; no producers/consumers in flight)
@ownership Releases storage owned by `q`.
@return None.

#### `lnv_mpmc_queue_push`

```c
LNV_API bool lnv_mpmc_queue_push(LnvMpmcQueue *q, const void *elem);
```

Enqueue one element. [realtime-safe]
@thread any-thread
@ownership Copies bytes from `elem` into `q`.
@return true on success, false if full.

#### `lnv_mpmc_queue_pop`

```c
LNV_API bool lnv_mpmc_queue_pop(LnvMpmcQueue *q, void *out_elem);
```

Dequeue one element. [realtime-safe]
@thread any-thread
@ownership Copies bytes from `q` into caller-owned `out_elem`.
@return true on success, false if empty.

## `lunivect/core/context.h`

Lunivect Core - LnvContext, the root object of every Lunivect instance.
SPDX-License-Identifier: MIT

No mutable global state: everything hangs off a context (ADR-0007). Several contexts may
coexist in one process. A context belongs to the thread that created it (owner thread);
functions marked [any-thread] are the exception.
@stability stable

#### `LnvContext`

```c
typedef struct LnvContext LnvContext;
```

```c
#define LNV_CONTEXT_TRACK_ALLOCATIONS 0x1u  /* wrap the allocator; report leaks on destroy */
#define LNV_CONTEXT_CHECK_THREAD 0x2u       /* owner-thread checks in API entry points (default in debug) */
#define LNV_CONTEXT_PANIC_ON_LEAK 0x4u      /* panic in lnv_context_destroy if anything leaked */
#define LNV_CONTEXT_JOB_THREADS 0x8u        /* start a worker pool when `jobs` is NULL (set explicitly; App does not enable this) */
```

Context flags

#### `LnvContextDesc`

```c
typedef struct LnvContextDesc {
    uint32_t size;                    /* = sizeof(LnvContextDesc) */
    const LnvAllocator *allocator;    /* NULL = default allocator; borrowed, must outlive the context */
    const LnvLogSink *log;            /* NULL = default sink; borrowed */
    const LnvFileSystem *fs;          /* NULL = native file system; borrowed */
    uint32_t flags;
    /* Host task system; borrowed, must outlive the context. NULL = a worker pool owned by the
     * context if LNV_CONTEXT_JOB_THREADS is set, otherwise the inline executor (no threads). */
    const LnvJobExecutor *jobs;
    uint32_t job_threads;             /* worker count for the owned pool; 0 = default */
} LnvContextDesc;
```

Descriptor. Fields may be added at the end; the library reads only the fields covered by
`size`, so programs compiled against an older header keep working (API conventions §2.1).

#### `lnv_context_desc_default`

```c
LNV_INLINE LnvContextDesc lnv_context_desc_default(void)
;
```

Initialize a descriptor with defaults.

#### `lnv_context_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_context_create(const LnvContextDesc *desc, LnvContext **out_ctx);
```

Create a context.
@param desc NULL = defaults.
@param out_ctx Receives the context; NULL on failure.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (worker
        threads requested but could not be started).
@ownership Caller owns the context; destroy with lnv_context_destroy on the owner thread.
@thread any-thread (the calling thread becomes the owner)

#### `lnv_context_destroy`

```c
LNV_API void lnv_context_destroy(LnvContext *ctx);
```

Destroy a context. Precondition: every object created from it has been destroyed.
Leaks are reported through the log sink (and panic with LNV_CONTEXT_PANIC_ON_LEAK).
Accepts NULL.
@thread owner-thread (exclusive)
@ownership Consumes `ctx`.
@return None.

#### `lnv_context_allocator`

```c
LNV_API const LnvAllocator *lnv_context_allocator(const LnvContext *ctx);
```

Allocator to use for objects of this context (tracking wrapper if enabled). @thread any-thread @ownership Borrowed from `ctx`. @return Non-NULL allocator pointer.

#### `lnv_context_log_sink`

```c
LNV_API const LnvLogSink *lnv_context_log_sink(const LnvContext *ctx);
```

Log sink used by this context. @thread any-thread @ownership Borrowed from `ctx`. @return Non-NULL log sink pointer.

#### `lnv_context_file_system`

```c
LNV_API const LnvFileSystem *lnv_context_file_system(const LnvContext *ctx);
```

Default file system used by this context. @thread any-thread @ownership Borrowed from `ctx`. @return Non-NULL file system pointer.

#### `lnv_context_flags`

```c
LNV_API uint32_t lnv_context_flags(const LnvContext *ctx);
```

Creation flags stored on `ctx`. @thread any-thread @ownership Borrows `ctx`. @return Bitmask of `LNV_CONTEXT_*`.

#### `lnv_context_owner_thread`

```c
LNV_API uint64_t lnv_context_owner_thread(const LnvContext *ctx);
```

OS thread id of the thread that created `ctx`. @thread any-thread @ownership Borrows `ctx`. @return Non-zero thread id.

#### `lnv_context_jobs`

```c
LNV_API const LnvJobExecutor *lnv_context_jobs(const LnvContext *ctx);
```

Executor for background work of this context (host, owned pool or inline). Never NULL. @thread any-thread @ownership Borrowed from `ctx`. @return Non-NULL executor pointer.

#### `lnv_context_check_thread`

```c
LNV_API LnvResult lnv_context_check_thread(const LnvContext *ctx);
```

@thread any-thread @ownership Borrows `ctx`. @return LNV_OK on the owner thread (or when checks are disabled), LNV_ERR_WRONG_THREAD otherwise.

#### `lnv_context_failv`

```c
LNV_API LnvResult lnv_context_failv(const LnvContext *ctx, LnvResult result, const char *fmt, va_list args) LNV_PRINTF_FORMAT(3, 0);
```

Record a detailed error message for the calling thread using a `va_list` and return `result`.
The message is also logged at ERROR level.
@thread any-thread
@ownership Borrows `ctx` and `fmt`; caller owns `args` (`va_start`/`va_end`).
@return Always returns `result`.

#### `lnv_context_fail`

```c
LNV_API LnvResult lnv_context_fail(const LnvContext *ctx, LnvResult result, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
```

Record a detailed error message for the calling thread and return `result`, so call
sites can write `return lnv_context_fail(ctx, LNV_ERR_IO, "cannot open %s", path);`.
The message is also logged at ERROR level.
@thread any-thread
@ownership Borrows `ctx` and `fmt`.
@return Always returns `result`.

#### `lnv_context_last_error`

```c
LNV_API const char *lnv_context_last_error(const LnvContext *ctx);
```

Last error message recorded on this thread for `ctx`; "" if none. Valid until the next error on this thread. @thread any-thread @ownership Thread-local buffer borrowed until the next error on this thread. @return NUL-terminated error message string.

#### `lnv_context_clear_error`

```c
LNV_API void lnv_context_clear_error(const LnvContext *ctx);
```

Clear the calling thread's last error recorded for `ctx`. @thread any-thread @ownership Borrows `ctx`. @return None.

#### `lnv_context_logv`

```c
LNV_API void lnv_context_logv(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file,
                              int32_t line, const char *fmt, va_list args) LNV_PRINTF_FORMAT(6, 0);
```

Log through the context sink using a `va_list`. No-op if `ctx == NULL`.
@thread any-thread
@ownership Borrows `ctx`, `module`, `file`, and `fmt`; caller owns `args` (`va_start`/`va_end`).
@return None.

#### `lnv_context_log`

```c
LNV_API void lnv_context_log(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file,
                             int32_t line, const char *fmt, ...) LNV_PRINTF_FORMAT(6, 7);
```

Log through the context sink.
@thread any-thread
@ownership Borrows `ctx`, `module`, `file`, and `fmt`.
@return None.

#### `lnv_context_object_created`

```c
LNV_API void lnv_context_object_created(LnvContext *ctx);
```

Child-object accounting used by modules: register on create, unregister on destroy.
lnv_context_destroy reports a non-zero count as a leak.
@thread any-thread
@ownership Borrows `ctx`.
@return None.

#### `lnv_context_object_destroyed`

```c
LNV_API void lnv_context_object_destroyed(LnvContext *ctx);
```

Decrement the live child-object count for `ctx`. @thread any-thread @ownership Borrows `ctx`. @return None.

#### `lnv_context_live_objects`

```c
LNV_API uint64_t lnv_context_live_objects(const LnvContext *ctx);
```

Return the live child-object count tracked on `ctx`. @thread any-thread @ownership Borrows `ctx`. @return Live object count.

#### `lnv_context_next_id`

```c
LNV_API uint32_t lnv_context_next_id(LnvContext *ctx);
```

Allocate the next non-zero id from a per-context atomic counter: unique within `ctx`,
never reused while `ctx` lives.
@return Non-zero id, or 0 if `ctx` is NULL or the 32-bit range is exhausted
        (callers report LNV_ERR_LIMIT_EXCEEDED).
@ownership Value return.
@thread any-thread
@stability stable

## `lunivect/core/date.h`

Lunivect Core - dates and times of day (design: RFC-0041 section 3).
SPDX-License-Identifier: MIT

The Gregorian calendar, also before 1582, in the years 1..9999. No time zones and no leap seconds: a date is what is
printed in a calendar, not a point in time. Everything is plain arithmetic; only lnv_date_time_now asks the system.
@stability experimental

```c
#define LNV_DATE_MIN_YEAR 1
#define LNV_DATE_MAX_YEAR 9999
```

#### `LnvDate`

```c
typedef struct LnvDate {
    int32_t year;                  /* 1..9999 */
    uint8_t month;                 /* 1..12 */
    uint8_t day;                   /* 1..31 */
} LnvDate;
```

A day in the Gregorian calendar, also before 1582. All zero: no date. @stability experimental

#### `LnvTime`

```c
typedef struct LnvTime {
    uint8_t hour;                  /* 0..23 */
    uint8_t minute;                /* 0..59 */
    uint8_t second;                /* 0..59 */
} LnvTime;
```

A time of day without a time zone. @stability experimental

#### `LnvDateTime`

```c
typedef struct LnvDateTime {
    LnvDate date;
    LnvTime time;
} LnvDateTime;
```

@stability experimental

#### `LnvWeekday`

```c
typedef uint32_t LnvWeekday;
```

```c
#define LNV_WEEKDAY_SUNDAY    0u
#define LNV_WEEKDAY_MONDAY    1u
#define LNV_WEEKDAY_TUESDAY   2u
#define LNV_WEEKDAY_WEDNESDAY 3u
#define LNV_WEEKDAY_THURSDAY  4u
#define LNV_WEEKDAY_FRIDAY    5u
#define LNV_WEEKDAY_SATURDAY  6u
```

#### `LnvDateParts`

```c
typedef uint32_t LnvDateParts;
```

```c
#define LNV_DATE_PARTS_DATE    0x1u
#define LNV_DATE_PARTS_TIME    0x2u
#define LNV_DATE_PARTS_SECONDS 0x4u   /* only together with TIME */
```

#### `lnv_date_is_valid`

```c
LNV_API bool lnv_date_is_valid(LnvDate date);
```

Whether `date` is a day that exists, in the years 1..9999.
@return true if it is.
@ownership Value argument.
@thread any-thread
@stability experimental

#### `lnv_time_is_valid`

```c
LNV_API bool lnv_time_is_valid(LnvTime time);
```

Whether `time` is a time of day. 24:00 and second 60 are not.
@return true if it is.
@ownership Value argument.
@thread any-thread
@stability experimental

#### `lnv_date_days_in_month`

```c
LNV_API uint32_t lnv_date_days_in_month(int32_t year, uint32_t month);
```

The number of days of a month.
@return 28..31, or 0 if `year` or `month` is out of range.
@ownership Value arguments.
@thread any-thread
@stability experimental

#### `lnv_date_weekday`

```c
LNV_API LnvWeekday lnv_date_weekday(LnvDate date);
```

The day of the week.
@return LNV_WEEKDAY_*; LNV_WEEKDAY_SUNDAY for a date that is not valid.
@ownership Value argument.
@thread any-thread
@stability experimental

#### `lnv_date_add_days`

```c
LNV_API LnvResult lnv_date_add_days(LnvDate date, int32_t days, LnvDate *out_date);
```

The day `days` days after `date`, or before it if `days` is negative.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`date` is not valid, `out_date` is NULL), LNV_ERR_LIMIT_EXCEEDED (the
        result is not in the years 1..9999). `*out_date` changes only with LNV_OK.
@ownership Writes to caller-provided `out_date`.
@thread any-thread
@stability experimental

#### `lnv_date_add_months`

```c
LNV_API LnvResult lnv_date_add_months(LnvDate date, int32_t months, LnvDate *out_date);
```

The same day `months` months later, or earlier if `months` is negative. A day that the month does not have becomes its
last one: January 31 and one month is February 28 or 29.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED; as lnv_date_add_days.
@ownership Writes to caller-provided `out_date`.
@thread any-thread
@stability experimental

#### `lnv_date_time_compare`

```c
LNV_API int lnv_date_time_compare(LnvDateTime a, LnvDateTime b);
```

The order of two points in time. The date counts first; two values without a date are compared by their time.
Compare with this and not with memcmp: the structures have padding.
@return Less than 0, 0 or greater than 0, as `a` is before, equal to or after `b`.
@ownership Value arguments.
@thread any-thread
@stability experimental

#### `lnv_date_days_between`

```c
LNV_API int32_t lnv_date_days_between(LnvDate from, LnvDate to);
```

The number of days from `from` to `to`; negative if `to` is earlier.
@return Days, or 0 if one of the dates is not valid.
@ownership Value arguments.
@thread any-thread
@stability experimental

#### `lnv_date_iso_week`

```c
LNV_API uint32_t lnv_date_iso_week(LnvDate date, int32_t *out_year);
```

The week of ISO 8601: weeks begin on Monday, and week 1 is the one with the first Thursday of the year.
@param out_year Optional; the year that the week belongs to, which is another one for a few days around New Year.
@return 1..53, or 0 if `date` is not valid.
@ownership Writes to caller-provided `out_year`.
@thread any-thread
@stability experimental

#### `lnv_date_time_parse`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_date_time_parse(const char *text, size_t len, LnvDateTime *out_value, LnvDateParts *out_parts);
```

Read a date or time in ISO 8601: "2026-12-25", "14:30", "14:30:05", "2026-12-25T14:30" or "2026-12-25T14:30:05". Nothing
else is accepted: no spaces, no time zone, no fractions, no years with other than four digits.
@param out_parts Optional; what the text had (LNV_DATE_PARTS_*). The other fields of `*out_value` are zero.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_INVALID_DATA (anything else, a day that does not exist). The
        outputs change only with LNV_OK.
@ownership Borrows `text` for the call; it need not be NUL-terminated.
@thread any-thread
@stability experimental

#### `lnv_date_time_to_iso`

```c
LNV_API LnvResult lnv_date_time_to_iso(LnvDateTime value, LnvDateParts parts, char *buf, size_t cap, size_t *out_len);
```

Write what lnv_date_time_parse reads; `parts` says which of its forms. 20 bytes are enough for every form.
@param buf May be NULL only when `cap` is 0 and `out_len` is not NULL, to ask for the length.
@param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a part that is asked for is not valid, unknown or no `parts`),
        LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; `buf` then is an empty string).
@ownership Writes to caller-provided `buf`.
@thread any-thread
@stability experimental

#### `lnv_date_time_now`

```c
LNV_API LnvResult lnv_date_time_now(LnvDateTime *out_now);
```

The date and time that the clock of the computer shows, in its time zone.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_IO (the system does not say, or the year is not 1..9999).
@ownership Writes to caller-provided `out_now`.
@thread any-thread
@stability experimental

#### `lnv_date_time_from_unix_ns`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_date_time_from_unix_ns(int64_t unix_ns, LnvDateTime *out_value);
```

A moment in time as the clock of this computer showed it, in its time zone, or will show it: for LnvFileInfo::modified_ns and the
time stamps of other programs. In summer time if that applied on that day, whatever applies today. What is left of a second is cut off.
@param unix_ns Nanoseconds since 1970-01-01 00:00 UTC; before that, below 0.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`out_value` is NULL), LNV_ERR_IO (the system does not say).
@ownership Writes to caller-provided `out_value`, only on LNV_OK.
@thread any-thread
@stability experimental

#### `LnvDateStyle`

```c
typedef struct LnvDateStyle {
    uint32_t size;                    /* = sizeof(LnvDateStyle) */
    LnvWeekday first_day_of_week;
    const char *months[12];           /* by itself, as in the title of a calendar */
    const char *months_in_date[12];   /* with a day; Slavic languages have another form there, most others the same */
    const char *weekdays[7];          /* Sunday first */
    const char *weekdays_short[7];    /* for the head of a column: "Mo" */
    const char *am, *pm;
    const char *date;                 /* "d.M.yyyy"; numbers only */
    const char *month_year;           /* "MMMM yyyy" */
    const char *full_date;            /* "dddd, d MMMM yyyy"; has the day of the week */
    const char *time;                 /* "H:mm" or "h:mm tt" */
    const char *time_seconds;         /* "H:mm:ss" */
} LnvDateStyle;
```

How a language writes dates. All strings are UTF-8 and never NULL.
The patterns are made of: yyyy (year, four digits), M MM (month), MMMM (its name), d dd (day), dddd (name of the day of
the week), H HH (hour 0..23), h hh (hour 1..12), mm (minute), ss (second), tt (am or pm). Two letters always write two
digits. Text in '...' stays as it is, '' is one quote; so do all characters that are not ASCII letters.
@stability experimental

#### `lnv_date_style_default`

```c
LNV_API const LnvDateStyle *lnv_date_style_default(void);
```

The style that is used when nothing else is set: English names, ISO order ("yyyy-MM-dd", "HH:mm"), Monday first.
@return Pointer to constant data.
@ownership Static; never freed.
@thread any-thread
@stability experimental

#### `lnv_date_time_format`

```c
LNV_API LnvResult lnv_date_time_format(LnvDateTime value, const char *pattern, const LnvDateStyle *style,
                                       char *buf, size_t cap, size_t *out_len);
```

Write `value` after `pattern`, which is one of `style` or of your own ("MMMM d").
MMMM takes `months_in_date` if the pattern has a day, otherwise `months`. Digits are always 0..9.
@param style NULL: lnv_date_style_default().
@param buf May be NULL only when `cap` is 0 and `out_len` is not NULL, to ask for the length.
@param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the pattern asks for a part that is not valid, has an unknown letter or a quote
        that is not closed), LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; `buf` then is an empty string).
@ownership Borrows everything for the call; writes to caller-provided `buf`.
@thread any-thread
@stability experimental

## `lunivect/core/diag.h`

Lunivect Core - diagnostic counters.
SPDX-License-Identifier: MIT

Named 64-bit counters per context (draw calls, glyph cache misses, decoded frames, ...).
Modules register their counters once; updating is one relaxed atomic operation and is safe
on real-time threads. Inspect and the benchmark tools read them with lnv_diag_snapshot.
@stability stable

```c
#define LNV_DIAG_MAX_COUNTERS 128u
#define LNV_DIAG_NAME_MAX 48u        /* bytes including the NUL terminator */
```

#### `LnvDiagCounter`

```c
typedef uint32_t LnvDiagCounter;
```

Counter id: index + 1. 0 is never a valid counter.

#### `LnvDiagKind`

```c
typedef uint32_t LnvDiagKind;
```

```c
#define LNV_DIAG_CUMULATIVE 0u   /* only grows (lnv_diag_counter_add); readers compute rates from deltas */
#define LNV_DIAG_GAUGE 1u        /* current value (lnv_diag_counter_set), e.g. bytes in a cache */
```

#### `lnv_diag_counter_register`

```c
LNV_API LnvResult lnv_diag_counter_register(LnvContext *ctx, const char *name, LnvDiagKind kind,
                                            LnvDiagCounter *out_counter);
```

Register a counter, or return the existing one with the same name.
@param name "<module>.<what>", e.g. "gpu.draw_calls"; 1..LNV_DIAG_NAME_MAX-1 bytes of printable ASCII.
@ownership Borrows `ctx` and `name`; writes `*out_counter`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS (same name, different kind),
        LNV_ERR_LIMIT_EXCEEDED (LNV_DIAG_MAX_COUNTERS reached).
@thread any-thread

#### `lnv_diag_counter_add`

```c
LNV_API void lnv_diag_counter_add(LnvContext *ctx, LnvDiagCounter counter, uint64_t amount);
```

Add to a counter. Invalid ids are ignored (asserted in debug builds). @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return None.

#### `lnv_diag_counter_set`

```c
LNV_API void lnv_diag_counter_set(LnvContext *ctx, LnvDiagCounter counter, uint64_t value);
```

Set a gauge. @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return None.

#### `lnv_diag_counter_get`

```c
LNV_API uint64_t lnv_diag_counter_get(const LnvContext *ctx, LnvDiagCounter counter);
```

Current value; 0 for invalid ids. @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return Counter value or 0.

#### `LnvDiagSample`

```c
typedef struct LnvDiagSample {
    const char *name;     /* valid for the lifetime of the context */
    LnvDiagCounter counter;
    LnvDiagKind kind;
    uint64_t value;
} LnvDiagSample;
```

#### `lnv_diag_snapshot`

```c
LNV_API size_t lnv_diag_snapshot(const LnvContext *ctx, LnvDiagSample *out, size_t capacity);
```

Copy up to `capacity` counters (in registration order) into `out`.
Values are read one by one, not as an atomic snapshot of all counters.
@ownership Borrows `ctx`; writes caller-owned `out`.
@return Number of registered counters (may exceed `capacity`).
@thread any-thread

## `lunivect/core/event.h`

Lunivect Core - input and window events (RFC-0002).
SPDX-License-Identifier: MIT

Events live in Core because the UI module consumes them without depending on Platform
(04-modules.md): the platform layer (or an embedding host) produces them, the UI reads them.

Strings inside an event (text input, composition, dropped paths, dialog results) are owned by
the producer: with Lunivect's platform layer they stay valid until the next
lnv_platform_poll_event / lnv_platform_wait_event call on the same platform.
Coordinates and sizes are in device-independent pixels (DIP) unless a field says otherwise.
@stability stable

#### `LnvEventType`

```c
typedef uint32_t LnvEventType;
```

```c
#define LNV_EVENT_NONE 0u
```

```c
#define LNV_EVENT_QUIT_REQUESTED 0x100u      /* the user asked to quit (e.g. last window closed, Cmd+Q) */
#define LNV_EVENT_TERMINATING 0x101u         /* the session ends; not cancellable */
#define LNV_EVENT_THEME_CHANGED 0x102u       /* light/dark preference changed */
#define LNV_EVENT_SYSTEM_PREFS_CHANGED 0x103u /* system appearance/accessibility prefs changed (RFC-0026 §6.1) */
#define LNV_EVENT_LOCALE_CHANGED 0x104u      /* preferred system locales changed (RFC-0026 §6.1) */
#define LNV_EVENT_WILL_ENTER_BACKGROUND 0x105u /* app about to become invisible: drain GPU (RFC-0025 §2.2) */
#define LNV_EVENT_DID_ENTER_BACKGROUND 0x106u  /* app is no longer visible (RFC-0025 §2.2) */
#define LNV_EVENT_WILL_ENTER_FOREGROUND 0x107u /* app about to become visible (RFC-0025 §2.2) */
#define LNV_EVENT_DID_ENTER_FOREGROUND 0x108u  /* app is active in foreground again (RFC-0025 §2.2) */
#define LNV_EVENT_LOW_MEMORY 0x109u            /* OS memory pressure; u.low_memory (RFC-0025 §2.2) */
#define LNV_EVENT_BACK_REQUESTED 0x10Au        /* system back / predictive back; u.back (RFC-0025 §2.2) */
```

application

```c
#define LNV_EVENT_WINDOW_SHOWN 0x200u
#define LNV_EVENT_WINDOW_HIDDEN 0x201u
#define LNV_EVENT_WINDOW_EXPOSED 0x202u      /* contents must be redrawn */
#define LNV_EVENT_WINDOW_MOVED 0x203u        /* x, y: position in DIP */
#define LNV_EVENT_WINDOW_RESIZED 0x204u      /* width, height: new size in DIP; pixel_width/height too */
#define LNV_EVENT_WINDOW_SCALE_CHANGED 0x205u /* scale: new content scale (pixels per DIP) */
#define LNV_EVENT_WINDOW_MINIMIZED 0x206u
#define LNV_EVENT_WINDOW_MAXIMIZED 0x207u
#define LNV_EVENT_WINDOW_RESTORED 0x208u
#define LNV_EVENT_WINDOW_FOCUS_GAINED 0x209u
#define LNV_EVENT_WINDOW_FOCUS_LOST 0x20Au
#define LNV_EVENT_WINDOW_CLOSE_REQUESTED 0x20Bu
#define LNV_EVENT_WINDOW_ENTER_FULLSCREEN 0x20Cu
#define LNV_EVENT_WINDOW_LEAVE_FULLSCREEN 0x20Du
#define LNV_EVENT_WINDOW_POINTER_ENTER 0x20Eu
#define LNV_EVENT_WINDOW_POINTER_LEAVE 0x20Fu
#define LNV_EVENT_SURFACE_CREATED 0x210u       /* native render surface ready/recreated (RFC-0025 §2.2) */
#define LNV_EVENT_SURFACE_DESTROYED 0x211u     /* native render surface detached; device kept (RFC-0025 §2.2) */
#define LNV_EVENT_INSETS_CHANGED 0x212u        /* safe area / cutout / gesture bar / IME insets changed (RFC-0025 §2.2) */
#define LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED 0x213u /* ask lnv_platform_window_display_color, which starts these events; no data
```

windows (window_id set; LnvWindowEventData)

```c
#define LNV_EVENT_KEY_DOWN 0x300u
#define LNV_EVENT_KEY_UP 0x301u
#define LNV_EVENT_TEXT_INPUT 0x302u          /* committed text (UTF-8) */
#define LNV_EVENT_TEXT_EDITING 0x303u        /* input-method composition in progress */
#define LNV_EVENT_TEXT_REPLACE 0x304u        /* replace mirror range [a, b) with text/sel/comp (RFC-0025 §5.2) */
```

keyboard and text (LnvKeyEventData, LnvTextEventData, LnvTextEditingEventData, LnvTextReplaceEventData)

```c
#define LNV_EVENT_POINTER_DOWN 0x400u
#define LNV_EVENT_POINTER_UP 0x401u
#define LNV_EVENT_POINTER_MOVE 0x402u
#define LNV_EVENT_POINTER_WHEEL 0x403u
#define LNV_EVENT_POINTER_CANCEL 0x404u      /* a touch was taken over by the system */
```

pointers (LnvPointerEventData)

```c
#define LNV_EVENT_GESTURE_PINCH 0x410u
#define LNV_EVENT_GESTURE_ROTATE 0x411u
#define LNV_EVENT_GESTURE_SWIPE 0x412u
```

gestures that the system recognizes on a touchpad (LnvGestureEventData, RFC-0025 §8.3); never for a touch screen

```c
#define LNV_EVENT_DROP_BEGIN 0x500u
#define LNV_EVENT_DROP_FILE 0x501u           /* text: a file path (UTF-8) */
#define LNV_EVENT_DROP_TEXT 0x502u           /* text: dropped text */
#define LNV_EVENT_DROP_POSITION 0x503u       /* the drag moved over the window */
#define LNV_EVENT_DROP_COMPLETE 0x504u
#define LNV_EVENT_DRAG_OUT_COMPLETE 0x505u   /* outgoing drag ended; window_id is always 0 (RFC-0026 §4.3) */
```

drag and drop onto a window (LnvDropEventData)

```c
#define LNV_EVENT_CLIPBOARD_CHANGED 0x600u
#define LNV_EVENT_DISPLAYS_CHANGED 0x601u    /* a display was added, removed or changed */
#define LNV_EVENT_FILE_DIALOG 0x602u         /* LnvFileDialogEventData */
#define LNV_EVENT_TRAY_ACTIVATED 0x603u      /* LnvTrayEventData (RFC-0026 §5) */
#define LNV_EVENT_APP_MENU_ACTIVATED 0x604u  /* LnvAppMenuEventData; window_id is always 0 (RFC-0026 §7) */
#define LNV_EVENT_MEDIA_CONTROL 0x605u       /* LnvMediaControlEventData; window_id is always 0 (RFC-0031 §2.1) */
#define LNV_EVENT_OPEN_FILES 0x606u          /* LnvOpenFilesEventData; window_id is always 0 (RFC-0032 §2.1) */
```

other

```c
#define LNV_EVENT_HOTKEY 0x608u              /* LnvHotkeyEventData, see lunivect/hotkeys.h: pressed; not repeated while the keys
```

0x607 is reserved for clicks on the tray icon (RFC-0042 §4)

```c
#define LNV_EVENT_HOTKEYS_CHANGED 0x609u     /* the state of some hotkey has changed: ask lnv_platform_hotkey_state; window_id is always 0 */
#define LNV_EVENT_AUDIO_INTERRUPTION 0x60Au  /* the system takes the sound, or gives it back; u.audio_interruption (RFC-0025 §8.5.2) */
#define LNV_EVENT_AUDIO_ROUTE_CHANGED 0x60Bu /* headphones and the like come and go; u.audio_route */
#define LNV_EVENT_GPU_DEVICE_LOST 0x700u     /* posted by App (RFC-0001) */
#define LNV_EVENT_GPU_DEVICE_RESTORED 0x701u
```

```c
#define LNV_EVENT_USER 0x8000u
```

LNV_EVENT_USER and above: application-defined (LnvUserEventData)

#### `LnvKeyMods`

```c
typedef uint32_t LnvKeyMods;
```

Key modifiers (bit mask)

```c
#define LNV_MOD_SHIFT 0x01u
#define LNV_MOD_CTRL 0x02u
#define LNV_MOD_ALT 0x04u
#define LNV_MOD_SUPER 0x08u   /* Windows / Command key */
#define LNV_MOD_CAPS 0x10u
#define LNV_MOD_NUM 0x20u
```

#### `LnvKey`

```c
typedef uint32_t LnvKey;
```

Key codes. Character keys are their (lowercase) Unicode code point as laid out by the current
keyboard layout; other keys are 0x40000000 | scancode. Scancodes are USB HID keyboard usages
(physical key position, layout-independent). The scheme matches USB HID and SDL.

```c
#define LNV_KEY_UNKNOWN 0u
#define LNV_KEY_RETURN 0x0Du
#define LNV_KEY_ESCAPE 0x1Bu
#define LNV_KEY_BACKSPACE 0x08u
#define LNV_KEY_TAB 0x09u
#define LNV_KEY_SPACE 0x20u
#define LNV_KEY_DELETE 0x7Fu
#define LNV_KEY_SCANCODE_MASK 0x40000000u
#define LNV_SCANCODE_A 4u
#define LNV_SCANCODE_Z 29u
#define LNV_SCANCODE_RETURN 40u
#define LNV_SCANCODE_ESCAPE 41u
#define LNV_SCANCODE_BACKSPACE 42u
#define LNV_SCANCODE_TAB 43u
#define LNV_SCANCODE_SPACE 44u
#define LNV_SCANCODE_F1 58u
#define LNV_SCANCODE_F2 59u
#define LNV_SCANCODE_F3 60u
#define LNV_SCANCODE_F4 61u
#define LNV_SCANCODE_F5 62u
#define LNV_SCANCODE_F6 63u
#define LNV_SCANCODE_F7 64u
#define LNV_SCANCODE_F8 65u
#define LNV_SCANCODE_F9 66u
#define LNV_SCANCODE_F10 67u
#define LNV_SCANCODE_F11 68u
#define LNV_SCANCODE_F12 69u
#define LNV_SCANCODE_INSERT 73u
#define LNV_SCANCODE_HOME 74u
#define LNV_SCANCODE_PAGEUP 75u
#define LNV_SCANCODE_DELETE 76u
#define LNV_SCANCODE_END 77u
#define LNV_SCANCODE_PAGEDOWN 78u
#define LNV_SCANCODE_RIGHT 79u
#define LNV_SCANCODE_LEFT 80u
#define LNV_SCANCODE_DOWN 81u
#define LNV_SCANCODE_UP 82u
#define LNV_SCANCODE_LCTRL 224u
#define LNV_SCANCODE_LSHIFT 225u
#define LNV_SCANCODE_LALT 226u
#define LNV_SCANCODE_LSUPER 227u
#define LNV_SCANCODE_RCTRL 228u
#define LNV_SCANCODE_RSHIFT 229u
#define LNV_SCANCODE_RALT 230u
#define LNV_SCANCODE_RSUPER 231u
#define LNV_KEY_F1 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1)
#define LNV_KEY_F2 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F2)
#define LNV_KEY_F3 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F3)
#define LNV_KEY_F4 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F4)
#define LNV_KEY_F5 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F5)
#define LNV_KEY_F6 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F6)
#define LNV_KEY_F7 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F7)
#define LNV_KEY_F8 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F8)
#define LNV_KEY_F9 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F9)
#define LNV_KEY_F10 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F10)
#define LNV_KEY_F11 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F11)
#define LNV_KEY_F12 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12)
#define LNV_KEY_INSERT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_INSERT)
#define LNV_KEY_HOME LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_HOME)
#define LNV_KEY_PAGEUP LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_PAGEUP)
#define LNV_KEY_END LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_END)
#define LNV_KEY_PAGEDOWN LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_PAGEDOWN)
#define LNV_KEY_RIGHT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RIGHT)
#define LNV_KEY_LEFT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LEFT)
#define LNV_KEY_DOWN LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DOWN)
#define LNV_KEY_UP LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_UP)
```

#### `LnvKeyEventData`

```c
typedef struct LnvKeyEventData {
    LnvKey key;
    uint32_t scancode;
    LnvKeyMods mods;
    bool repeat;                  /* auto-repeat of a held key */
} LnvKeyEventData;
```

#### `LnvTextEventData`

```c
typedef struct LnvTextEventData {
    const char *text;             /* UTF-8, NUL-terminated; see the lifetime note above */
} LnvTextEventData;
```

#### `LnvTextEditingEventData`

```c
typedef struct LnvTextEditingEventData {
    const char *text;             /* the composition string (UTF-8) */
    int32_t cursor;               /* byte offset of the caret in `text`; -1 = unknown */
    int32_t selection_length;     /* bytes selected after the caret; 0 = none */
} LnvTextEditingEventData;
```

#### `LnvTextReplaceEventData`

```c
typedef struct LnvTextReplaceEventData {
    const char *text;             /* replacement UTF-8, NUL-terminated; valid until next poll/wait */
    uint64_t    revision;         /* echoes LnvTextInputConfig::revision this edit is based on */
    uint32_t    replace_start;    /* mirror UTF-8 byte start [replace_start, replace_end) */
    uint32_t    replace_end;      /* mirror UTF-8 byte end */
    uint32_t    selection_start;  /* new selection start in post-edit mirror (UTF-8 bytes) */
    uint32_t    selection_end;    /* new selection end in post-edit mirror (UTF-8 bytes) */
    int32_t     composing_start;  /* new composition start in post-edit mirror (-1 = none) */
    int32_t     composing_end;    /* new composition end in post-edit mirror (-1 = none) */
} LnvTextReplaceEventData; /* 40 B, align 8 */
```

Platform -> UI mirror edit payload (LNV_EVENT_TEXT_REPLACE, RFC-0025 §2.2 / §5.2).
All offsets are UTF-8 byte offsets in the active mirror.
@stability experimental

```c
#define LNV_TEXT_INPUT_MAX_MIRROR_BYTES 4096u
```

Soft-keyboard configuration & nearby-cursor text mirror (RFC-0025 §5.1, shared by UI & Platform).

#### `LnvTextInputKind`

```c
typedef uint32_t LnvTextInputKind;
```

Soft-keyboard input kind hint (RFC-0025 §5.1). @stability experimental

```c
#define LNV_TEXT_INPUT_DEFAULT   0u
#define LNV_TEXT_INPUT_EMAIL     1u
#define LNV_TEXT_INPUT_URL       2u
#define LNV_TEXT_INPUT_NUMBER    3u /* integer keypad */
#define LNV_TEXT_INPUT_DECIMAL   4u /* signed decimal keypad (SpinBox) */
#define LNV_TEXT_INPUT_PASSWORD  5u /* disables suggestions/autocorrect; placeholder-only mirror */
#define LNV_TEXT_INPUT_SEARCH    6u
#define LNV_TEXT_INPUT_MULTILINE 7u /* TextArea: enter inserts newline */
```

#### `LnvTextInputAction`

```c
typedef uint32_t LnvTextInputAction;
```

Soft-keyboard IME action button hint (RFC-0025 §5.1). @stability experimental

```c
#define LNV_TEXT_ACTION_DEFAULT 0u
#define LNV_TEXT_ACTION_DONE    1u
#define LNV_TEXT_ACTION_NEXT    2u
#define LNV_TEXT_ACTION_SEARCH  3u
#define LNV_TEXT_ACTION_SEND    4u
#define LNV_TEXT_ACTION_GO      5u
```

#### `LnvTextInputConfig`

```c
typedef struct LnvTextInputConfig {
    uint32_t           size;               /* = sizeof(LnvTextInputConfig) */
    bool               enabled;
    bool               autocorrect;
    uint8_t            _pad[2];
    LnvTextInputKind   kind;
    LnvTextInputAction action;
    LnvRect            caret_dip;          /* active caret/selection anchor in window DIP */
    const char        *mirror_utf8;        /* NULL when disabled or empty; <= 4096 bytes */
    uint32_t           mirror_len;         /* byte length of mirror_utf8 */
    uint32_t           mirror_origin_byte; /* UTF-8 byte offset of mirror_utf8[0] in full doc */
    uint32_t           selection_start;    /* UTF-8 byte offset in mirror_utf8 */
    uint32_t           selection_end;      /* UTF-8 byte offset in mirror_utf8 (>= selection_start) */
    int32_t            composing_start;    /* UTF-8 byte offset in mirror_utf8 (-1 = none) */
    int32_t            composing_end;      /* UTF-8 byte offset in mirror_utf8 (-1 = none) */
    uint64_t           revision;           /* monotonic per-session revision */
} LnvTextInputConfig;
```

Soft-keyboard activation config & nearby-cursor UTF-8 mirror (RFC-0025 §5.1). @stability experimental

#### `lnv_text_input_config_default`

```c
LNV_INLINE LnvTextInputConfig lnv_text_input_config_default(void)
;
```

Return default-initialized LnvTextInputConfig. @stability experimental

#### `LnvPointerType`

```c
typedef uint32_t LnvPointerType;
```

```c
#define LNV_POINTER_MOUSE 0u
#define LNV_POINTER_TOUCH 1u
#define LNV_POINTER_PEN 2u
```

#### `LnvPointerButton`

```c
typedef uint32_t LnvPointerButton;
```

```c
#define LNV_BUTTON_NONE 0u
#define LNV_BUTTON_LEFT 1u
#define LNV_BUTTON_MIDDLE 2u
#define LNV_BUTTON_RIGHT 3u
#define LNV_BUTTON_X1 4u
#define LNV_BUTTON_X2 5u
```

#### `LnvWheelFlags`

```c
typedef uint32_t LnvWheelFlags;
```

```c
#define LNV_WHEEL_PRECISE 0x1u    /* a touchpad, or a wheel without notches: follow it directly, do not animate */
```

#### `LnvPointerEventData`

```c
typedef struct LnvPointerEventData {
    LnvPointerType pointer_type;
    LnvWheelFlags wheel_flags;    /* WHEEL */
    uint64_t pointer_id;          /* touch finger / pen id; 0 for the mouse */
    float x, y;                   /* position in the window, DIP */
    LnvPointerButton button;      /* DOWN/UP: the button that changed */
    uint32_t buttons;             /* buttons held after the event (LNV_BUTTON_MASK bits) */
    uint32_t clicks;              /* DOWN/UP: 1 single, 2 double, ... */
    float wheel_x, wheel_y;       /* WHEEL: in notches, positive = right / away from the user; as the system sends
                                   * it, so "natural scrolling" is in it already */
    float pressure;               /* 0..1; 1 for buttons without pressure */
    LnvKeyMods mods;
    float wheel_unit_dip;         /* WHEEL: what 1.0 of wheel_x or wheel_y is in DIP, at the speed the user has set in
                                   * the system; 0 = unknown, count 48 */
} LnvPointerEventData;
```

#### `LnvGesturePhase`

```c
typedef uint32_t LnvGesturePhase;
```

Where a gesture is that takes some time (RFC-0025 §8.3). @stability experimental

```c
#define LNV_GESTURE_BEGIN 0u
#define LNV_GESTURE_UPDATE 1u
#define LNV_GESTURE_END 2u
#define LNV_GESTURE_CANCEL 3u     /* taken back: by the system, or because the window has lost the focus */
```

#### `LnvSwipeDirection`

```c
typedef uint32_t LnvSwipeDirection;
```

Where the fingers went, on the screen; writing from right to left changes nothing (RFC-0025 §8.3). @stability experimental

```c
#define LNV_SWIPE_NONE 0u
#define LNV_SWIPE_LEFT 1u
#define LNV_SWIPE_RIGHT 2u
#define LNV_SWIPE_UP 3u
#define LNV_SWIPE_DOWN 4u
```

#### `LnvGestureEventData`

```c
typedef struct LnvGestureEventData {
    LnvGesturePhase phase;        /* PINCH and ROTATE */
    uint32_t finger_count;
    float center_x, center_y;     /* in the window, DIP: where the pointer is */
    float scale;                  /* PINCH: since the last event of the gesture; larger than 1 = the fingers move apart */
    float rotation_rad;           /* ROTATE: since the last event of the gesture; positive = counter-clockwise */
    float velocity_x, velocity_y; /* SWIPE: DIP per second */
    LnvSwipeDirection direction;  /* SWIPE */
} LnvGestureEventData; /* 36 B, align 4 */
```

A gesture on a touchpad (RFC-0025 §2.2). @stability experimental

#### `LnvWindowEventData`

```c
typedef struct LnvWindowEventData {
    int32_t x, y;                 /* MOVED */
    int32_t width, height;        /* RESIZED: DIP */
    int32_t pixel_width, pixel_height;   /* RESIZED: pixels */
    float scale;                  /* SCALE_CHANGED (and RESIZED): pixels per DIP */
} LnvWindowEventData;
```

#### `LnvDropEventData`

```c
typedef struct LnvDropEventData {
    const char *text;             /* DROP_FILE: path; DROP_TEXT: text; else NULL */
    float x, y;                   /* position in the window, DIP */
} LnvDropEventData;
```

#### `LnvDragAction`

```c
typedef uint32_t LnvDragAction;
```

Outgoing OS drag-and-drop action mask (RFC-0026 §4.3). @stability experimental

```c
#define LNV_DRAG_ACTION_NONE 0u
#define LNV_DRAG_ACTION_COPY 0x1u
#define LNV_DRAG_ACTION_MOVE 0x2u
#define LNV_DRAG_ACTION_LINK 0x4u
```

#### `LnvDragOutEventData`

```c
typedef struct LnvDragOutEventData {
    uint64_t drag_id;
    LnvDragAction action;         /* accepted action, or LNV_DRAG_ACTION_NONE */
    LnvResult result;             /* LNV_OK (incl. cancel) or platform error */
    bool accepted;
    bool remove_source;           /* the content was moved, and the source has to delete the original (RFC-0040 §3.3) */
    /* Only where the system tells, so far on Windows, and on macOS for a drag with LnvDragDesc.offer or .session: */
    bool dropped;                 /* the button was released; nobody wanted it if `accepted` is false. False: the drag was
                                   * cancelled, or the system does not tell */
    bool outside;                 /* dropped, and not over a window of this platform */
    float x, y;                   /* dropped: where, in the source window, DIP; NAN: unknown */
} LnvDragOutEventData;
```

Outgoing OS drag-and-drop completion payload (RFC-0026 §4.3). @stability experimental

```c
#define LNV_FILE_DIALOG_FLAG_OPAQUE_URI 0x1u
```

`paths` are no paths but names that only lnv_platform_file_open_uri and its like can use (iOS, RFC-0025 §7).

#### `LnvFileDialogEventData`

```c
typedef struct LnvFileDialogEventData {
    uint64_t request_id;          /* the id given to lnv_platform_show_file_dialog */
    const char *const *paths;     /* chosen paths (UTF-8); NULL when cancelled */
    uint32_t path_count;
    int32_t filter;               /* index of the filter the user picked; -1 = none/unknown */
    LnvResult result;             /* LNV_OK (also when cancelled), or why the dialog failed */
    uint32_t flags;               /* LNV_FILE_DIALOG_FLAG_* */
} LnvFileDialogEventData;
```

#### `LnvMemoryPressureLevel`

```c
typedef uint32_t LnvMemoryPressureLevel;
```

```c
#define LNV_MEM_PRESSURE_MODERATE 0u
#define LNV_MEM_PRESSURE_HIGH     1u
#define LNV_MEM_PRESSURE_CRITICAL 2u
```

#### `LnvLowMemoryEventData`

```c
typedef struct LnvLowMemoryEventData {
    LnvMemoryPressureLevel level;
} LnvLowMemoryEventData; /* 4 B, align 4 */
```

#### `LnvBackPhase`

```c
typedef uint32_t LnvBackPhase;
```

Back navigation phase for LNV_EVENT_BACK_REQUESTED (RFC-0025 §2.2). @stability experimental

```c
#define LNV_BACK_COMMIT 0u              /* final back action */
#define LNV_BACK_PREDICTIVE_START 1u    /* Android 14+ predictive gesture began */
#define LNV_BACK_PREDICTIVE_PROGRESS 2u /* progress in [0, 1] */
#define LNV_BACK_PREDICTIVE_CANCEL 3u   /* user aborted back gesture */
```

#### `LnvBackEdge`

```c
typedef uint32_t LnvBackEdge;
```

Screen edge origin for predictive back gestures (RFC-0025 §2.2). @stability experimental

```c
#define LNV_BACK_EDGE_NONE 0u
#define LNV_BACK_EDGE_LEFT 1u
#define LNV_BACK_EDGE_RIGHT 2u
```

#### `LnvBackEventData`

```c
typedef struct LnvBackEventData {
    LnvBackPhase phase; /* @stability experimental */
    LnvBackEdge edge;   /* @stability experimental */
    float progress;  /* [0.0, 1.0] for PREDICTIVE_PROGRESS, else 0.0 */
    float touch_x;   /* DIP in window coords, or 0 if hardware key */
    float touch_y;   /* DIP in window coords, or 0 if hardware key */
} LnvBackEventData; /* 20 B, align 4 */
```

#### `LnvTrayEventData`

```c
typedef struct LnvTrayEventData {
    uint32_t tray_id;
    uint32_t item_id;
    bool checked;                 /* CHECKBOX state after toggle */
} LnvTrayEventData;
```

#### `LnvAppMenuRole`

```c
typedef uint32_t LnvAppMenuRole;
```

Semantic role for native global application menu items (RFC-0026 §7.3). @stability experimental

```c
#define LNV_APP_MENU_ROLE_NONE              0u
#define LNV_APP_MENU_ROLE_ABOUT             1u
#define LNV_APP_MENU_ROLE_SETTINGS          2u  /* macOS Cmd+, */
#define LNV_APP_MENU_ROLE_HIDE              3u  /* macOS Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_HIDE_OTHERS       4u  /* macOS Opt+Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_SHOW_ALL          5u  /* macOS Show All (OS handled) */
#define LNV_APP_MENU_ROLE_QUIT              6u  /* macOS Cmd+Q (single-dispatch rule §7.1) */
#define LNV_APP_MENU_ROLE_UNDO              7u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_REDO              8u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_CUT               9u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_COPY              10u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_PASTE             11u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_SELECT_ALL        12u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_MINIMIZE          13u /* OS handled on macOS: performMiniaturize: */
#define LNV_APP_MENU_ROLE_ZOOM              14u /* OS handled on macOS: performZoom: */
#define LNV_APP_MENU_ROLE_CLOSE_WINDOW      15u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_SERVICES          16u /* SUBMENU only (<=1): NSApp.servicesMenu */
#define LNV_APP_MENU_ROLE_WINDOW_MENU       17u /* SUBMENU only (<=1): NSApp.windowsMenu */
#define LNV_APP_MENU_ROLE_HELP_MENU         18u /* SUBMENU only (<=1): NSApp.helpMenu */
#define LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN 19u /* ACTION only, OS handled on macOS: toggleFullScreen: */
```

#### `LnvAppMenuEventData`

```c
typedef struct LnvAppMenuEventData {
    uint64_t menu_epoch;          /* epoch bound when the menu item was created */
    uint32_t item_id;             /* unique menu item ID */
    LnvAppMenuRole role;          /* semantic role */
    uint32_t target_window_id;    /* focused window ID at trigger time (0 if none) */
    bool checked;                 /* CHECKBOX state after toggle */
} LnvAppMenuEventData;
```

Native global application menu activation payload (RFC-0026 §7.3). @stability experimental

#### `LnvMediaControls`

```c
typedef struct LnvMediaControls LnvMediaControls;
```

#### `LnvMediaPlaybackState`

```c
typedef uint32_t LnvMediaPlaybackState;
```

System media playback state (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_PLAYBACK_STOPPED 0u
#define LNV_MEDIA_PLAYBACK_PAUSED  1u
#define LNV_MEDIA_PLAYBACK_PLAYING 2u
```

#### `LnvMediaRepeatMode`

```c
typedef uint32_t LnvMediaRepeatMode;
```

System media repeat mode (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_REPEAT_OFF   0u
#define LNV_MEDIA_REPEAT_TRACK 1u
#define LNV_MEDIA_REPEAT_ALL   2u
```

#### `LnvMediaControlCmd`

```c
typedef uint32_t LnvMediaControlCmd;
```

System media control command kind (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_CMD_PLAY        1u
#define LNV_MEDIA_CMD_PAUSE       2u
#define LNV_MEDIA_CMD_TOGGLE      3u
#define LNV_MEDIA_CMD_STOP        4u
#define LNV_MEDIA_CMD_NEXT        5u
#define LNV_MEDIA_CMD_PREVIOUS    6u
#define LNV_MEDIA_CMD_SEEK_TO     7u  /* position_ns is absolute target */
#define LNV_MEDIA_CMD_SEEK_REL    8u  /* delta_ns is signed offset */
#define LNV_MEDIA_CMD_SET_RATE    9u  /* playback_rate > 0 */
#define LNV_MEDIA_CMD_SET_SHUFFLE 10u /* shuffle boolean */
#define LNV_MEDIA_CMD_SET_REPEAT  11u /* repeat mode (OFF / TRACK / ALL) */
```

#### `LnvMediaControlReason`

```c
typedef uint32_t LnvMediaControlReason;
```

Reason for an inbound system media control command (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_REASON_USER         0u /* media key, headset button, OS overlay */
#define LNV_MEDIA_REASON_INTERRUPTION 1u /* not used by any system: see LNV_EVENT_AUDIO_INTERRUPTION */
#define LNV_MEDIA_REASON_OUTPUT_LOST  2u /* not used by any system: see LNV_EVENT_AUDIO_ROUTE_CHANGED */
```

#### `LnvMediaControlEventData`

```c
typedef struct LnvMediaControlEventData {
    uint32_t size;                /* = sizeof(LnvMediaControlEventData) */
    LnvMediaControlCmd cmd;
    LnvMediaControls *controls;   /* handle that emitted this event (never dereference if destroyed) */
    LnvMediaControlReason reason;
    bool can_resume;              /* valid when reason == INTERRUPTION */
    bool shuffle;                 /* for SET_SHUFFLE */
    uint8_t _pad[2];
    LnvMediaRepeatMode repeat;    /* for SET_REPEAT */
    uint32_t _pad2;
    int64_t position_ns;          /* for SEEK_TO */
    int64_t delta_ns;             /* for SEEK_REL */
    double  playback_rate;        /* for SET_RATE */
} LnvMediaControlEventData;
```

Inbound system media control command payload (LNV_EVENT_MEDIA_CONTROL, RFC-0031 §2.1).
Fields are packed to 56 bytes (align 8) so sizeof(LnvEvent) remains 72 bytes.
@stability experimental

#### `lnv_media_control_event_data_default`

```c
LNV_INLINE LnvMediaControlEventData lnv_media_control_event_data_default(void)
;
```

Return default-initialized LnvMediaControlEventData. @stability experimental

#### `LnvOpenFilesEventData`

```c
typedef struct LnvOpenFilesEventData {
    const char *const *paths;     /* UTF-8 file paths or URIs */
    uint32_t count;               /* number of entries in `paths` */
    bool from_second_instance;    /* true when forwarded by a second instance */
    const char *working_dir;      /* nullable UTF-8 cwd for resolving relative paths */
    const char *activation_token; /* nullable Wayland XDG_ACTIVATION_TOKEN / X11 DESKTOP_STARTUP_ID */
} LnvOpenFilesEventData;
```

Incoming open-files / URI event (LNV_EVENT_OPEN_FILES, RFC-0032 §2.1).
Strings are deep-copied into LnvEvent producer storage and stay valid until the next
lnv_platform_poll_event / lnv_platform_wait_event call on the same platform.
Entries forwarded from a second instance (`from_second_instance == true`) are raw
command-line arguments after `argv[0]` (may include flags/options; the app parses them).
Entries from OS open-file events (Finder, Android Intent, iOS URL contexts) contain only
file paths or URIs.
@stability experimental

#### `LnvHotkeyEventData`

```c
typedef struct LnvHotkeyEventData {
    uint32_t id;                  /* LnvHotkey::id */
    const char *activation_token; /* nullable; for lnv_platform_window_raise. Valid until the next poll or wait */
} LnvHotkeyEventData;             /* 16 B, align 8 */
```

A global hotkey was pressed (RFC-0042 §5.2). @stability experimental

#### `LnvAudioInterruptionPhase`

```c
typedef uint32_t LnvAudioInterruptionPhase;
```

Where an interruption of the sound stands. @stability experimental

```c
#define LNV_AUDIO_INTERRUPTION_BEGAN 0u  /* a call, an alarm, another player: the sound is off already */
#define LNV_AUDIO_INTERRUPTION_ENDED 1u  /* does not come after every BEGAN: another player may keep the sound for good */
```

#### `LnvAudioInterruptionEventData`

```c
typedef struct LnvAudioInterruptionEventData {
    LnvAudioInterruptionPhase phase;
    uint32_t reason;              /* 0: not known; 1: for a while; 2: for good. iOS does not say */
    bool should_resume;           /* with ENDED: the system thinks that what was heard before should go on */
} LnvAudioInterruptionEventData;  /* 12 B, align 4 */
```

The system took the sound of the program, or gives it back: iOS (RFC-0025 §8.5.2). window_id is always 0. @stability experimental

#### `LnvAudioRouteChangeReason`

```c
typedef uint32_t LnvAudioRouteChangeReason;
```

Why the sound comes out somewhere else. @stability experimental

```c
#define LNV_AUDIO_ROUTE_OTHER 0u
#define LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE 1u /* headphones unplugged, Bluetooth out of reach: what plays should pause */
#define LNV_AUDIO_ROUTE_NEW_DEVICE_AVAILABLE 2u
```

#### `LnvAudioRouteEventData`

```c
typedef struct LnvAudioRouteEventData {
    LnvAudioRouteChangeReason reason;
} LnvAudioRouteEventData;         /* 4 B, align 4 */
```

The sound comes out somewhere else: iOS (RFC-0025 §8.5.2). window_id is always 0. @stability experimental

#### `LnvUserEventData`

```c
typedef struct LnvUserEventData {
    int32_t code;
    void *data1, *data2;
} LnvUserEventData;
```

#### `LnvEvent`

```c
typedef struct LnvEvent {
    LnvEventType type;
    uint32_t window_id;           /* 0 = not tied to a window */
    int64_t timestamp_ns;         /* lnv_time_now_ns clock; source declared by the platform backend */
    union {
        LnvKeyEventData key;
        LnvTextEventData text;
        LnvTextEditingEventData editing;
        LnvTextReplaceEventData text_replace; /* @stability experimental */
        LnvPointerEventData pointer;
        LnvGestureEventData gesture;          /* @stability experimental (RFC-0025 §2.2) */
        LnvWindowEventData window;
        LnvDropEventData drop;
        LnvDragOutEventData drag_out;         /* @stability experimental */
        LnvFileDialogEventData dialog;
        LnvLowMemoryEventData low_memory;
        LnvBackEventData back;
        LnvTrayEventData tray;
        LnvAppMenuEventData app_menu;         /* @stability experimental */
        LnvMediaControlEventData media_control; /* @stability experimental (RFC-0031 §2.1) */
        LnvOpenFilesEventData open_files;     /* @stability experimental (RFC-0032 §2.1) */
        LnvHotkeyEventData hotkey;            /* @stability experimental (RFC-0042 §5.2) */
        LnvAudioInterruptionEventData audio_interruption; /* @stability experimental (RFC-0025 §8.5.2) */
        LnvAudioRouteEventData audio_route;   /* @stability experimental (RFC-0025 §8.5.2) */
        LnvUserEventData user;
    } u;
} LnvEvent;
```

#### `lnv_event_type_name`

```c
LNV_API const char *lnv_event_type_name(LnvEventType type);
```

Name of an event type for logs ("KEY_DOWN", "USER", ...); "UNKNOWN" otherwise. @thread any-thread @ownership None. @return Static NUL-terminated string.

#### `LnvSystemCursor`

```c
typedef uint32_t LnvSystemCursor;
```

System cursor shapes (moved from platform.h in RFC-0011, values unchanged; shared by UI and
Platform so UI does not depend on Platform).

```c
#define LNV_CURSOR_DEFAULT 0u
#define LNV_CURSOR_TEXT 1u
#define LNV_CURSOR_WAIT 2u
#define LNV_CURSOR_CROSSHAIR 3u
#define LNV_CURSOR_PROGRESS 4u
#define LNV_CURSOR_RESIZE_NWSE 5u
#define LNV_CURSOR_RESIZE_NESW 6u
#define LNV_CURSOR_RESIZE_EW 7u
#define LNV_CURSOR_RESIZE_NS 8u
#define LNV_CURSOR_MOVE 9u
#define LNV_CURSOR_NOT_ALLOWED 10u
#define LNV_CURSOR_POINTER 11u   /* the hand over links */
#define LNV_CURSOR_HIDDEN 12u
```

```c
#define LNV_CURSOR_GRAB 13u      /* an open hand: this can be moved around */
#define LNV_CURSOR_GRABBING 14u  /* a closed one: it is being moved */
#define LNV_CURSOR_COUNT 15u     /* a host treats what it does not know as LNV_CURSOR_DEFAULT: there may be more one day */
```

The system's own on macOS. Windows has none, and SDL does not have those of Linux: there it is the hand over links, and the
arrows of LNV_CURSOR_MOVE.

#### `LnvWindowHit`

```c
typedef uint32_t LnvWindowHit;
```

Custom title-bar hit-test region (RFC-0011 §15.2, shared by UI and Platform; resize borders are
handled by Platform without calling the hit-test callback).
@stability stable

```c
#define LNV_WINDOW_HIT_CLIENT 0u
#define LNV_WINDOW_HIT_CAPTION 1u
#define LNV_WINDOW_HIT_MINIMIZE 2u
#define LNV_WINDOW_HIT_MAXIMIZE 3u
#define LNV_WINDOW_HIT_CLOSE 4u
```

## `lunivect/core/file_path.h`

Lunivect Core - file paths as text (design: RFC-0039 section 5).
SPDX-License-Identifier: MIT

Nothing here touches the disk. The rules are those of the system the program runs on:

Windows: both '/' and '\' separate names. The roots are "C:/", "//server/share" and "/", the root of the current
drive.
  - "\\?\C:\a" and "\\?\UNC\server\share\a" are "C:/a" and "//server/share/a". Windows takes what is behind this prefix
    more literally: '/' does not separate names there, so use lnv_file_path_normalize, which removes it, before you add
    something; and "NUL" is a file there, but a device without it. Where the path without the prefix would be another
    file (names that end with '.' or ' ', and ".." above the root), lnv_file_path_normalize refuses it.
  - Not paths of files: devices ("\\.\pipe\a", "//server/pipe/a", "\\?\Volume{...}\a", "\??\a"), and "//server" without
    a share directly behind it ("//server", "//server//share", "///server/share").
  - "C:a" and "C:" mean the folder that some program last used on drive C, and "a.txt:b" is a hidden second content of
    the file "a.txt". Almost always this is a mistake.
  lnv_file_path_normalize and lnv_file_path_relative refuse all of these, lnv_file_path_append most (see there).
Other systems: only '/' separates names, the only root is "/", every other character can be a part of a name.

The results use '/', as all paths from Lunivect do; lnv_file_path_to_native changes that for display.

Names are not checked: a path can still contain "..", or a name that Windows does not allow ("NUL", "a?", "a."). Use
lnv_path_normalize for a name that comes from a file or from the network. If such a name may contain "..", append it to
the folder, normalize the result, and see whether that is still inside the normalized folder ("/music2/a" is not inside
"/music"). Then open the normalized path, not the text that you began with.

lnv_path_* (without "file") are vector paths, except lnv_path_normalize.
@stability experimental

```c
#define LNV_FILE_PATH_MAX_BYTES 4096u
```

#### `lnv_file_path_name`

```c
LNV_API LnvStr lnv_file_path_name(LnvStr path);
```

The last part: "a/b.txt" -> "b.txt", "a/b/" -> "b"; empty for a root ("/", "C:/", "//server/share"), for "", and on Windows for "C:" and what is not a path of a file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental

#### `lnv_file_path_extension`

```c
LNV_API LnvStr lnv_file_path_extension(LnvStr path);
```

Without the dot: "a.tar.gz" -> "gz"; empty for "a", "a." and ".profile" (dots at the start of a name do not count), and on Windows for a name with ':', whose ending says nothing about the file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental

#### `lnv_file_path_stem`

```c
LNV_API LnvStr lnv_file_path_stem(LnvStr path);
```

The name without the extension and its dot: "a.tar.gz" -> "a.tar". The whole name if the extension is empty: "a." -> "a.", ".profile" -> ".profile". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental

#### `lnv_file_path_parent`

```c
LNV_API LnvStr lnv_file_path_parent(LnvStr path);
```

The path without its last part: "a/b.txt" -> "a", "/a" -> "/", "C:/a" -> "C:/", "//server/share/a" -> "//server/share", "C:a" -> "C:"; empty if that leaves nothing ("a") and if lnv_file_path_name is empty ("/"). @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental

#### `lnv_file_path_is_absolute`

```c
LNV_API bool lnv_file_path_is_absolute(LnvStr path);
```

Windows: "C:/a" and "//server/share/a" are absolute; "/a", "C:a", "//server" and devices are not. Elsewhere: starts with '/'. @thread any-thread @ownership Borrows `path`. @return true if absolute. @stability experimental

#### `lnv_file_path_append`

```c
LNV_API LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name);
```

Add '/' if needed (not to an empty path), then `name`, to the path in `path`. `name` can have several parts, and ".."
is allowed: check names that come from outside with lnv_path_normalize first. An empty `name` changes nothing.
So that joining cannot lead somewhere else entirely, `name` must not start with a separator. On Windows it must not
contain ':' either ("C:/a", "C:a", "a:b"), nothing can be added to "C:", and "/" and "??/a" do not become a device.
@thread owner-thread (`path` is unsynchronized)
@param path  Not checked, apart from "C:".
@param name  UTF-8 without U+0000. Can be a part of `path`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW. On failure `path` is unchanged.
@ownership Borrows `name`.
@stability experimental

#### `lnv_file_path_normalize`

```c
LNV_API LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out);
```

The same path in one spelling: '/' only, no "." or empty parts, ".." resolved where possible, no '/' at the end (but
"/" and "C:/"), on Windows an upper-case drive letter and no \\?\ prefix. "" becomes ".". ".." above a root is
dropped; at the start of a relative path it stays: "a/../../b" -> "../b".
Works on the text alone: if a part before ".." is a link, the result can be another place than what the system finds.
@thread any-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, U+0000; on Windows a device, "//server", "C:a", ':' in a
        name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
@stability experimental

#### `lnv_file_path_relative`

```c
LNV_API LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out);
```

How to get from the folder `from` to `path`: ("/a/b", "/a/c/d") -> "../c/d"; "." if they are the same.
Both must be absolute, or both relative to the same folder, or both start at the root of the current drive ("/a" on
Windows). Names are compared exactly, so on a disk that ignores case the way can be longer than needed, but it
leads there; on Windows the drive letter, server and share are compared without regard to the case of A-Z.
Works on the text alone, as lnv_file_path_normalize does: if `from` is or contains a link, the system can start from
another place, and does not get to `path`.
@thread any-thread
@return LNV_OK, LNV_ERR_NOT_FOUND (there is no way: another drive or share, or `from` starts with more ".."),
        LNV_ERR_INVALID_ARGUMENT (one absolute and one not, or as lnv_file_path_normalize), LNV_ERR_LIMIT_EXCEEDED
        (a path or the result is longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. Neither path may be a part of `out`.
@stability experimental

#### `lnv_file_path_to_native`

```c
LNV_API void lnv_file_path_to_native(LnvStrBuf *path);
```

Replace '/' by '\' on Windows, for display and for other programs; does nothing elsewhere. @thread owner-thread (`path` is unsynchronized) @ownership Changes `path` in place. @return None. @stability experimental

## `lunivect/core/files.h`

Lunivect Core - files and folders on the disk (design: RFC-0039 section 4).
SPDX-License-Identifier: MIT

For the user's own files, anywhere. For resources of the application use fs.h, which stays inside one folder.
Everything here waits for the disk or the network: call it from a worker thread if the user interface must not stop.

Paths are UTF-8, at most LNV_FS_MAX_PATH_BYTES long, absolute or relative to the current folder. '/' at the end does not
count. macOS and iOS take 1023 bytes, and a link in the path counts together with what comes behind it: more than that is
LNV_ERR_LIMIT_EXCEEDED. On Windows paths are taken like this, always:
  - '/' and '\' both work, "." and ".." are resolved in the text, and long paths work without a manifest.
  - Names are taken as they are. "NUL" and "a." are names of files, which exist if a program such as WSL made them; the
    functions that make something new refuse them, because most other programs cannot use them. Files opened with
    lnv_native_file_system follow the rules of the system instead: there "a." is "a" and "NUL" is a device.
  - Refused, LNV_ERR_INVALID_ARGUMENT: devices ("\\.\..."), "C:a" (relative to the last folder on that drive), and ':' in
    a name, which would mean a hidden second content of the file.

Links are symbolic links and the junctions of Windows. The functions do not follow one at the end of a path unless they are
told to (LNV_FS_FOLLOW_LINKS); links in the middle of a path are followed as usual. So these functions are no protection
against a path from outside: see lnv_path_normalize and lnv_dir_file_system_create in fs.h.

There is no function that only says whether a file exists: by the time you use the answer it can be wrong. Do what you want
to do, and look at the result.
@stability experimental

```c
#define LNV_FS_MAX_PATH_BYTES 4096u
```

#### `LnvFsFlags`

```c
typedef uint32_t LnvFsFlags;
```

What a function may do; each function says which ones it takes, and refuses the others.

```c
#define LNV_FS_FOLLOW_LINKS 0x1u   /* if the path itself is a link, use what it leads to */
#define LNV_FS_REPLACE      0x2u   /* replace an existing file; without it LNV_ERR_ALREADY_EXISTS. Never replaces a folder */
#define LNV_FS_PARENTS      0x4u   /* also create the missing folders above; it is fine if the folder exists */
#define LNV_FS_PRIVATE      0x8u   /* what is created is for this user only (folders 0700, files 0600); no effect on Windows */
```

#### `LnvFileType`

```c
typedef uint32_t LnvFileType;
```

```c
#define LNV_FILE_TYPE_FILE   1u
#define LNV_FILE_TYPE_FOLDER 2u
#define LNV_FILE_TYPE_LINK   3u   /* symbolic link or Windows junction */
#define LNV_FILE_TYPE_OTHER  4u   /* device, pipe, socket */
```

#### `LnvFileAttributes`

```c
typedef uint32_t LnvFileAttributes;
```

```c
#define LNV_FILE_ATTR_READ_ONLY 0x1u   /* Windows: the read-only attribute of a file; elsewhere: nobody has write permission.
```

```c
#define LNV_FILE_ATTR_HIDDEN    0x2u   /* Windows: the hidden attribute; elsewhere: the name starts with '.'; macOS: also the hidden flag */
#define LNV_FILE_ATTR_HAS_ID    0x4u   /* `id` is known; on Windows some network folders have none, and files that this program may not open */
```

#### `LnvFileId`

```c
typedef struct LnvFileId {
    uint64_t volume;
    uint64_t file[2];
} LnvFileId;
```

Two paths with the same id lead to the same file, for as long as the file exists.

#### `LnvFileInfo`

```c
typedef struct LnvFileInfo {
    uint32_t size;               /* = sizeof(LnvFileInfo); not the size of the file */
    LnvFileType type;
    LnvFileAttributes attributes;
    uint64_t byte_size;          /* of the contents; 0 for everything but files */
    int64_t modified_ns;         /* nanoseconds since 1970-01-01 00:00 UTC, limited to what int64_t holds (1677..2262) */
    LnvFileId id;
} LnvFileInfo;
```

#### `lnv_file_info_default`

```c
LNV_INLINE LnvFileInfo lnv_file_info_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvFileInfo with `size` set. @stability experimental

#### `lnv_fs_stat`

```c
LNV_API LnvResult lnv_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info);
```

What the system knows about a file or folder.
@thread any-thread (blocks)
@param flags LNV_FS_FOLLOW_LINKS or 0. With 0 a link is reported as LNV_FILE_TYPE_LINK.
@param info  `size` must be set. On failure everything else is 0.
@return LNV_OK, LNV_ERR_NOT_FOUND (also: a link that leads nowhere, with LNV_FS_FOLLOW_LINKS), LNV_ERR_ACCESS_DENIED,
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (path too long), LNV_ERR_IO.
@ownership Borrows `path`; writes caller-owned `*info`.
@stability experimental

#### `LnvDir`

```c
typedef struct LnvDir LnvDir;
```

#### `LnvDirEntry`

```c
typedef struct LnvDirEntry {
    const char *name;      /* without the folder; valid until the next call for this LnvDir; NULL at the end */
    size_t name_len;
    LnvFileType type;      /* a link is LNV_FILE_TYPE_LINK, whatever it leads to. 0 (rare, never on Windows): the system did not
                            * say, and may not be asked; lnv_dir_entry_info tells why */
} LnvDirEntry;
```

#### `lnv_dir_open`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);
```

Open a folder to list what is directly inside it. The memory does not depend on the size of the folder: one allocation,
about 64 KiB on Windows, less elsewhere.
Pass LNV_FS_FOLLOW_LINKS for a folder the user chose (it is often a link), and 0 for the folders found inside: then
links cannot lead in circles.
@thread any-thread (blocks); the LnvDir belongs to one thread at a time
@param allocator NULL = default allocator.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (not a folder, or a link without LNV_FS_FOLLOW_LINKS),
        LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program has the folder for itself; Windows), LNV_ERR_INVALID_ARGUMENT,
        LNV_ERR_LIMIT_EXCEEDED (path too long, too many open files), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@ownership Caller owns *out_dir; release it with lnv_dir_close. `allocator` must outlive it.
@stability experimental

#### `lnv_dir_next`

```c
LNV_API LnvResult lnv_dir_next(LnvDir *dir, LnvDirEntry *entry);
```

The next entry, in no particular order, without "." and "..". At the end returns LNV_OK with entry->name == NULL.
Entries that are created or deleted meanwhile may or may not appear.
@thread as the LnvDir (blocks)
@return LNV_OK, LNV_ERR_IO, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT.
@ownership `entry->name` is borrowed from `dir`.
@stability experimental

#### `lnv_dir_entry_info`

```c
LNV_API LnvResult lnv_dir_entry_info(LnvDir *dir, LnvFileInfo *info);
```

Size, time and the rest for the entry lnv_dir_next has just returned, without following links.
Windows: comes with the listing and costs nothing, but can be a little out of date for a file that is being written;
lnv_fs_stat is exact. Elsewhere: one system call.
@thread as the LnvDir (blocks)
@param info `size` must be set. On failure everything else is 0.
@return LNV_OK, LNV_ERR_NOT_FOUND (deleted meanwhile), LNV_ERR_PRECONDITION (no current entry),
        LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO.
@ownership Writes caller-owned `*info`.
@stability experimental

#### `lnv_dir_skipped`

```c
LNV_API uint64_t lnv_dir_skipped(const LnvDir *dir);
```

Entries left out so far because their names are not valid Unicode. @thread as the LnvDir @ownership Borrows `dir`. @return Count; 0 for NULL. @stability experimental

#### `lnv_dir_close`

```c
LNV_API void lnv_dir_close(LnvDir *dir);
```

Accepts NULL. @thread as the LnvDir @ownership Consumes `dir`. @return None. @stability experimental

#### `lnv_fs_make_dir`

```c
LNV_API LnvResult lnv_fs_make_dir(const char *path, LnvFsFlags flags);
```

Create a folder. LNV_FS_PARENTS also makes those above that are missing; they stay if a later one cannot be made.
"a/b/../c" then makes "a/b" too, except on Windows, where "b/.." is taken out of the text first.
@thread any-thread (blocks)
@param flags LNV_FS_PARENTS, LNV_FS_PRIVATE.
@return LNV_OK, LNV_ERR_ALREADY_EXISTS (without LNV_FS_PARENTS; with it, if something that is not a folder is in the
        way), LNV_ERR_NOT_FOUND (the folder above is missing), LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE,
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
@ownership Borrows `path`.
@stability experimental

#### `lnv_fs_rename`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags);
```

Rename or move a file, a folder with everything in it, or a link (not what it leads to). One step: nobody sees half of it.
Works within one volume. Between volumes it returns LNV_ERR_UNSUPPORTED and does nothing: copy, then delete.
Changing only upper and lower case works. Windows: a folder cannot be renamed while a file in it is open
(LNV_ERR_ACCESS_DENIED). If `to` is the name that it has already, written in another way, nothing changes: LNV_OK. If `from`
and `to` are two names of one file (hard links), it can return LNV_OK and leave both.
@thread any-thread (blocks)
@param flags LNV_FS_REPLACE: replace an existing file or link (the link itself, not what it leads to). A folder is never
             replaced, and never replaces anything; a link to a folder is a link.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY (Windows: in use by
        another program; elsewhere: a volume is mounted there, or the path ends with "." or ".."), LNV_ERR_ACCESS_DENIED,
        LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: a folder into itself; Windows says LNV_ERR_ACCESS_DENIED if that
        is further down than directly in it), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
@ownership Borrows both paths.
@stability experimental

#### `lnv_fs_remove`

```c
LNV_API LnvResult lnv_fs_remove(const char *path);
```

Delete a file, a link (not what it leads to) or an empty folder, for good: it does not go to the trash.
@thread any-thread (blocks)
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (the folder is not empty), LNV_ERR_BUSY (Windows: in use by
        another program; elsewhere: a volume is mounted there), LNV_ERR_ACCESS_DENIED (Windows: also a read-only file),
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
@ownership Borrows `path`.
@stability experimental

#### `LnvFsProgressFn`

```c
typedef bool (*LnvFsProgressFn)(void *user, uint64_t done, uint64_t total);
```

Called on the thread of the caller. `done` and `total` are what the function says; `total` is 0 if nobody knows. @return true to go on, false to cancel.

#### `LnvFileCopyDesc`

```c
typedef struct LnvFileCopyDesc {
    uint32_t size;               /* = sizeof(LnvFileCopyDesc) */
    LnvFsFlags flags;            /* LNV_FS_REPLACE; LNV_FS_FOLLOW_LINKS: copy what `from` leads to */
    LnvFsProgressFn progress;    /* optional; in bytes. At least once per 4 MiB that are copied, and once at the end, when `done` is
                                  * `total`: if the file system makes a clone, or passes over a large hole, that is one step */
    void *user;
} LnvFileCopyDesc;
```

#### `lnv_file_copy_desc_default`

```c
LNV_INLINE LnvFileCopyDesc lnv_file_copy_desc_default(void)
;
```

@thread any-thread @ownership None. @return Defaults: no flags, no callback.

#### `lnv_fs_copy_file`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc);
```

Copy one file: the contents, the time of the last change and the permissions. Elsewhere than on Windows without those that the
umask of the process takes away; and unlike `cp`, the group and everybody get only what both had if the copy is in another
group than `from`, or, on Linux and Android, only what everybody in the access list of `from` may: the list is not copied.
Windows: also the attributes and the extra streams, such as the mark of a downloaded file; macOS: also the extended attributes,
but a copy of a locked file is not locked; as far as the file system of `to` has them. Lets the file system copy where it can.
The copy gets its name when it is complete, so there is never half a file, and nothing is left after a failure or a
cancellation. A file <name>.tmp.* can be left after a crash, and on Windows if another program, such as a virus scanner, keeps
the new file open for longer than about 80 ms. A copy that replaces a file is on the disk by then; others get there
when the system writes them, so after a power cut a new copy can be missing or empty: keep the original until you can check.
What is added to `from` after the start is not copied.
@thread any-thread (blocks)
@param to   The new file. If it is a link, LNV_FS_REPLACE replaces the link itself.
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_CANCELLED, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (`from` is a folder or a device, or a link without
        LNV_FS_FOLLOW_LINKS; or with LNV_FS_REPLACE: both are the same file), LNV_ERR_ALREADY_EXISTS (with LNV_FS_REPLACE: a
        folder or a device has this name), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also if a read-only file would
        be replaced), LNV_ERR_BUSY (`from` got shorter meanwhile; Windows: also if another program does not let it be read,
        or the other file be replaced), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
@ownership Borrows all arguments for the call.
@stability experimental

```c
#define LNV_FS_MAX_TREE_DEPTH 128u
```

#### `lnv_fs_remove_tree`

```c
LNV_API LnvResult lnv_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user);
```

Delete a folder with everything in it, for folders of the application: caches, temporary files. Nothing goes to the trash.
Never follows a link, not even one that takes the place of a folder meanwhile: links are deleted, and what they lead to stays.
Does not go into another volume that is mounted there either, nor if `path` is one itself (LNV_ERR_BUSY). On Linux and Android
another folder of the same volume that is mounted there (a bind mount) counts as one, unless neither the kernel (statx, 5.8) nor
/proc says where a mount begins; on macOS and iOS it is not told apart.
Also deletes read-only files. Elsewhere than on Windows the contents of a folder can only be deleted if this user may write to
that folder: its permissions are not changed.
Deletes as much as it can. What cannot be deleted stays, a folder that cannot be opened with everything in it, and so do the
folders above it; then the first error is returned, never LNV_OK. A folder that somebody moves elsewhere while it is being
emptied is emptied all the same: to move it out does not save what is in it. Windows: some file systems, and old versions of
the system, can only mark for deletion what a program has open. Then `path` keeps its name until that program closes it, although
this returns LNV_OK; and for what is open in it like that the error is LNV_ERR_ACCESS_DENIED.
Folders deeper than LNV_FS_MAX_TREE_DEPTH stay. For those: call this for a folder further down first, then again for `path`. If
the path of that one is too long, move it up with lnv_fs_rename() before.
@thread any-thread (blocks)
@param path     Refused, LNV_ERR_INVALID_ARGUMENT, before anything is looked at: "", a root ("/", "C:/", "//server/share"), and
                every path that ends with "." or "..", such as "a/.."; what that would mean is not worked out.
@param progress Optional. After every deleted entry, `done` is how many there were; `total` is 0. To stop after the last one
                is no cancellation: nothing is left.
@return LNV_OK (nothing is left), else LNV_ERR_CANCELLED, or else the first error: LNV_ERR_NOT_FOUND (there is no such
        folder), LNV_ERR_PRECONDITION (it is not a folder), LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (Windows: another program has something
        open and does not let it be deleted; elsewhere: another volume is mounted on this folder or on one in it; all systems:
        others keep putting something into a folder, and after 64 times through it this gives up), LNV_ERR_INVALID_ARGUMENT,
        LNV_ERR_LIMIT_EXCEEDED (more than LNV_FS_MAX_TREE_DEPTH folders in one another, this one included),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@ownership Borrows all arguments for the call.
@stability experimental

#### `lnv_fs_write_all`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags);
```

Save a whole file. The data goes to a temporary file in the same folder, is flushed to the disk, and then takes the
place of `path` in one step: after a crash or a power cut there is either the old file or the new one.
Whoever reads `path` meanwhile never gets a part of it. On Windows, though, who opens it at that very moment can, very rarely, be
told that there is no such file or that access is denied; a moment later it is there.
The new file keeps the permissions of the one it replaces, on Linux and Android with its POSIX access list (not on macOS),
and its owner and group if this user may give files to them. What cannot be kept is left out, so that nobody else may do
more than before. Two cases where that is not certain: lists of NFSv4, of which only the permissions can be seen here, and
folders of macOS that give each new file a list. On Windows the new file gets the permissions of the folder.
@thread any-thread (blocks)
@param data  May be NULL if `size` is 0.
@param flags LNV_FS_REPLACE: replace an existing file. LNV_FS_FOLLOW_LINKS: if `path` is a link, save to the file it
             leads to and keep the link; without it the link itself is replaced. Pass both for documents of the user.
             LNV_FS_PRIVATE: for passwords, tokens and the like. Only for a new file, and not on Windows: what
             replaces a file gets permissions as above.
@return LNV_OK, LNV_ERR_ALREADY_EXISTS (also: a folder or a device has this name, or `path` leads to a link that cannot
        be followed), LNV_ERR_NOT_FOUND (the folder is missing), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also a
        read-only file), LNV_ERR_BUSY (Windows), LNV_ERR_UNSUPPORTED (Windows: a link on a network folder that does not
        say where links lead, such as a folder of WSL), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
        On failure the old file is unchanged and nothing is left behind (after a crash a file <name>.tmp.* can be).
@ownership Borrows `path` and `data`.
@stability experimental

#### `lnv_fs_disk_space`

```c
LNV_API LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total);
```

Space on the volume of an existing file or folder. If the path is a link, on the volume of what it leads to.
@thread any-thread (blocks)
@param out_available Bytes this user can still write. macOS can free more than this when it is needed.
@param out_total     Optional. Both are 0 after a failure.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
@ownership Writes caller-owned outputs.
@stability experimental

#### `lnv_fs_current_dir`

```c
LNV_API LnvResult lnv_fs_current_dir(LnvStrBuf *out);
```

The current folder, absolute, with '/'. To make a path from the command line absolute: this, then lnv_file_path_append,
then lnv_file_path_normalize.
@thread any-thread
@param out Is replaced; empty after a failure.
@return LNV_OK, LNV_ERR_NOT_FOUND (it was deleted), LNV_ERR_INVALID_DATA (its name is not valid Unicode),
        LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@ownership Writes `out`.
@stability experimental

## `lunivect/core/fs.h`

Lunivect Core - file system abstraction and path safety.
SPDX-License-Identifier: MIT

Paths are UTF-8 with '/' separators. Resource paths (res://) are relative paths that are
normalized and must never escape their root (docs/security/01-threat-model.md T3, T8).
LnvFileSystem opens files whose names are known: it has no list of what is in a folder, and no times. For files on the
disk use files.h (lnv_fs_stat, lnv_dir_open).
@stability stable

```c
#define LNV_PATH_MAX_BYTES 1024u
#define LNV_PATH_MAX_SEGMENTS 128u
```

#### `lnv_path_normalize`

```c
LNV_API LnvResult lnv_path_normalize(const char *path, size_t len, char *out, size_t out_cap, size_t *out_len);
```

Normalize an untrusted relative path:
 - removes "." and empty segments, resolves ".." (escaping above the root is rejected);
 - rejects absolute paths, drive letters, backslashes, control characters, the characters
   : * ? " < > |, segments ending in '.' or ' ', Windows device names (CON, NUL, COM1, ...),
   invalid UTF-8, and inputs longer than LNV_PATH_MAX_BYTES or LNV_PATH_MAX_SEGMENTS.
The output is never longer than the input, never starts with '/', and contains no "..".
This is a check for names from outside; lnv_file_path_normalize (file_path.h) only gives any path one spelling.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (malformed), LNV_ERR_ACCESS_DENIED (escapes root),
        LNV_ERR_LIMIT_EXCEEDED (too long, or out_cap too small).
@thread any-thread
@ownership Borrows `path`; writes caller-owned `out` and `*out_len`.

#### `lnv_res_uri_to_path`

```c
LNV_API LnvResult lnv_res_uri_to_path(const char *uri, size_t len, char *out, size_t out_cap, size_t *out_len);
```

Parse "res://<relative path>" into a normalized relative path (same rules as above). @thread any-thread @ownership Borrows `uri`; writes caller-owned `out` and `*out_len`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED, or LNV_ERR_LIMIT_EXCEEDED.

#### `LnvFile`

```c
typedef struct LnvFile LnvFile;
```

---- File system interface ----------------------------------------------------------

#### `LnvFileSystem`

```c
typedef struct LnvFileSystem {
    uint32_t size; /* = sizeof(LnvFileSystem) (RFC-0021 §3.2) */
    LnvResult (*open_read)(void *user, const char *path, LnvFile **out_file);
    LnvResult (*read)(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read);
    LnvResult (*file_size)(void *user, LnvFile *file, uint64_t *out_size);
    void (*close)(void *user, LnvFile *file);
    void *user;
    /* Optional, both NULL when unsupported. Map the whole open file read-only; the mapping
     * stays valid after close() until unmap(). An empty file yields *out_data == NULL. */
    LnvResult (*map)(void *user, LnvFile *file, const void **out_data, uint64_t *out_size);
    void (*unmap)(void *user, const void *data, uint64_t size);
    /* Optional, NULL when unsupported (forward-only stream). Seeks an open file handle to an
     * absolute byte offset in [0, file_size]. Returns LNV_ERR_INVALID_ARGUMENT if offset > size
     * without changing the current position. */
    LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset);
} LnvFileSystem;
```

#### `lnv_file_system_init`

```c
LNV_INLINE LnvFileSystem lnv_file_system_init(void)
;
```

#### `lnv_native_file_system`

```c
LNV_API const LnvFileSystem *lnv_native_file_system(void);
```

Native file system: `path` is a native UTF-8 path (absolute or relative to the CWD). Supports map and seek. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed file system pointer.

#### `lnv_dir_file_system_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_dir_file_system_create(const LnvAllocator *allocator, const char *root,
                                                            LnvFileSystem **out_fs);
```

Create a directory-rooted file system (opaque allocation so `LnvFileSystem` can grow at the tail
in 1.x; RFC-0021 §4.2 class ①). Paths are normalized relative paths inside `root`.
Names are case-sensitive on every platform: on Windows a request whose spelling differs from
the name on disk (case, 8.3 short name, or a link whose resolved path differs from the requested
relative path) fails with LNV_ERR_NOT_FOUND, as it would on Linux and Android. Supports map and
seek.

Symlink / reparse-point rules differ intentionally across platforms (KI-008):
 - POSIX (Linux, macOS, Android): every symlink *below* `root` is rejected with LNV_ERR_NOT_FOUND,
   even when its target stays inside `root` (enforced via Linux `openat2(RESOLVE_BENEATH |
   RESOLVE_NO_SYMLINKS)` or component-wise `openat(..., O_NOFOLLOW)`, plus macOS `F_GETPATH`).
   `root` itself may traverse symlinks (e.g. macOS `/tmp` -> `/private/tmp`).
 - Windows: verified after open via `GetFinalPathNameByHandleW`; reparse points / links inside
   `root` whose resolved final path remains inside `root` and matches the requested relative path
   (including non-redirecting reparse points such as OneDrive placeholder files) are permitted,
   while links that redirect to another name or outside `root` fail with LNV_ERR_NOT_FOUND.
Portable resource trees must not rely on symlinks inside `root`.

Only regular files can be opened: a directory, FIFO, socket or device below `root` gives LNV_ERR_NOT_FOUND, without waiting.
Linux: for a file on which another process has a lease, `open_read` waits until that is given back, at most a minute.

@param allocator Allocator used for the file system object (NULL = default allocator).
@param root Native directory path (UTF-8). Does not check that it exists.
@param out_fs Receives the created `LnvFileSystem *` on success; set to NULL on failure.
@thread any-thread (returned file system is safe for concurrent `open_read`/`read`/`file_size`/`close`)
@ownership Caller owns `*out_fs`; release with `lnv_dir_file_system_destroy`. `allocator` must outlive it.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_dir_file_system_destroy`

```c
LNV_API void lnv_dir_file_system_destroy(LnvFileSystem *fs);
```

Destroy a file system created by `lnv_dir_file_system_create`. Accepts NULL.
Close all `LnvFile` handles and `LnvFileView` mappings opened from `fs` first.
@thread owner-thread (exclusive; no concurrent calls in flight)
@ownership Consumes `fs`.
@return None.

```c
#define LNV_FS_VIEW_MAP 0x1u   /* map the file if the file system supports it, else copy */
```

---- Whole-file views -------------------------------------------------------------------

#### `LnvFileView`

```c
typedef struct LnvFileView {
    const void *data;               /* never NULL on success; NUL-terminated only for copies */
    size_t size;
    const LnvFileSystem *fs_;
    const LnvAllocator *allocator_;
    bool mapped_;
} LnvFileView;
```

#### `lnv_fs_view_open`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_view_open(const LnvFileSystem *fs, const char *path, uint32_t flags,
                                                  const LnvAllocator *allocator, size_t max_size, LnvFileView *out_view);
```

Open a read-only view of a whole file: a memory mapping with LNV_FS_VIEW_MAP where supported,
otherwise a heap copy from `allocator` (NULL = default).
Mapping caveat: if another process truncates a mapped file, touching the view faults (SIGBUS,
EXCEPTION_IN_PAGE_ERROR). Map only files the application controls, such as installed resources;
read user documents and shared locations without LNV_FS_VIEW_MAP.
@param max_size Files larger than this fail with LNV_ERR_LIMIT_EXCEEDED.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@ownership Release with lnv_fs_view_close; `fs` must outlive the view.
@thread any-thread (if `fs` is thread-safe; returned view is single-threaded)

#### `lnv_fs_view_close`

```c
LNV_API void lnv_fs_view_close(LnvFileView *view);
```

Release a view; resets it to empty. Accepts a zeroed view. @thread owner-thread @ownership Releases storage or mapping owned by `view`. @return None.

#### `lnv_fs_read_all`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_read_all(const LnvFileSystem *fs, const char *path, const LnvAllocator *allocator,
                                                 size_t max_size, void **out_data, size_t *out_size);
```

Read a whole file. The buffer is allocated from `allocator` with one extra NUL byte
(not counted in *out_size); free it with lnv_free(allocator, data, size + 1, 1).
A file of this computer, by its path: `lnv_fs_read_all(lnv_native_file_system(), path, ...)`. NULL is not taken for it, so
that a program that forgets the folder that it has to stay in does not read from everywhere. lnv_fs_write_all takes a path.
@param max_size Files larger than this fail with LNV_ERR_LIMIT_EXCEEDED.
@thread any-thread (if `fs` and `allocator` are thread-safe)
@ownership Caller owns `*out_data`; free with `lnv_free(allocator, data, size + 1, 1)`.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_IO, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_INVALID_ARGUMENT.

## `lunivect/core/job.h`

Lunivect Core - jobs: a small executor interface the host can replace, a default
worker-thread pool and an inline (single-thread) executor.
SPDX-License-Identifier: MIT

Design (docs/architecture/06-core.md §8, 08-threading.md):
 - A job lives in caller-owned storage (LnvJob), so submitting never allocates and never
   fails for lack of queue space.
 - Completion is tracked with an LnvJobGroup counter, not per-job handles.
 - An executor is a plain function table. Hosts with their own task system implement
   `submit` by scheduling a task that calls lnv_job_run(job).
 - Nothing in Lunivect requires worker threads: with the inline executor every job runs
   on the submitting thread (Embedded mode default).
@stability stable

#### `LnvJobPriority`

```c
typedef uint32_t LnvJobPriority;
```

```c
#define LNV_JOB_PRIORITY_HIGH 0u     /* e.g. work the next frame waits for */
#define LNV_JOB_PRIORITY_NORMAL 1u
#define LNV_JOB_PRIORITY_LOW 2u      /* e.g. prefetching; may starve while higher work is queued */
#define LNV_JOB_PRIORITY_COUNT 3u
```

#### `LnvJobFn`

```c
typedef void (*LnvJobFn)(void *user);
```

#### `LnvJobGroup`

```c
typedef struct LnvJobGroup {
    LnvAtomicU32 pending_;     /* jobs submitted and not yet finished */
    LnvAtomicU32 finishing_;   /* jobs between "fn returned" and "done touching the group" */
    LnvAtomicU32 waiters_;
    LnvMutex mutex_;
    LnvCondVar cond_;
} LnvJobGroup;
```

Completion counter for a set of jobs, in caller storage. Initialize with lnv_job_group_init;
a group can be reused for any number of submit/wait rounds.

#### `LnvJob`

```c
typedef struct LnvJob {
    LnvJobFn fn;
    void *user;
    LnvJobPriority priority;
    LnvJobGroup *group;        /* set by lnv_job_submit; NULL = nobody waits for this job */
    struct LnvJob *next_;      /* reserved for the executor (intrusive queue link) */
} LnvJob;
```

One unit of work in caller-owned storage. Set `fn`, `user` and `priority` (lnv_job_make);
lnv_job_submit sets `group`. The record must stay valid until its function starts; Lunivect
does not touch it afterwards, so `fn` may release or reuse it.

#### `lnv_job_make`

```c
LNV_INLINE LnvJob lnv_job_make(LnvJobFn fn, void *user, LnvJobPriority priority)
;
```

#### `LnvJobExecutor`

```c
typedef struct LnvJobExecutor {
    uint32_t size; /* = sizeof(LnvJobExecutor) (RFC-0021 §3.2) */
    LnvResult (*submit)(void *self, LnvJob *jobs, size_t count);
    bool (*help)(void *self);
    uint32_t concurrency;
    void *self;
} LnvJobExecutor;
```

Executor interface. Implementations:
 - `submit` takes `count` jobs stored contiguously at `jobs`, all or nothing: on LNV_OK it must
   eventually call lnv_job_run on each job exactly once (on any thread, in any order, possibly
   before submit returns); on failure it must not run any of them.
 - `help` (optional, may be NULL) runs at most one queued job on the calling thread and
   returns true if it ran one. Waiting threads use it instead of sleeping.
 - `concurrency` is the number of threads that may run jobs at the same time (>= 1).
@thread any-thread for all members

#### `lnv_job_executor_init`

```c
LNV_INLINE LnvJobExecutor lnv_job_executor_init(void)
;
```

#### `lnv_job_group_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_job_group_init(LnvJobGroup *group);
```

@thread any-thread @ownership Initializes caller-owned `group`. @return LNV_OK or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_job_group_destroy`

```c
LNV_API void lnv_job_group_destroy(LnvJobGroup *group);
```

Precondition: no job of this group is pending (wait first). Accepts NULL. @thread any-thread (exclusive) @ownership Releases resources held by `group`. @return None.

#### `lnv_job_group_done`

```c
LNV_API bool lnv_job_group_done(LnvJobGroup *group);
```

True if every job submitted with this group has finished. @thread any-thread @ownership Borrows `group`. @return true if done, false otherwise.

#### `lnv_job_group_wait`

```c
LNV_API void lnv_job_group_wait(LnvJobGroup *group, const LnvJobExecutor *executor);
```

Block until every job submitted with `group` has finished. While waiting, the calling thread
runs queued jobs through `executor->help` when available.
Must not be called from a job of the same group on an executor without `help` and with
concurrency 1 (it would wait for itself). The UI thread should not block here (08-threading §1).
@thread any-thread
@ownership Borrows `group` and `executor`.
@return None.

#### `lnv_job_submit`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_job_submit(const LnvJobExecutor *executor, LnvJobGroup *group, LnvJob *jobs, size_t count);
```

Submit `count` jobs stored contiguously at `jobs` and attach them to `group` (may be NULL).
@ownership Borrows `executor`, `group`, and `jobs` (caller keeps each `LnvJob` valid until its `fn` starts).
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT; otherwise the executor's error, in which case no job runs
        and the group is unchanged.
@thread any-thread

#### `lnv_job_run`

```c
LNV_API void lnv_job_run(LnvJob *job);
```

For executor implementations: run `job` and signal its group. Call exactly once per job. @thread any-thread @ownership Consumes `job`. @return None.

#### `lnv_job_inline_executor`

```c
LNV_API const LnvJobExecutor *lnv_job_inline_executor(void);
```

Executor that runs each job inside submit, in order, on the calling thread. Concurrency 1. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed executor pointer.

#### `LnvJobPool`

```c
typedef struct LnvJobPool LnvJobPool;
```

---- Default executor: a fixed pool of worker threads ----------------------------------

#### `LnvJobPoolDesc`

```c
typedef struct LnvJobPoolDesc {
    uint32_t size;                    /* = sizeof(LnvJobPoolDesc) */
    const LnvAllocator *allocator;    /* NULL = default allocator; borrowed, must outlive the pool */
    uint32_t thread_count;            /* 0 = lnv_job_pool_default_thread_count() */
    LnvThreadPriority priority;       /* hint applied to each worker (best effort); default LOW */
    const char *name;                 /* worker debug-name prefix; NULL = "lnv-worker" */
} LnvJobPoolDesc;
```

#### `lnv_job_pool_desc_default`

```c
LNV_INLINE LnvJobPoolDesc lnv_job_pool_desc_default(void)
;
```

```c
#define LNV_JOB_POOL_MAX_THREADS 256u
```

Upper bound on worker threads per pool.

#### `lnv_job_pool_default_thread_count`

```c
LNV_API uint32_t lnv_job_pool_default_thread_count(void);
```

min(physical cores - 1, 4), at least 1 (08-threading.md §6). Uses logical cores if physical is unknown. @thread any-thread @ownership None. @return Default worker thread count (>= 1).

#### `lnv_job_pool_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_job_pool_create(const LnvJobPoolDesc *desc, LnvJobPool **out_pool);
```

Start a worker pool.
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (thread_count > LNV_JOB_POOL_MAX_THREADS),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (threads could not be started).
@ownership Caller owns the pool; destroy with lnv_job_pool_destroy.
@thread any-thread

#### `lnv_job_pool_destroy`

```c
LNV_API void lnv_job_pool_destroy(LnvJobPool *pool);
```

Run every job still queued (including jobs those jobs submit), then stop and join the workers.
Precondition: no thread outside the pool submits concurrently. Accepts NULL.
@thread owner-thread (exclusive)
@ownership Consumes `pool`.
@return None.

#### `lnv_job_pool_executor`

```c
LNV_API const LnvJobExecutor *lnv_job_pool_executor(LnvJobPool *pool);
```

The pool's executor; valid until the pool is destroyed. @thread any-thread @ownership Borrowed from `pool`. @return Borrowed executor pointer.

#### `LnvJobRangeFn`

```c
typedef void (*LnvJobRangeFn)(void *user, size_t begin, size_t end);
```

---- Parallel loop -----------------------------------------------------------------------

#### `lnv_job_parallel_for`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_job_parallel_for(const LnvJobExecutor *executor, size_t count, size_t grain,
                                                      LnvJobRangeFn fn, void *user);
```

Call fn(user, begin, end) over disjoint ranges covering [0, count), each at most `grain` long
(0 = choose automatically), using the executor's threads and the calling thread, and return when
all ranges are done. Uses at most LNV_JOB_PARALLEL_MAX_JOBS job records on the stack.
If the executor rejects the jobs (or the group cannot be created), the calling thread processes
every range itself.
@ownership Borrows `executor` and `user`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@thread any-thread (blocks)

```c
#define LNV_JOB_PARALLEL_MAX_JOBS 64u
```

## `lunivect/core/json.h`

Lunivect Core - reading and writing JSON (RFC 8259; design: RFC-0039 section 3).
SPDX-License-Identifier: MIT

Reading gives a tree that never changes and can be used from several threads at once. Writing goes straight into a
string buffer or a callback, without a tree.
@stability experimental

#### `LnvJsonDoc`

```c
typedef struct LnvJsonDoc LnvJsonDoc;       /* a parsed document; never changes */
```

#### `LnvJsonValue`

```c
typedef struct LnvJsonValue LnvJsonValue;   /* a value inside a document; lives as long as the document */
```

#### `LnvJsonType`

```c
typedef uint32_t LnvJsonType;
```

```c
#define LNV_JSON_NONE    0u   /* there is no value (NULL was passed) */
#define LNV_JSON_NULL    1u
#define LNV_JSON_BOOL    2u
#define LNV_JSON_INTEGER 3u   /* written without fraction and exponent, and int64_t or uint64_t holds it */
#define LNV_JSON_DOUBLE  4u   /* every other number, also -0 */
#define LNV_JSON_STRING  5u
#define LNV_JSON_ARRAY   6u
#define LNV_JSON_OBJECT  7u
```

#### `LnvJsonParseFlags`

```c
typedef uint32_t LnvJsonParseFlags;
```

```c
#define LNV_JSON_ALLOW_COMMENTS        0x1u   /* line comments and block comments, as in C */
#define LNV_JSON_ALLOW_TRAILING_COMMAS 0x2u   /* one comma after the last item of an array or object */
#define LNV_JSON_REJECT_DUPLICATE_KEYS 0x4u   /* the same key twice in one object is an error */
```

```c
#define LNV_JSON_DEFAULT_MAX_BYTES  (16u * 1024u * 1024u)
#define LNV_JSON_DEFAULT_MAX_DEPTH  64u
#define LNV_JSON_DEFAULT_MAX_VALUES (1024u * 1024u)
```

```c
#define LNV_JSON_LIMIT_BYTES  (1024u * 1024u * 1024u)
#define LNV_JSON_LIMIT_DEPTH  1024u
#define LNV_JSON_LIMIT_VALUES (64u * 1024u * 1024u)
```

What the fields of LnvJsonParseDesc may be raised to.

#### `LnvJsonParseDesc`

```c
typedef struct LnvJsonParseDesc {
    uint32_t size;             /* = sizeof(LnvJsonParseDesc) */
    LnvJsonParseFlags flags;
    size_t max_bytes;          /* 0 = LNV_JSON_DEFAULT_MAX_BYTES */
    uint32_t max_depth;        /* 0 = LNV_JSON_DEFAULT_MAX_DEPTH; [[1]] has depth 2 */
    uint32_t max_values;       /* 0 = LNV_JSON_DEFAULT_MAX_VALUES; every value and every key counts as one */
} LnvJsonParseDesc;
```

#### `lnv_json_parse_desc_default`

```c
LNV_INLINE LnvJsonParseDesc lnv_json_parse_desc_default(void)
;
```

@thread any-thread @ownership None. @return Defaults: strict JSON, default limits. @stability experimental

#### `LnvJsonError`

```c
typedef struct LnvJsonError {
    uint32_t line, column;     /* from 1; the column counts code points. 0 when the error has no place */
    size_t offset;             /* bytes from the start of the text */
    const char *message;       /* English, static storage; "" when there is no error */
} LnvJsonError;
```

#### `lnv_json_parse`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_json_parse(const LnvAllocator *allocator, const char *text, size_t len,
                                                const LnvJsonParseDesc *desc, LnvJsonDoc **out_doc, LnvJsonError *out_error);
```

Parse a complete JSON text (RFC 8259) into a document. A UTF-8 byte order mark at the start is skipped.
The document is one block of memory, whose size is known before it is allocated: at most
64 + 16 * (values + keys) + len bytes. LNV_JSON_REJECT_DUPLICATE_KEYS needs more for a moment, if an object has
more than 32 members.
Does not recurse: a deep document cannot overflow the stack.
Rejected besides wrong syntax: invalid UTF-8, a \u escape that is half of a surrogate pair, control characters
inside strings.
The limits are checked first: a text that is over a limit and also has wrong syntax gives LNV_ERR_LIMIT_EXCEEDED.
@thread any-thread
@param allocator  NULL = default allocator. Must outlive the document.
@param text       Not kept after the call; need not end with NUL.
@param len        Bytes of `text`.
@param desc       NULL = defaults.
@param out_doc    Receives the document; NULL on failure.
@param out_error  Optional; where and why it failed.
@return LNV_OK, LNV_ERR_PARSE (not valid JSON), LNV_ERR_INVALID_DATA (duplicate key, with
        LNV_JSON_REJECT_DUPLICATE_KEYS), LNV_ERR_LIMIT_EXCEEDED (a limit of `desc`; or a number outside the range of
        double or longer than 127 characters), LNV_ERR_INVALID_ARGUMENT (also: unknown flags, a limit above
        LNV_JSON_LIMIT_*), LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns *out_doc; release it with lnv_json_doc_destroy.
@since 0.1
@stability experimental

#### `lnv_json_doc_destroy`

```c
LNV_API void lnv_json_doc_destroy(LnvJsonDoc *doc);
```

Destroy a document and all its values. Accepts NULL. @thread any-thread (no other call may be using it) @ownership Consumes `doc`. @return None. @stability experimental

#### `lnv_json_root`

```c
LNV_API const LnvJsonValue *lnv_json_root(const LnvJsonDoc *doc);
```

@thread any-thread @ownership Borrowed from `doc`. @return The outermost value; NULL for NULL. @stability experimental

#### `lnv_json_type`

```c
LNV_API LnvJsonType lnv_json_type(const LnvJsonValue *value);
```

@thread any-thread @ownership Borrows `value`. @return The type; LNV_JSON_NONE for NULL. @stability experimental

#### `lnv_json_count`

```c
LNV_API uint32_t lnv_json_count(const LnvJsonValue *value);
```

@thread any-thread @ownership Borrows `value`. @return Items of an array or members of an object; 0 for anything else and for NULL. @stability experimental

#### `lnv_json_at`

```c
LNV_API const LnvJsonValue *lnv_json_at(const LnvJsonValue *value, uint32_t index);
```

Item `index` of an array, or the value of member `index` of an object, in the order of the text. Constant time. @thread any-thread @ownership Borrowed from the document. @return NULL if there is none. @stability experimental

#### `lnv_json_key_at`

```c
LNV_API LnvStr lnv_json_key_at(const LnvJsonValue *object, uint32_t index);
```

Key of member `index` of an object, NUL-terminated. Constant time. @thread any-thread @ownership Borrowed from the document. @return An empty view if there is none. @stability experimental

#### `lnv_json_find`

```c
LNV_API const LnvJsonValue *lnv_json_find(const LnvJsonValue *object, const char *key);
```

Value of a member of an object. If a key occurs more than once, the last one counts (as in JavaScript).
Compares with every key: to look up many keys in a large object, go through it once with lnv_json_at.
@thread any-thread
@ownership Borrows `key`; the result is borrowed from the document.
@return NULL if there is no such key, or `object` is NULL or not an object.
@stability experimental

#### `lnv_json_get_bool`

```c
LNV_API LnvResult lnv_json_get_bool(const LnvJsonValue *value, bool *out);
```

@thread any-thread @ownership Writes `*out`. @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT. @stability experimental

#### `lnv_json_get_i64`

```c
LNV_API LnvResult lnv_json_get_i64(const LnvJsonValue *value, int64_t *out);
```

Exact or an error, never rounded. A number written with a fraction or exponent is accepted if it is a whole number of
at most 2^53 (1.0, 1e3).
@thread any-thread
@ownership Writes `*out`.
@return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type, or not a whole number),
        LNV_ERR_OVERFLOW (does not fit, or above 2^53 with a fraction or exponent), LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_json_get_u64`

```c
LNV_API LnvResult lnv_json_get_u64(const LnvJsonValue *value, uint64_t *out);
```

Like lnv_json_get_i64; a negative number is LNV_ERR_OVERFLOW. @thread any-thread @ownership Writes `*out`. @return As lnv_json_get_i64. @stability experimental

#### `lnv_json_get_f64`

```c
LNV_API LnvResult lnv_json_get_f64(const LnvJsonValue *value, double *out);
```

The double nearest to what is written. Read integers above 2^53 with lnv_json_get_i64 or lnv_json_get_u64 to keep
every digit.
@thread any-thread
@ownership Writes `*out`.
@return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_json_get_string`

```c
LNV_API LnvResult lnv_json_get_string(const LnvJsonValue *value, LnvStr *out);
```

The text can contain U+0000 (written \u0000). `out->ptr` is NUL-terminated. @thread any-thread @ownership `*out` is borrowed from the document. @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type), LNV_ERR_INVALID_ARGUMENT. @stability experimental

#### `lnv_json_get_cstr`

```c
LNV_API LnvResult lnv_json_get_cstr(const LnvJsonValue *value, const char **out);
```

For functions that take a C string: a text that contains U+0000 is LNV_ERR_INVALID_DATA instead of being cut off. @thread any-thread @ownership `*out` is borrowed from the document. @return As lnv_json_get_string. @stability experimental

#### `LnvJsonWriteFn`

```c
typedef LnvResult (*LnvJsonWriteFn)(void *user, const char *data, size_t len);
```

Receives pieces of the text, in order. An error stops the writer and comes back from every later call. Must not use the writer. @thread owner-thread (as the writer) @ownership Borrows `data` for the call. @return LNV_OK to go on.

```c
#define LNV_JSON_WRITER_MAX_DEPTH 64u   /* what lnv_json_parse reads by default */
```

#### `LnvJsonWriter`

```c
typedef struct LnvJsonWriter {
    LnvStrBuf *buffer_;
    LnvJsonWriteFn write_;
    void *user_;
    size_t start_;
    uint64_t objects_, filled_;   /* one bit per open level */
    LnvResult result_;
    uint32_t depth_, indent_, state_, used_;
    char chunk_[256];
} LnvJsonWriter;
```

Can live on the stack; nothing has to be released. All fields are private.
Every function returns a result, but the first error is remembered: later calls do nothing and return it again. So it
is enough to look at the result of lnv_json_writer_finish.

#### `lnv_json_writer_init`

```c
LNV_API LnvResult lnv_json_writer_init(LnvJsonWriter *w, LnvStrBuf *out, uint32_t indent);
```

Start writing one JSON value at the end of `out`. If anything fails, lnv_json_writer_finish cuts `out` back to the
length it had here. The text is complete only after lnv_json_writer_finish.
@thread owner-thread (`out` is unsynchronized)
@param indent Spaces per level, 0..8; 0 writes everything on one line without spaces.
@ownership Borrows `out` until lnv_json_writer_finish.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_json_writer_init_callback`

```c
LNV_API LnvResult lnv_json_writer_init_callback(LnvJsonWriter *w, LnvJsonWriteFn write, void *user, uint32_t indent);
```

The same, but the text goes to `write` in pieces. Long strings are passed on without a copy. @thread owner-thread @ownership Borrows `user` until lnv_json_writer_finish. @return LNV_OK or LNV_ERR_INVALID_ARGUMENT. @stability experimental

#### `lnv_json_begin_object`

```c
LNV_API LnvResult lnv_json_begin_object(LnvJsonWriter *w);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_end_object`

```c
LNV_API LnvResult lnv_json_end_object(LnvJsonWriter *w);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_begin_array`

```c
LNV_API LnvResult lnv_json_begin_array(LnvJsonWriter *w);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_end_array`

```c
LNV_API LnvResult lnv_json_end_array(LnvJsonWriter *w);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_key`

```c
LNV_API LnvResult lnv_json_write_key(LnvJsonWriter *w, const char *key);
```

Does not check whether the object already has this key. @thread owner-thread (as the writer) @ownership Borrows `key` for the call. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_key_n`

```c
LNV_API LnvResult lnv_json_write_key_n(LnvJsonWriter *w, LnvStr key);
```

@thread owner-thread (as the writer) @ownership Borrows `key` for the call. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_null`

```c
LNV_API LnvResult lnv_json_write_null(LnvJsonWriter *w);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_bool`

```c
LNV_API LnvResult lnv_json_write_bool(LnvJsonWriter *w, bool v);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_i64`

```c
LNV_API LnvResult lnv_json_write_i64(LnvJsonWriter *w, int64_t v);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_u64`

```c
LNV_API LnvResult lnv_json_write_u64(LnvJsonWriter *w, uint64_t v);
```

@thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_f64`

```c
LNV_API LnvResult lnv_json_write_f64(LnvJsonWriter *w, double v);
```

With 15 digits if that reads back as the same double, otherwise with 16 or 17 (0.1, not 0.10000000000000001). Always with a '.' or an exponent (1.0), so that it is read back as LNV_JSON_DOUBLE. @thread owner-thread (as the writer) @ownership Borrows `w`. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_string`

```c
LNV_API LnvResult lnv_json_write_string(LnvJsonWriter *w, const char *utf8);
```

@thread owner-thread (as the writer) @ownership Borrows `utf8` for the call. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_string_n`

```c
LNV_API LnvResult lnv_json_write_string_n(LnvJsonWriter *w, LnvStr utf8);
```

@thread owner-thread (as the writer) @ownership Borrows `utf8` for the call. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_write_value`

```c
LNV_API LnvResult lnv_json_write_value(LnvJsonWriter *w, const LnvJsonValue *value);
```

Copy a value of a parsed document with everything in it. This is how to change a document: go through it, write the new values, copy the rest. @thread owner-thread (as the writer) @ownership Borrows `value` for the call. @return LNV_OK or the first error, see above. @stability experimental

#### `lnv_json_writer_finish`

```c
LNV_API LnvResult lnv_json_writer_finish(LnvJsonWriter *w);
```

End the text and pass on what is left. The writer is empty afterwards and can be initialized again.
@thread owner-thread
@ownership Stops borrowing what init was given.
@return LNV_OK if a complete value was written; LNV_ERR_PRECONDITION if an object or array is still open or nothing
        was written; otherwise the first error.
@stability experimental

## `lunivect/core/log.h`

Lunivect Core - structured logging.
SPDX-License-Identifier: MIT

Not for real-time threads: formatting happens on the calling thread (see 08-threading.md).
@stability stable

#### `LnvLogLevel`

```c
typedef uint32_t LnvLogLevel;
```

```c
#define LNV_LOG_TRACE 0u
#define LNV_LOG_DEBUG 1u
#define LNV_LOG_INFO 2u
#define LNV_LOG_WARN 3u
#define LNV_LOG_ERROR 4u
#define LNV_LOG_FATAL 5u
#define LNV_LOG_OFF 6u
```

```c
#define LNV_LOG_MAX_MESSAGE 1024u
```

Maximum formatted message length in bytes; longer messages are truncated (flagged).

#### `LnvLogRecord`

```c
typedef struct LnvLogRecord {
    LnvLogLevel level;
    const char *module;     /* e.g. "core", "gpu"; never NULL */
    const char *message;    /* NUL-terminated UTF-8 */
    size_t message_len;
    bool truncated;
    const char *file;       /* may be NULL */
    int32_t line;
    uint64_t thread_id;
    int64_t timestamp_ns;   /* lnv_time_now_ns() */
} LnvLogRecord;
```

#### `LnvLogSink`

```c
typedef struct LnvLogSink {
    uint32_t size; /* = sizeof(LnvLogSink) (RFC-0021 §3.2) */
    void (*write)(void *user, const LnvLogRecord *record);
    void *user;
    LnvLogLevel min_level;   /* records below this level are discarded before formatting */
} LnvLogSink;
```

A sink receives records. Set `size = sizeof(LnvLogSink)` (or use lnv_log_sink_init()).
 `write` must be thread-safe if the sink is shared across threads.

#### `lnv_log_sink_init`

```c
LNV_INLINE LnvLogSink lnv_log_sink_init(void)
;
```

#### `lnv_log_default_sink`

```c
LNV_API const LnvLogSink *lnv_log_default_sink(void);
```

Default sink: writes "[level] module: message" to stderr under a lock; min level WARN in
 release builds, DEBUG in debug builds. On Android it also writes to the log of the system, with the tag "Lunivect":
 `adb logcat -s Lunivect` (nobody can read the stderr of an application there). @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed log sink pointer.

#### `lnv_log_level_name`

```c
LNV_API const char *lnv_log_level_name(LnvLogLevel level);
```

Symbolic name for a log level. @thread any-thread @ownership None. @return Static NUL-terminated string.

#### `lnv_log_write`

```c
LNV_API void lnv_log_write(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                           int32_t line, const char *fmt, ...) LNV_PRINTF_FORMAT(6, 7);
```

Format and emit a log record through `sink`. @thread any-thread (if `sink->write` is thread-safe) @ownership Borrows `sink`, `module`, `file`, and `fmt`. @return None.

#### `lnv_log_writev`

```c
LNV_API void lnv_log_writev(const LnvLogSink *sink, LnvLogLevel level, const char *module, const char *file,
                            int32_t line, const char *fmt, va_list args) LNV_PRINTF_FORMAT(6, 0);
```

Format and emit a log record through `sink` using `va_list`. @thread any-thread (if `sink->write` is thread-safe) @ownership Borrows `sink`, `module`, `file`, and `fmt`; caller owns `args`. @return None.

#### `LnvLogEvent`

```c
typedef struct LnvLogEvent {
    int64_t timestamp_ns;   /* lnv_time_now_ns() at push */
    uint32_t code;          /* meaning defined by the ring's owner */
    LnvLogLevel level;
    int64_t args[3];
} LnvLogEvent;
```

---- Event rings for real-time threads -----------------------------------------------
A real-time thread (audio) must not format, lock or allocate. It owns an LnvLogRing and
pushes fixed-size events (a code plus three integers); a non-real-time thread drains the
ring and formats the events. One ring per producing thread (single producer, single consumer).
Nothing is lost silently: an event that does not fit is counted and the count is reported
on the next drain.

#### `LnvLogRing`

```c
typedef struct LnvLogRing {
    LnvSpscRing ring_;
    LnvAtomicU64 dropped_;
    const char *module;     /* used when flushing to a sink */
} LnvLogRing;
```

#### `lnv_log_ring_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_log_ring_init(LnvLogRing *ring, const LnvAllocator *allocator, size_t capacity, const char *module);
```

Initialize a single-producer single-consumer real-time log event ring.
@param capacity Events; rounded up to a power of two.
@param module   Module name for flushed records; must outlive the ring; NULL = "app".
@thread owner-thread (exclusive during init)
@ownership Initializes caller-owned `ring`; `allocator` and `module` must outlive `ring`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.

#### `lnv_log_ring_destroy`

```c
LNV_API void lnv_log_ring_destroy(LnvLogRing *ring);
```

Release ring storage. @thread owner-thread (exclusive) @ownership Releases storage owned by `ring`. @return None.

#### `lnv_log_ring_push`

```c
LNV_API bool lnv_log_ring_push(LnvLogRing *ring, LnvLogLevel level, uint32_t code, int64_t a0, int64_t a1, int64_t a2);
```

Producer side. [realtime-safe] @thread single producer thread @ownership Borrows `ring`. @return false if the ring was full (the event is counted as dropped), true otherwise.

#### `lnv_log_ring_drain`

```c
LNV_API size_t lnv_log_ring_drain(LnvLogRing *ring, void (*fn)(void *user, const LnvLogEvent *event), void *user,
                                  uint64_t *out_dropped);
```

Consumer side: pass every queued event to fn in push order.
@param out_dropped Optional: events dropped since the previous drain.
@thread single consumer thread
@ownership Borrows `ring` and `user`; writes optional `*out_dropped`.
@return Number of events passed to fn.

#### `lnv_log_ring_flush`

```c
LNV_API size_t lnv_log_ring_flush(LnvLogRing *ring, const LnvLogSink *sink,
                                  const char *(*code_name)(void *user, uint32_t code), void *user);
```

Consumer side: drain into a log sink as "<name>(a0, a1, a2)" records, where name comes from
`code_name` (may be NULL or return NULL: the numeric code is printed). Drops are reported as
one WARN record. Records keep the push timestamp; thread_id is the consumer's.
@thread single consumer thread
@ownership Borrows `ring`, `sink`, and `user`.
@return Number of events drained.

## `lunivect/core/math.h`

Lunivect Core - math types.
SPDX-License-Identifier: MIT

Conventions (docs/architecture/06-core.md §5): right-handed, column vectors (v' = M * v),
matrices stored column-major, 2D UI coordinates origin top-left with y down in DIP.
Colors: LnvColor = linear premultiplied-capable float RGBA; LnvColor8 = sRGB-encoded bytes.
@stability stable

#### `LnvVec2`

```c
typedef struct LnvVec2 { float x, y; } LnvVec2;
```

#### `LnvVec3`

```c
typedef struct LnvVec3 { float x, y, z; } LnvVec3;
```

#### `LnvVec4`

```c
typedef struct LnvVec4 { float x, y, z, w; } LnvVec4;
```

#### `LnvQuat`

```c
typedef struct LnvQuat { float x, y, z, w; } LnvQuat;
```

#### `LnvRect`

```c
typedef struct LnvRect { float x, y, w, h; } LnvRect;
```

#### `LnvInsets`

```c
typedef struct LnvInsets { float left, top, right, bottom; } LnvInsets;
```

#### `LnvMat3`

```c
typedef struct LnvMat3 { float m[9]; } LnvMat3;
```

2D affine transform as a 3x3 column-major matrix (last row implicitly 0 0 1 is stored).

#### `LnvMat4`

```c
typedef struct LnvMat4 { float m[16]; } LnvMat4;
```

#### `LnvColor`

```c
typedef struct LnvColor { float r, g, b, a; } LnvColor;
```

#### `LnvColor8`

```c
typedef struct LnvColor8 { uint8_t r, g, b, a; } LnvColor8;
```

#### `lnv_vec2`

```c
LNV_INLINE LnvVec2 lnv_vec2(float x, float y);
```

#### `lnv_vec3`

```c
LNV_INLINE LnvVec3 lnv_vec3(float x, float y, float z);
```

#### `lnv_vec4`

```c
LNV_INLINE LnvVec4 lnv_vec4(float x, float y, float z, float w);
```

#### `lnv_rect`

```c
LNV_INLINE LnvRect lnv_rect(float x, float y, float w, float h);
```

#### `lnv_insets`

```c
LNV_INLINE LnvInsets lnv_insets(float left, float top, float right, float bottom)
;
```

#### `lnv_minf`

```c
LNV_INLINE float lnv_minf(float a, float b);
```

#### `lnv_maxf`

```c
LNV_INLINE float lnv_maxf(float a, float b);
```

#### `lnv_clampf`

```c
LNV_INLINE float lnv_clampf(float v, float lo, float hi);
```

#### `lnv_lerpf`

```c
LNV_INLINE float lnv_lerpf(float a, float b, float t);
```

#### `lnv_vec2_add`

```c
LNV_INLINE LnvVec2 lnv_vec2_add(LnvVec2 a, LnvVec2 b);
```

#### `lnv_vec2_sub`

```c
LNV_INLINE LnvVec2 lnv_vec2_sub(LnvVec2 a, LnvVec2 b);
```

#### `lnv_vec2_scale`

```c
LNV_INLINE LnvVec2 lnv_vec2_scale(LnvVec2 a, float s);
```

#### `lnv_vec2_dot`

```c
LNV_INLINE float lnv_vec2_dot(LnvVec2 a, LnvVec2 b);
```

#### `lnv_vec3_add`

```c
LNV_INLINE LnvVec3 lnv_vec3_add(LnvVec3 a, LnvVec3 b);
```

#### `lnv_vec3_sub`

```c
LNV_INLINE LnvVec3 lnv_vec3_sub(LnvVec3 a, LnvVec3 b);
```

#### `lnv_vec3_scale`

```c
LNV_INLINE LnvVec3 lnv_vec3_scale(LnvVec3 a, float s);
```

#### `lnv_vec3_dot`

```c
LNV_INLINE float lnv_vec3_dot(LnvVec3 a, LnvVec3 b);
```

#### `lnv_vec3_cross`

```c
LNV_INLINE LnvVec3 lnv_vec3_cross(LnvVec3 a, LnvVec3 b)
;
```

#### `lnv_vec2_length`

```c
LNV_API float lnv_vec2_length(LnvVec2 v);
```

@thread any-thread @ownership Value arguments. @return Euclidean length of `v`.

#### `lnv_vec3_length`

```c
LNV_API float lnv_vec3_length(LnvVec3 v);
```

@thread any-thread @ownership Value arguments. @return Euclidean length of `v`.

#### `lnv_vec3_normalize`

```c
LNV_API LnvVec3 lnv_vec3_normalize(LnvVec3 v);
```

Returns the zero vector for zero-length input. @thread any-thread @ownership Value arguments. @return Unit vector or {0,0,0}.

#### `lnv_rect_contains`

```c
LNV_INLINE bool lnv_rect_contains(LnvRect r, LnvVec2 p);
```

Rectangles (x, y = top-left; w, h >= 0 for valid rectangles).

#### `lnv_rect_is_empty`

```c
LNV_INLINE bool lnv_rect_is_empty(LnvRect r);
```

#### `lnv_rect_intersect`

```c
LNV_API LnvRect lnv_rect_intersect(LnvRect a, LnvRect b);
```

Intersection; empty rectangles yield {0,0,0,0}. @thread any-thread @ownership Value arguments. @return Intersected rectangle.

#### `lnv_rect_union`

```c
LNV_API LnvRect lnv_rect_union(LnvRect a, LnvRect b);
```

Union bounding box; an empty operand is ignored. @thread any-thread @ownership Value arguments. @return Union rectangle.

#### `lnv_mat3_identity`

```c
LNV_API LnvMat3 lnv_mat3_identity(void);
```

@thread any-thread @ownership None. @return 3x3 identity matrix.

#### `lnv_mat3_mul`

```c
LNV_API LnvMat3 lnv_mat3_mul(LnvMat3 a, LnvMat3 b);
```

@thread any-thread @ownership Value arguments. @return Product `a * b`.

#### `lnv_mat3_translate`

```c
LNV_API LnvMat3 lnv_mat3_translate(float tx, float ty);
```

@thread any-thread @ownership Value arguments. @return Translation matrix.

#### `lnv_mat3_scale`

```c
LNV_API LnvMat3 lnv_mat3_scale(float sx, float sy);
```

@thread any-thread @ownership Value arguments. @return Scale matrix.

#### `lnv_mat3_rotate`

```c
LNV_API LnvMat3 lnv_mat3_rotate(float radians);
```

@thread any-thread @ownership Value arguments. @return Rotation matrix.

#### `lnv_mat3_transform_point`

```c
LNV_API LnvVec2 lnv_mat3_transform_point(LnvMat3 m, LnvVec2 p);
```

@thread any-thread @ownership Value arguments. @return Transformed point.

#### `lnv_mat3_invert`

```c
LNV_API bool lnv_mat3_invert(LnvMat3 m, LnvMat3 *out);
```

@thread any-thread @ownership Writes caller-owned `*out`. @return false if singular (`*out` is set to identity), true otherwise.

#### `lnv_mat4_identity`

```c
LNV_API LnvMat4 lnv_mat4_identity(void);
```

@thread any-thread @ownership None. @return 4x4 identity matrix.

#### `lnv_mat4_mul`

```c
LNV_API LnvMat4 lnv_mat4_mul(LnvMat4 a, LnvMat4 b);
```

@thread any-thread @ownership Value arguments. @return Product `a * b`.

#### `lnv_mat4_translate`

```c
LNV_API LnvMat4 lnv_mat4_translate(LnvVec3 t);
```

@thread any-thread @ownership Value arguments. @return Translation matrix.

#### `lnv_mat4_scale`

```c
LNV_API LnvMat4 lnv_mat4_scale(LnvVec3 s);
```

@thread any-thread @ownership Value arguments. @return Scale matrix.

#### `lnv_mat4_from_quat`

```c
LNV_API LnvMat4 lnv_mat4_from_quat(LnvQuat q);
```

@thread any-thread @ownership Value arguments. @return Rotation matrix for quaternion `q`.

#### `lnv_mat4_perspective_reverse_z`

```c
LNV_API LnvMat4 lnv_mat4_perspective_reverse_z(float fov_y, float aspect, float z_near, float z_far);
```

Right-handed perspective, depth [0,1], reverse-Z (near -> 1, far -> 0), y-fov in radians. @thread any-thread @ownership Value arguments. @return Projection matrix.

#### `lnv_mat4_ortho`

```c
LNV_API LnvMat4 lnv_mat4_ortho(float left, float right, float bottom, float top, float z_near, float z_far);
```

Right-handed orthographic, depth [0,1]. @thread any-thread @ownership Value arguments. @return Projection matrix.

#### `lnv_mat4_transform`

```c
LNV_API LnvVec4 lnv_mat4_transform(LnvMat4 m, LnvVec4 v);
```

@thread any-thread @ownership Value arguments. @return Transformed 4D vector.

#### `lnv_mat4_invert`

```c
LNV_API bool lnv_mat4_invert(LnvMat4 m, LnvMat4 *out);
```

@thread any-thread @ownership Writes caller-owned `*out`. @return false if singular (`*out` is set to identity), true otherwise.

#### `lnv_quat_identity`

```c
LNV_API LnvQuat lnv_quat_identity(void);
```

@thread any-thread @ownership None. @return Identity quaternion.

#### `lnv_quat_from_axis_angle`

```c
LNV_API LnvQuat lnv_quat_from_axis_angle(LnvVec3 axis, float radians);
```

@thread any-thread @ownership Value arguments. @return Axis-angle quaternion.

#### `lnv_quat_mul`

```c
LNV_API LnvQuat lnv_quat_mul(LnvQuat a, LnvQuat b);
```

@thread any-thread @ownership Value arguments. @return Hamilton product `a * b`.

#### `lnv_quat_normalize`

```c
LNV_API LnvQuat lnv_quat_normalize(LnvQuat q);
```

@thread any-thread @ownership Value arguments. @return Normalized quaternion.

#### `lnv_quat_slerp`

```c
LNV_API LnvQuat lnv_quat_slerp(LnvQuat a, LnvQuat b, float t);
```

Shortest-path spherical interpolation. @thread any-thread @ownership Value arguments. @return Interpolated quaternion.

#### `lnv_quat_rotate`

```c
LNV_API LnvVec3 lnv_quat_rotate(LnvQuat q, LnvVec3 v);
```

@thread any-thread @ownership Value arguments. @return Rotated vector.

#### `lnv_srgb_to_linear`

```c
LNV_API float lnv_srgb_to_linear(float c);
```

Exact IEC 61966-2-1 transfer function (sRGB to linear). @thread any-thread @ownership Value arguments. @return Linear channel value.

#### `lnv_linear_to_srgb`

```c
LNV_API float lnv_linear_to_srgb(float c);
```

Exact IEC 61966-2-1 transfer function (linear to sRGB). @thread any-thread @ownership Value arguments. @return sRGB channel value.

#### `lnv_color8_to_linear`

```c
LNV_API LnvColor lnv_color8_to_linear(LnvColor8 c);
```

@thread any-thread @ownership Value arguments. @return Linear RGBA color.

#### `lnv_color_to_srgb8`

```c
LNV_API LnvColor8 lnv_color_to_srgb8(LnvColor c);
```

Rounds to nearest; clamps to [0,1]. Alpha is linear in both representations. @thread any-thread @ownership Value arguments. @return sRGB8 RGBA color.

#### `lnv_color8`

```c
LNV_INLINE LnvColor8 lnv_color8(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
;
```

## `lunivect/core/memory.h`

Lunivect Core - arena, fixed-size pool and generational handle table.
SPDX-License-Identifier: MIT

Ownership rules: docs/architecture/07-memory-and-lifetime.md.
None of these types are internally synchronized; they belong to one thread at a time.
@stability stable

#### `LnvArenaBlock_`

```c
typedef struct LnvArenaBlock_ LnvArenaBlock_;
```

---- Arena ---------------------------------------------------------------------
Linear allocator for frame-temporary and parse-temporary data. Individual frees are
not supported; use marks or reset. Blocks are kept across reset/rewind so a steady
workload performs no heap allocation after warm-up.

#### `LnvArena`

```c
typedef struct LnvArena {
    const LnvAllocator *allocator;
    LnvArenaBlock_ *first_;
    LnvArenaBlock_ *current_;
    size_t block_size_;     /* default capacity of new blocks */
    size_t max_total_;      /* 0 = unlimited; caps total reserved bytes (untrusted input) */
    size_t total_reserved_;
} LnvArena;
```

#### `LnvArenaMark`

```c
typedef struct LnvArenaMark {
    LnvArenaBlock_ *block_;
    size_t used_;
} LnvArenaMark;
```

#### `lnv_arena_init`

```c
LNV_API void lnv_arena_init(LnvArena *arena, const LnvAllocator *allocator, size_t block_size, size_t max_total);
```

Initialize a linear arena allocator.
@param allocator  NULL = default allocator.
@param block_size Default block capacity in bytes; 0 = 64 KiB.
@param max_total  Maximum total bytes reserved from the allocator; 0 = unlimited.
@thread owner-thread (unsynchronized)
@ownership Initializes caller-owned `arena`; `allocator` (if non-NULL) must outlive `arena`.
@return None.

#### `lnv_arena_destroy`

```c
LNV_API void lnv_arena_destroy(LnvArena *arena);
```

Release all blocks owned by `arena`.
@thread owner-thread (unsynchronized)
@ownership Releases storage owned by `arena`.
@return None.

#### `lnv_arena_alloc`

```c
LNV_API void *lnv_arena_alloc(LnvArena *arena, size_t size, size_t align);
```

Allocate `size` bytes from `arena`.
@thread owner-thread (unsynchronized)
@ownership Returned memory is owned by `arena` until rewind, reset, or destroy.
@return Pointer aligned to `align` (power of two), or NULL on OOM / limit / bad align. size 0 is allowed.

#### `lnv_arena_alloc_zero`

```c
LNV_API void *lnv_arena_alloc_zero(LnvArena *arena, size_t size, size_t align);
```

Allocate zero-initialized bytes from `arena`.
@thread owner-thread (unsynchronized)
@ownership Returned memory is owned by `arena` until rewind, reset, or destroy.
@return Zeroed aligned pointer, or NULL on OOM / limit / bad align.

#### `lnv_arena_strndup`

```c
LNV_API char *lnv_arena_strndup(LnvArena *arena, const char *s, size_t len);
```

Copy `len` bytes and append a NUL terminator inside `arena`.
@thread owner-thread (unsynchronized)
@ownership Returned string is owned by `arena` until rewind, reset, or destroy.
@return NUL-terminated copy, or NULL on OOM / limit.

#### `lnv_arena_mark`

```c
LNV_API LnvArenaMark lnv_arena_mark(const LnvArena *arena);
```

Capture the current allocation cursor.
@thread owner-thread (unsynchronized)
@ownership Borrows `arena`.
@return Value mark valid until an earlier rewind, reset, or destroy.

#### `lnv_arena_rewind`

```c
LNV_API void lnv_arena_rewind(LnvArena *arena, LnvArenaMark mark);
```

Release everything allocated after `mark`. Marks taken after `mark` become invalid.
@thread owner-thread (unsynchronized)
@ownership Borrows `arena`.
@return None.

#### `lnv_arena_reset`

```c
LNV_API void lnv_arena_reset(LnvArena *arena);
```

Release everything; keeps the blocks for reuse.
@thread owner-thread (unsynchronized)
@ownership Borrows `arena`.
@return None.

#### `lnv_arena_used`

```c
LNV_API size_t lnv_arena_used(const LnvArena *arena);
```

Bytes handed out since the last reset (excluding alignment padding is not guaranteed).
@thread owner-thread (unsynchronized)
@ownership Borrows `arena`.
@return Used byte count.

#### `lnv_arena_reserved`

```c
LNV_API size_t lnv_arena_reserved(const LnvArena *arena);
```

Total bytes currently reserved in backing blocks.
@thread owner-thread (unsynchronized)
@ownership Borrows `arena`.
@return Reserved byte count.

#### `LnvPoolChunk_`

```c
typedef struct LnvPoolChunk_ LnvPoolChunk_;
```

---- Pool -------------------------------------------------------------------------
Fixed-size object pool with O(1) alloc/free and stable addresses.

#### `LnvPool`

```c
typedef struct LnvPool {
    const LnvAllocator *allocator;
    size_t item_size_;      /* rounded up, >= sizeof(void*) */
    size_t item_align_;
    size_t items_per_chunk_;
    void *free_list_;
    LnvPoolChunk_ *chunks_;
    size_t live_count_;
    size_t capacity_;
} LnvPool;
```

#### `lnv_pool_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pool_init(LnvPool *pool, const LnvAllocator *allocator, size_t item_size, size_t item_align,
                                               size_t items_per_chunk);
```

Initialize a fixed-size object pool.
@param items_per_chunk 0 = 64.
@thread owner-thread (unsynchronized)
@ownership Initializes caller-owned `pool`; `allocator` (if non-NULL) must outlive `pool`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OVERFLOW.

#### `lnv_pool_destroy`

```c
LNV_API void lnv_pool_destroy(LnvPool *pool);
```

Release all chunks owned by `pool`.
@thread owner-thread (unsynchronized)
@ownership Releases storage owned by `pool`.
@return None.

#### `lnv_pool_alloc`

```c
LNV_API void *lnv_pool_alloc(LnvPool *pool);
```

Allocate one slot from `pool`.
@thread owner-thread (unsynchronized)
@ownership Returned pointer is owned by `pool` until `lnv_pool_free` or `lnv_pool_destroy`.
@return Uninitialized item or NULL on OOM.

#### `lnv_pool_free`

```c
LNV_API void lnv_pool_free(LnvPool *pool, void *item);
```

Return `item` to `pool`. Must come from this pool and must not be freed twice. Accepts NULL.
@thread owner-thread (unsynchronized)
@ownership Returns `item` to `pool`.
@return None.

#### `lnv_pool_live_count`

```c
LNV_API size_t lnv_pool_live_count(const LnvPool *pool);
```

Return the number of currently allocated items in `pool`.
@thread owner-thread (unsynchronized)
@ownership Borrows `pool`.
@return Live item count.

```c
#define LNV_HANDLE_NULL ((uint64_t)0)
#define LNV_HANDLE_MAX_GENERATION 0xFFFFFFu
```

---- Generational handle table ---------------------------------------------------
Maps 64-bit handles to fixed-size payloads with stable addresses. Handle layout:
  bits 63..32  slot index + 1   (so the all-zero handle is never valid)
  bits 31..8   generation (1..0xFFFFFF), incremented on release
  bits  7..0   type tag (1..255) of the table
A released handle is detected as stale forever (until the generation counter of that
slot would wrap, at which point the slot is retired instead of reused).

#### `lnv_handle_type_tag`

```c
LNV_INLINE uint32_t lnv_handle_type_tag(uint64_t h);
```

#### `lnv_handle_generation`

```c
LNV_INLINE uint32_t lnv_handle_generation(uint64_t h);
```

#### `LnvHandleTable`

```c
typedef struct LnvHandleTable {
    const LnvAllocator *allocator;
    size_t payload_size_;
    size_t stride_;
    size_t align_;
    uint32_t type_tag_;
    uint32_t max_slots_;
    uint32_t slot_count_;
    uint32_t live_count_;
    uint32_t free_head_;     /* slot index + 1; 0 = empty */
    uint32_t chunk_count_;
    uint32_t chunk_capacity_;
    unsigned char **chunks_;
} LnvHandleTable;
```

#### `lnv_handle_table_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_handle_table_init(LnvHandleTable *table, const LnvAllocator *allocator, size_t payload_size,
                                                       size_t payload_align, uint32_t type_tag, uint32_t max_slots);
```

Initialize a generational handle table.
@param type_tag  1..255; identifies the object type (handles of other tables are rejected).
@param max_slots Upper bound on simultaneously existing + retired slots; 0 = 2^24.
@thread owner-thread (unsynchronized)
@ownership Initializes caller-owned `table`; `allocator` (if non-NULL) must outlive `table`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OVERFLOW.

#### `lnv_handle_table_destroy`

```c
LNV_API void lnv_handle_table_destroy(LnvHandleTable *table);
```

Release all chunks owned by `table`.
@thread owner-thread (unsynchronized)
@ownership Releases storage owned by `table`.
@return None.

#### `lnv_handle_table_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_handle_table_create(LnvHandleTable *table, uint64_t *out_handle, void **out_payload);
```

Create an entry with a zeroed payload.
@thread owner-thread (unsynchronized)
@ownership Writes new handle to `*out_handle`; `*out_payload` is owned by `table` until released or destroyed.
@return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_LIMIT_EXCEEDED.

#### `lnv_handle_table_get`

```c
LNV_API void *lnv_handle_table_get(const LnvHandleTable *table, uint64_t handle);
```

Look up the payload for a live handle.
@thread owner-thread (unsynchronized)
@ownership Returned pointer is borrowed from `table` until released or destroyed.
@return Payload pointer, or NULL if the handle is null, stale, out of range, or of another type.

#### `lnv_handle_table_release`

```c
LNV_API LnvResult lnv_handle_table_release(LnvHandleTable *table, uint64_t handle);
```

Release a live handle and bump its slot generation.
@thread owner-thread (unsynchronized)
@ownership Invalidates `handle` and returns its slot to `table`.
@return LNV_OK or LNV_ERR_STALE_HANDLE.

#### `lnv_handle_table_count`

```c
LNV_API uint32_t lnv_handle_table_count(const LnvHandleTable *table);
```

Return the number of live entries in `table`.
@thread owner-thread (unsynchronized)
@ownership Borrows `table`.
@return Live entry count.

#### `lnv_handle_table_next`

```c
LNV_API bool lnv_handle_table_next(const LnvHandleTable *table, uint32_t *cursor, uint64_t *out_handle,
                                   void **out_payload);
```

Iterate live entries. Start with `*cursor = 0`. Releasing the current entry during
iteration is allowed; creating entries during iteration may or may not visit them.
@thread owner-thread (unsynchronized)
@ownership Borrows `table`; writes `*cursor`, `*out_handle`, and borrowed `*out_payload`.
@return true if an entry was yielded, false when done.

## `lunivect/core/mime.h`

Lunivect Core - what kind of file this is: MIME types by name and by contents (design: RFC-0039 section 7, which has the
complete table).
SPDX-License-Identifier: MIT

For icons, filters and choosing a reader. Not a safety check: the reader still has to validate the file. The table is a part
of the program, so the answer is the same on every computer; the types that the user has set up in the system are not asked.
Names of types are those registered with IANA, otherwise those of the shared-mime-info database (freedesktop.org). To ask
for a group, compare the start: strncmp(mime, "image/", 6) == 0.
@stability experimental

```c
#define LNV_MIME_SNIFF_BYTES 512u   /* the start of a file that these functions can make use of; what is behind it is not read */
```

#### `lnv_mime_from_name`

```c
LNV_API const char *lnv_mime_from_name(LnvStr name);
```

By the extension of a file name or path (lnv_file_path_extension), without regard to case: "a.JPG" -> "image/jpeg". Opens
nothing, so it is the one for long lists.
@thread any-thread
@return A MIME type, or NULL if the extension is not in the table.
@ownership Borrows `name`; the result has static storage.
@stability experimental

#### `lnv_mime_from_data`

```c
LNV_API const char *lnv_mime_from_data(const void *data, size_t size);
```

By the first bytes; pass LNV_MIME_SNIFF_BYTES, or the whole file if it is shorter. Text is "text/plain" in any encoding
without binary bytes (C0 control characters other than tab, line ends, form feed and escape), also UTF-16 with a byte order
mark. Not told apart here, because the start does not say it: HTML, XML, scripts and other kinds of text; MP3 without a tag
in front (NULL).
@thread any-thread
@return A MIME type, or NULL for unknown binary data and for no data.
@ownership Borrows `data`; the result has static storage.
@stability experimental

#### `lnv_mime_detect`

```c
LNV_API const char *lnv_mime_detect(LnvStr name, const void *data, size_t size);
```

By both. The contents decide; the name only picks the exact type where the contents cannot tell (a .docx is a ZIP file, JSON
is text, audio and video share the MP4 container, the start of an MP3 file is hardly to be told from noise). A file whose
contents contradict its name gets the type of its contents: "photo.png" with JPEG data is "image/jpeg", with unknown data
NULL. An empty file gets the type of its name.
@thread any-thread
@param data As for lnv_mime_from_data.
@return A MIME type or NULL.
@ownership Borrows both; the result has static storage.
@stability experimental

## `lunivect/core/native.h`

Lunivect Core - native window handles as plain data.
SPDX-License-Identifier: MIT

GPU swapchains take an LnvNativeSurface instead of a Platform window, so GPU never depends
on Platform (docs/architecture/04-modules.md §2): an embedding host passes its own window.
The struct carries untyped pointers so that public headers include no OS headers; each
field's meaning depends on `kind` (table below). All handles are borrowed.
@stability stable

#### `LnvNativeSurfaceKind`

```c
typedef uint32_t LnvNativeSurfaceKind;
```

```c
#define LNV_NATIVE_SURFACE_NONE 0u
#define LNV_NATIVE_SURFACE_WIN32 1u     /* window = HWND, display = HINSTANCE (optional) */
#define LNV_NATIVE_SURFACE_COCOA 2u     /* window = NSView*, layer = CAMetalLayer* (optional) */
#define LNV_NATIVE_SURFACE_UIKIT 3u     /* window = UIView*, layer = CAMetalLayer* (optional) */
#define LNV_NATIVE_SURFACE_ANDROID 4u   /* window = ANativeWindow* */
#define LNV_NATIVE_SURFACE_WAYLAND 5u   /* display = wl_display*, window = wl_surface* */
#define LNV_NATIVE_SURFACE_XLIB 6u      /* display = Display*, window_id = Window */
#define LNV_NATIVE_SURFACE_XCB 7u       /* display = xcb_connection_t*, window_id = xcb_window_t */
```

#### `LnvNativeSurface`

```c
typedef struct LnvNativeSurface {
    LnvNativeSurfaceKind kind;
    void *display;
    void *window;
    uint64_t window_id;
    void *layer;
} LnvNativeSurface;
```

#### `lnv_native_surface_is_valid`

```c
LNV_API bool lnv_native_surface_is_valid(const LnvNativeSurface *surface);
```

True if the fields required by `kind` are set. Does not check that the handles are alive. @thread any-thread @ownership Borrows `surface`. @return true if required fields are non-null, false otherwise.

#### `lnv_native_surface_kind_name`

```c
LNV_API const char *lnv_native_surface_kind_name(LnvNativeSurfaceKind kind);
```

"win32", "cocoa", ... ; "invalid" for unknown kinds. @thread any-thread @ownership None. @return Static NUL-terminated string.

## `lunivect/core/overflow.h`

Lunivect Core - checked integer arithmetic.
SPDX-License-Identifier: MIT

Every size computation that involves untrusted or caller-provided values must go through
these helpers (CONTRIBUTING.md §3.2). They return true when the operation overflowed;
in that case *out is set to 0.
@stability stable

#### `lnv_add_overflow_size`

```c
LNV_INLINE bool lnv_add_overflow_size(size_t a, size_t b, size_t *out)
;
```

#### `lnv_mul_overflow_size`

```c
LNV_INLINE bool lnv_mul_overflow_size(size_t a, size_t b, size_t *out)
;
```

#### `lnv_add_overflow_u64`

```c
LNV_INLINE bool lnv_add_overflow_u64(uint64_t a, uint64_t b, uint64_t *out)
;
```

#### `lnv_mul_overflow_u64`

```c
LNV_INLINE bool lnv_mul_overflow_u64(uint64_t a, uint64_t b, uint64_t *out)
;
```

#### `lnv_is_pow2_size`

```c
LNV_INLINE bool lnv_is_pow2_size(size_t v)
;
```

#### `lnv_align_up_size`

```c
LNV_INLINE bool lnv_align_up_size(size_t value, size_t align, size_t *out)
;
```

Round `value` up to a multiple of `align` (power of two). Returns true on overflow.

#### `lnv_next_pow2_size`

```c
LNV_INLINE size_t lnv_next_pow2_size(size_t v)
;
```

Smallest power of two >= v (v <= SIZE_MAX/2+1). Returns 0 if not representable.

## `lunivect/core/pak.h`

Lunivect Core - .lnvpak v1 read-only asset archive and builder (RFC-0020 §7, specs/lnvpak-format.md).
SPDX-License-Identifier: MIT

All multi-byte integers are Little-Endian and decoded field-by-field with overflow checks.
Entry CRC32C is strictly for corruption detection, NOT a security boundary.
@stability stable

```c
#define LNV_PAK_MAX_FILE_BYTES      UINT64_C(4294967296) /* 4 GiB */
#define LNV_PAK_MAX_MEMORY_BYTES    UINT64_C(1073741824) /* 1 GiB */
#define LNV_PAK_MAX_ENTRIES         65536u
#define LNV_PAK_MAX_ENTRY_BYTES     UINT64_C(1073741824) /* 1 GiB */
#define LNV_PAK_MAX_TOC_BYTES       UINT64_C(67108864)   /* 64 MiB */
#define LNV_PAK_MAX_PATH_POOL_BYTES UINT64_C(33554432)   /* 32 MiB */
#define LNV_PAK_MAX_PATH_LEN        512u
```

---- Hard untrusted input limits (specs/lnvpak-format.md §2) ----------------------------

```c
#define LNV_PAK_SKIP_ENTRY_CRC (1u << 0)
```

Skip per-entry data CRC32C checks on read/map (trusted local packs only; header & TOC CRC always verified).

```c
#define LNV_PAK_ASSET_RAW        0u
#define LNV_PAK_ASSET_IMAGE      1u
#define LNV_PAK_ASSET_AUDIO      2u
#define LNV_PAK_ASSET_LAYOUT_BIN 3u
#define LNV_PAK_ASSET_FONT       4u
#define LNV_PAK_ASSET_DATA       5u
```

---- Advisory asset_kind hints (specs/lnvpak-format.md §4) ------------------------------

#### `LnvPak`

```c
typedef struct LnvPak        LnvPak;
```

---- System objects ---------------------------------------------------------------------

#### `LnvPakBuilder`

```c
typedef struct LnvPakBuilder LnvPakBuilder;
```

#### `LnvPakOpenDesc`

```c
typedef struct LnvPakOpenDesc {
    uint32_t size;        /* = sizeof(LnvPakOpenDesc) */
    uint32_t flags;       /* 0 or LNV_PAK_SKIP_ENTRY_CRC */
    bool     copy_memory; /* lnv_pak_open_memory only: true = copy caller bytes */
} LnvPakOpenDesc;
```

#### `lnv_pak_open_desc_default`

```c
LNV_INLINE LnvPakOpenDesc lnv_pak_open_desc_default(void)
;
```

```c
#define LNV_PAK_OPEN_DESC_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvPakOpenDesc, copy_memory))
```

Frozen 1.0 minimum byte size of LnvPakOpenDesc (RFC-0021 §3.3). Never update when appending 1.1+ fields.

#### `LnvPakEntryInfo`

```c
typedef struct LnvPakEntryInfo {
    const char *path;          /* canonical UTF-8 (case-sensitive), valid until lnv_pak_destroy */
    uint32_t    path_len;
    uint64_t    unpacked_size;
    uint32_t    crc32c;
    uint8_t     compression;   /* 0 = NONE in v1 */
    uint8_t     asset_kind;    /* LNV_PAK_ASSET_* (unknown values normalized to LNV_PAK_ASSET_RAW) */
} LnvPakEntryInfo;
```

#### `lnv_pak_open_fs`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                                                 const LnvPakOpenDesc *desc, LnvPak **out_pak);
```

Open and validate a .lnvpak v1 archive from `fs` (NULL uses `lnv_native_file_system()`).
Verifies header CRC32C, TOC CRC32C, canonical UTF-8 paths, strict sort order, and non-overlapping
entry payloads at open time. Uses `fs->map` for zero-copy access when supported and within
`LNV_PAK_MAX_MEMORY_BYTES`, otherwise streams via `fs->seek` + `fs->read` (supporting up to 4 GiB).

@thread any-thread (returned LnvPak is concurrent-read-safe until lnv_pak_destroy)
@ownership Caller owns `*out_pak`; release with lnv_pak_destroy. `ctx` and `fs` (if non-NULL) must outlive the pak.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
        LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@stability stable

#### `lnv_pak_open_memory`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_open_memory(LnvContext *ctx, const void *data, size_t size,
                                                     const LnvPakOpenDesc *desc, LnvPak **out_pak);
```

Open and validate a .lnvpak v1 archive from an in-memory buffer.
When `desc == NULL` or `!desc->copy_memory`, borrows `data` until `lnv_pak_destroy`.

@thread any-thread (returned LnvPak is concurrent-read-safe until lnv_pak_destroy)
@ownership Caller owns `*out_pak`; release with lnv_pak_destroy. `ctx` (and borrowed `data`) must outlive the pak.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_pak_destroy`

```c
LNV_API void lnv_pak_destroy(LnvPak *pak);
```

Destroy an opened .lnvpak archive and release all mappings/memory. Accepts NULL.
All LnvFile handles and mapped views obtained via `lnv_pak_as_file_system` must be closed/unmapped first.

@thread owner-thread (exclusive; no concurrent reads in flight)
@ownership Consumes `pak`.
@return None.
@stability stable

#### `lnv_pak_entry_count`

```c
LNV_API uint32_t lnv_pak_entry_count(const LnvPak *pak);
```

Return the number of entries in an opened archive (0 if `pak == NULL`).

@thread any-thread
@ownership Borrows `pak`.
@return Entry count.
@stability stable

#### `lnv_pak_entry_info`

```c
LNV_API LnvResult lnv_pak_entry_info(const LnvPak *pak, uint32_t index, LnvPakEntryInfo *out_info);
```

Query metadata for entry `index` (`0 <= index < lnv_pak_entry_count(pak)`).

@thread any-thread
@ownership Borrows `pak`; `out_info->path` remains valid until lnv_pak_destroy(pak).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT.
@stability stable

#### `lnv_pak_find`

```c
LNV_API LnvResult lnv_pak_find(const LnvPak *pak, const char *canonical_path, uint32_t *out_index);
```

Look up an entry by exact case-sensitive canonical UTF-8 path in O(log N) with zero heap allocation.

@thread any-thread
@ownership Borrows `pak` and `canonical_path`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND.
@stability stable

#### `lnv_pak_read_entry`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_read_entry(const LnvPak *pak, uint32_t index, void *out_buf, size_t buf_size,
                                                    size_t *out_bytes_read);
```

Read the full payload of entry `index` into `out_buf` and verify its CRC32C immediately
(unless opened with LNV_PAK_SKIP_ENTRY_CRC).

@thread any-thread
@ownership Borrows `pak` and writes into caller-owned `out_buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_INVALID_DATA (CRC mismatch), LNV_ERR_IO.
@stability stable

#### `lnv_pak_as_file_system`

```c
LNV_API const LnvFileSystem *lnv_pak_as_file_system(const LnvPak *pak);
```

Return a borrowed read-only LnvFileSystem view over `pak`.
Supports `open_read` (no pre-read), `read` (incremental streaming CRC32C verified at EOF), `file_size`,
`close`, `seek` (stops CRC verification and marks `crc_verified = false`), and `map`/`unmap`
(zero-copy slice when underlying archive is mapped or in memory, verifying full entry CRC unless
LNV_PAK_SKIP_ENTRY_CRC was set; both `map` and `unmap` are NULL when archive is streaming-only).

@thread any-thread
@ownership Returned pointer is borrowed from `pak` and valid until lnv_pak_destroy(pak).
@return Borrowed LnvFileSystem pointer, or NULL if `pak == NULL`.
@stability stable

#### `lnv_pak_file_crc_verified`

```c
LNV_API bool lnv_pak_file_crc_verified(const LnvFile *file);
```

Query whether a file handle opened from `lnv_pak_as_file_system(pak)` has completed a full
sequential CRC32C check (`true` only after reaching EOF sequentially without calling `seek` and
matching `data_crc32c`; `false` while mid-stream, after any `seek`, with LNV_PAK_SKIP_ENTRY_CRC,
or if `file == NULL`).

@thread single-threaded per LnvFile handle
@ownership Borrows `file`.
@return true iff full sequential CRC32C verification succeeded.
@stability stable

#### `lnv_pak_builder_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_create(LnvContext *ctx, LnvPakBuilder **out_builder);
```

Create a mutable .lnvpak v1 archive builder.

@thread any-thread (single-threaded per builder instance)
@ownership Caller owns `*out_builder`; release with lnv_pak_builder_destroy. `ctx` must outlive builder.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_pak_builder_destroy`

```c
LNV_API void lnv_pak_builder_destroy(LnvPakBuilder *builder);
```

Destroy a .lnvpak builder and free all staged entries. Accepts NULL.

@thread single-threaded per builder instance
@ownership Consumes `builder`.
@return None.
@stability stable

#### `lnv_pak_builder_add_bytes`

```c
LNV_API LnvResult lnv_pak_builder_add_bytes(LnvPakBuilder *builder, const char *canonical_path,
                                            uint8_t asset_kind, const void *data, size_t size);
```

Stage an entry in the builder. Rejects non-canonical paths, duplicates, and paths that collide
under ASCII case-folding with LNV_ERR_INVALID_ARGUMENT.

@thread single-threaded per builder instance
@ownership Copies `canonical_path` and `data` into the builder.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@stability stable

#### `lnv_pak_builder_write_file`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path);
```

Serialize the staged entries directly to a native UTF-8 OS file path (does not use LnvFileSystem).
Written next to it and moved there when it is complete, as by lnv_fs_write_all: after a failure an archive that was there
before is as it was. Through a link, what it leads to is replaced.

@thread single-threaded per builder instance
@ownership Borrows `builder` and `native_path`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (the folder), LNV_ERR_ACCESS_DENIED (also: a folder or a device
        has this name; Windows: another program does not let the old file be replaced), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@stability stable

#### `lnv_pak_builder_write_memory`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_pak_builder_write_memory(LnvPakBuilder *builder, const LnvAllocator *allocator,
                                                              uint8_t **out_data, size_t *out_size);
```

Serialize the staged entries into a newly allocated memory buffer from `allocator`
(NULL uses `lnv_default_allocator()`).

@thread single-threaded per builder instance
@ownership Caller owns `*out_data` and must free it with `lnv_free(allocator, *out_data, *out_size, 1u)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@stability stable

## `lunivect/core/path.h`

Lunivect Core - 2D vector path data and validation (RFC-0007 §7, RFC-0008 §7).
SPDX-License-Identifier: MIT

Shared by Text (glyph outlines), Render2D (path fill/stroke), and future SVG/vector parsers.
@stability stable

### 2D path data

#### `LnvPathVerb`

```c
typedef uint8_t LnvPathVerb;
```

```c
#define LNV_PATH_MOVE_TO 0u    /* 1 point */
#define LNV_PATH_LINE_TO 1u    /* 1 point */
#define LNV_PATH_QUAD_TO 2u    /* 2 points: control, end */
#define LNV_PATH_CUBIC_TO 3u   /* 3 points: control 1, control 2, end */
#define LNV_PATH_CLOSE 4u      /* 0 points */
```

#### `LnvPathData`

```c
typedef struct LnvPathData {     /* borrowed for the call */
    const LnvPathVerb *verbs;
    uint32_t verb_count;
    const LnvVec2 *points;       /* in the user's coordinate space (for Render2D: DIP, current transform) */
    uint32_t point_count;        /* must equal the points the verbs consume */
} LnvPathData;
```

### Fill rule and stroke enumerations (moved from render2d.h, FX02-OQ-1 B)

#### `LnvFillRule`

```c
typedef uint32_t LnvFillRule;
```

Winding fill rule for vector paths and clip masks. @stability stable

```c
#define LNV_FILL_NONZERO 0u
#define LNV_FILL_EVEN_ODD 1u
```

#### `LnvStrokeAlign`

```c
typedef uint32_t LnvStrokeAlign;     /* closed shapes: rects, rounded rects, ellipses */
```

Stroke alignment for closed shapes. The functions of Render2D have it for rects, rounded rects and ellipses: lnv_canvas_stroke_path
always draws CENTER, whatever is asked for, and lnv_canvas_stroke_shape says LNV_ERR_UNSUPPORTED. For a path use
lnv_path_stroke_to_outline (path_ops.h) and fill the result. @stability stable

```c
#define LNV_STROKE_CENTER 0u         /* with pixel snapping on, odd physical widths shift 0.5 px inward so both edges align */
#define LNV_STROKE_INSIDE 1u         /* CSS borders */
#define LNV_STROKE_OUTSIDE 2u
```

#### `LnvStrokeCap`

```c
typedef uint32_t LnvStrokeCap;       /* open shapes: lines, polylines, arcs */
```

Stroke end-cap style for open shapes. @stability stable

```c
#define LNV_STROKE_CAP_BUTT 0u
#define LNV_STROKE_CAP_ROUND 1u
#define LNV_STROKE_CAP_SQUARE 2u
```

#### `LnvStrokeJoin`

```c
typedef uint32_t LnvStrokeJoin;      /* polylines and paths */
```

Stroke corner-join style for polylines and paths. @stability stable

```c
#define LNV_STROKE_JOIN_ROUND 0u
#define LNV_STROKE_JOIN_MITER 1u
#define LNV_STROKE_JOIN_BEVEL 2u
```

#### `lnv_path_validate`

```c
LNV_API LnvResult lnv_path_validate(const LnvPathData *path);
```

Check that `path` is well-formed: every verb is known, `point_count` equals the exact number of
points consumed by `verbs` (without overflow), and every coordinate is finite.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT if malformed.
@ownership Borrows `path` and its arrays for the call.
@thread any
@stability stable

## `lunivect/core/path_ops.h`

Lunivect Core - 2D vector path operations, measurement, interpolation, and parametric shapes
(T6-FX-02, RFC-0029 §2.3).
SPDX-License-Identifier: MIT
@stability experimental

```c
#define LNV_PATH_OPS_MAX_VERBS          65536u
#define LNV_PATH_OPS_MAX_POINTS         262144u
#define LNV_PATH_OPS_MAX_OUTPUT_POINTS  524288u /* limits output point_count */
#define LNV_PATH_OPS_MAX_DASHES         64u     /* shared with Render2D §5.2 LnvCanvasStroke */
#define LNV_PATH_OPS_MAX_POLY_SIDES     1024u
#define LNV_PATH_OPS_COORD_LIMIT        1048576.0f /* |x|, |y| <= 2^20; quantized at 1/1024 */
#define LNV_PATH_OPS_DEFAULT_TOLERANCE  0.25f
```

#### `LnvPathBoolOp`

```c
typedef uint32_t LnvPathBoolOp;
```

Boolean set operation on two closed vector paths. @stability experimental

```c
#define LNV_PATH_BOOL_UNION     0u
#define LNV_PATH_BOOL_DIFF      1u /* a \ b */
#define LNV_PATH_BOOL_INTERSECT 2u
#define LNV_PATH_BOOL_XOR       3u
```

#### `LnvPathOwned`

```c
typedef struct LnvPathOwned {
    uint32_t size;                /* = sizeof(LnvPathOwned) */
    const LnvAllocator *alloc;    /* borrowed; must outlive this value */
    LnvPathVerb *verbs;
    uint32_t verb_count;
    uint32_t verb_cap;            /* read-only for callers; do NOT modify */
    LnvVec2 *points;
    uint32_t point_count;
    uint32_t point_cap;           /* read-only for callers; do NOT modify */
    LnvFillRule fill_rule;
} LnvPathOwned;
```

Owned vector path output allocated with `alloc`; release with `lnv_path_owned_free`.
On entry to any path_ops function producing `*out_path`, it MUST either be empty
(`lnv_path_owned_default()` / zeroed) or have been produced earlier by this module using the
same `alloc` (existing capacity is reused without allocating when large enough).
Passing `out_path->alloc != NULL && out_path->alloc != alloc` returns LNV_ERR_INVALID_ARGUMENT.
On failure (after allocator verification), existing buffers are freed and `*out_path` is reset to empty.
@stability experimental

#### `LnvPathStrokeDesc`

```c
typedef struct LnvPathStrokeDesc {
    uint32_t size;                /* = sizeof(LnvPathStrokeDesc) */
    float width;                  /* > 0, finite */
    LnvStrokeAlign align;
    LnvStrokeCap cap;
    LnvStrokeJoin join;
    float miter_limit;            /* 0 -> default 4.0f; finite >= 0 */
    const float *dashes;          /* optional; borrowed for call */
    uint32_t dash_count;          /* <= LNV_PATH_OPS_MAX_DASHES */
    float dash_offset;            /* finite */
    float tolerance;              /* path units; 0 -> 0.25f; negative or non-finite -> INVALID_ARGUMENT */
} LnvPathStrokeDesc;
```

Stroke expansion parameters for `lnv_path_stroke_to_outline`. @stability experimental

#### `LnvPathSample`

```c
typedef struct LnvPathSample {
    LnvVec2 position;
    LnvVec2 tangent;              /* unit tangent; (1,0) for degenerate zero-length path */
} LnvPathSample;
```

Arc-length sample returned by `lnv_path_measure_sample`. @stability experimental

#### `LnvPathPolygonDesc`

```c
typedef struct LnvPathPolygonDesc {
    uint32_t size;                /* = sizeof(LnvPathPolygonDesc) */
    LnvVec2 center;               /* finite */
    float radius;                 /* > 0, finite */
    uint32_t sides;               /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, 0 = +x, increasing clockwise on screen */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathPolygonDesc;
```

Regular N-gon parameters for `lnv_path_make_polygon`. @stability experimental

#### `LnvPathStarDesc`

```c
typedef struct LnvPathStarDesc {
    uint32_t size;                /* = sizeof(LnvPathStarDesc) */
    LnvVec2 center;               /* finite */
    float outer_radius;           /* > 0, finite */
    float inner_radius;           /* >= 0 and <= outer_radius, finite */
    uint32_t points;              /* 3..LNV_PATH_OPS_MAX_POLY_SIDES */
    float rotation_rad;           /* finite; y-down, first outer vertex at rotation_rad */
    float corner_radius;          /* >= 0, finite; clamped to max supported by adjacent edges */
} LnvPathStarDesc;
```

Star polygon parameters for `lnv_path_make_star`. @stability experimental

#### `LnvPathArcDesc`

```c
typedef struct LnvPathArcDesc {
    uint32_t size;                /* = sizeof(LnvPathArcDesc) */
    LnvVec2 center;               /* finite */
    float radius;                 /* > 0, finite */
    float inner_radius;           /* >= 0 and < radius, finite; must be 0 when !closed_sector */
    float start_angle_rad;        /* finite; y-down, 0 = +x, increasing clockwise */
    float sweep_angle_rad;        /* finite; clamped to [-2*pi, 2*pi] */
    bool closed_sector;           /* true = pie/donut wedge (or full circle/annulus at +/-2*pi);
                                   * false = single open arc (inner_radius must be 0) */
} LnvPathArcDesc;
```

Arc / sector / annulus parameters for `lnv_path_make_arc`. @stability experimental

#### `LnvPathMeasure`

```c
typedef struct LnvPathMeasure LnvPathMeasure;
```

Opaque reusable path measurement cache; immutable after creation. @stability experimental

#### `lnv_path_owned_default`

```c
LNV_INLINE LnvPathOwned lnv_path_owned_default(void)
;
```

Return an empty LnvPathOwned. @stability experimental

#### `lnv_path_stroke_desc_default`

```c
LNV_INLINE LnvPathStrokeDesc lnv_path_stroke_desc_default(void)
;
```

Return default-initialized LnvPathStrokeDesc. @stability experimental

#### `lnv_path_polygon_desc_default`

```c
LNV_INLINE LnvPathPolygonDesc lnv_path_polygon_desc_default(void)
;
```

Return default-initialized LnvPathPolygonDesc. @stability experimental

#### `lnv_path_star_desc_default`

```c
LNV_INLINE LnvPathStarDesc lnv_path_star_desc_default(void)
;
```

Return default-initialized LnvPathStarDesc. @stability experimental

#### `lnv_path_arc_desc_default`

```c
LNV_INLINE LnvPathArcDesc lnv_path_arc_desc_default(void)
;
```

Return default-initialized LnvPathArcDesc. @stability experimental

#### `lnv_path_owned_data`

```c
LNV_INLINE LnvPathData lnv_path_owned_data(const LnvPathOwned *owned)
;
```

Return a non-owning LnvPathData view over `owned` (valid until mutated or freed).
@thread any-thread @ownership Borrows `owned`. @return LnvPathData value. @stability experimental

#### `lnv_path_owned_free`

```c
LNV_API void lnv_path_owned_free(LnvPathOwned *owned);
```

Release arrays inside `owned` and reset fields to empty. Safe on zeroed/empty structs.
@thread any-thread @ownership Releases buffers allocated with `owned->alloc`. @return None.
@stability experimental

#### `lnv_path_boolean`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_boolean(const LnvAllocator *alloc,
                                                  const LnvPathData *a,
                                                  LnvFillRule a_rule,
                                                  const LnvPathData *b,
                                                  LnvFillRule b_rule,
                                                  LnvPathBoolOp op,
                                                  float tolerance,
                                                  LnvPathOwned *out_path);
```

Boolean op (UNION / DIFF / INTERSECT / XOR) using self-authored fixed-point winding
arrangement (`|coord| <= 2^20`, step `1/1024`) on segments flattened within `tolerance` (path
units; 0 -> 0.25f; negative or non-finite -> LNV_ERR_INVALID_ARGUMENT).
Output contains MOVE/LINE/CLOSE only, non-self-intersecting in fixed-point grid space
(1/1024 step; note that for `|coord| >= 2^14`, single-precision float ulp exceeds 1/1024),
with fixed y-down winding (outer CW / positive signed area, holes CCW / negative signed area)
and fill_rule = LNV_FILL_NONZERO (identical coverage under LNV_FILL_EVEN_ODD).
`LNV_ERR_LIMIT_EXCEEDED` is also returned if snap-rounding does not converge or chaining detects
an unclosed ring (no geometry is silently dropped).
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_offset`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_offset(const LnvAllocator *alloc,
                                                 const LnvPathData *path,
                                                 LnvFillRule fill_rule,
                                                 float distance,
                                                 LnvStrokeJoin join,
                                                 float miter_limit,
                                                 float tolerance,
                                                 LnvPathOwned *out_path);
```

Isotropic inward/outward path offset (`distance > 0` expands, `< 0` shrinks).
It moves the edge of an area: contours without one (a point, a single line) are left out. For a band around a line
use `lnv_path_stroke_to_outline`.
Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
With `LNV_STROKE_JOIN_ROUND`, the effective input budget is roughly ~50k segments due to arc expansion.
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_stroke_to_outline`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_stroke_to_outline(const LnvAllocator *alloc,
                                                            const LnvPathData *path,
                                                            const LnvPathStrokeDesc *desc,
                                                            LnvPathOwned *out_path);
```

Convert a stroked path (align/cap/join/dash) into a filled outline path.
Open contours (contours without CLOSE whose endpoints do not coincide) are always stroked as
`LNV_STROKE_CENTER` regardless of `desc->align`.
Output geometry, fixed-point range, winding, and `fill_rule` match `lnv_path_boolean`.
With `LNV_STROKE_JOIN_ROUND`, the effective input budget is roughly ~50k segments due to arc expansion.
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_simplify`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_simplify(const LnvAllocator *alloc,
                                                   const LnvPathData *path,
                                                   float epsilon,
                                                   LnvPathOwned *out_path);
```

Simplify per contour via Ramer-Douglas-Peucker (`epsilon >= 0`, finite).
Input curves are flattened at tolerance `epsilon / 4` (or `0.25f` when `epsilon == 0`); output
is a polyline (MOVE/LINE/CLOSE) keeping closed contours closed. `epsilon == 0` removes only
duplicate and collinear vertices, up to the rounding of float coordinates: no point of the
outline moves by more than about two units in the last place of its coordinates.
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_measure_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_measure_create(const LnvAllocator *alloc,
                                                         const LnvPathData *path,
                                                         float tolerance,
                                                         LnvPathMeasure **out_measure);
```

Copy `path`, flatten it once within `tolerance` (0 -> 0.25f; negative/non-finite -> INVALID_ARGUMENT),
and cache cumulative arc lengths (plus original curve segments for exact de Casteljau splitting).
`*out_measure = NULL` on failure.
@thread any-thread (immutable after creation; concurrent reads across threads are safe).
@ownership Caller owns `*out_measure`; free with `lnv_path_measure_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_measure_destroy`

```c
LNV_API void lnv_path_measure_destroy(LnvPathMeasure *measure);
```

Destroy `measure` (NULL is a no-op).
@thread any-thread (after all concurrent reads stop). @ownership Consumes `measure`. @return None.
@stability experimental

#### `lnv_path_measure_length`

```c
LNV_API float lnv_path_measure_length(const LnvPathMeasure *measure);
```

Return total arc length over all contours (0.0f for NULL or empty measure).
@thread any-thread (immutable). @ownership Borrows `measure`. @return Total arc length.
@stability experimental

#### `lnv_path_measure_sample`

```c
LNV_API LnvResult lnv_path_measure_sample(const LnvPathMeasure *measure,
                                          float distance,
                                          LnvPathSample *out_sample);
```

Sample position and unit tangent at arc-length `distance` in O(log n).
Finite `distance` is clamped to `[0, length]`; non-finite `distance` returns LNV_ERR_INVALID_ARGUMENT.
@thread any-thread (immutable). @ownership Borrows `measure`, writes `*out_sample`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_path_measure_segment`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_measure_segment(const LnvPathMeasure *measure,
                                                          float start_distance,
                                                          float end_distance,
                                                          bool append,
                                                          LnvPathOwned *out_path);
```

Extract sub-path over `[start_distance, end_distance]` by splitting the ORIGINAL curves
(de Casteljau), NOT the flattened polyline. Non-finite distances return LNV_ERR_INVALID_ARGUMENT;
finite `start_distance >= end_distance` yields an empty result (or no-op when `append == true`).
When a segment spans multiple contours, each contour starts with MOVE_TO; output contains no
CLOSE verbs (a closed contour's closing edge is emitted as LINE_TO).
Regardless of `append`, `out_path->alloc` MUST be NULL or equal to `measure`'s allocator;
otherwise returns LNV_ERR_INVALID_ARGUMENT.
@thread any-thread (immutable). @ownership Caller owns `*out_path`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_interpolate`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_interpolate(const LnvAllocator *alloc,
                                                      const LnvPathData *a,
                                                      const LnvPathData *b,
                                                      float t,
                                                      LnvPathOwned *out_path);
```

Linearly interpolate (or extrapolate) two paths with identical verb topology.
Accepts ANY finite `t` (supports overshoot springs/back-easing); non-finite `t` or mismatched
verb sequence returns LNV_ERR_INVALID_ARGUMENT (and resets `*out_path` to empty per contract).
Aliasing `a` or `b` with `out_path` (when existing capacity suffices) is safe via `memmove`.
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_make_polygon`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_polygon(const LnvAllocator *alloc,
                                                       const LnvPathPolygonDesc *desc,
                                                       LnvPathOwned *out_path);
```

Construct regular N-gon path (y-down, first vertex at `rotation_rad`; `corner_radius` clamped).
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_make_star`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_star(const LnvAllocator *alloc,
                                                    const LnvPathStarDesc *desc,
                                                    LnvPathOwned *out_path);
```

Construct star polygon path (y-down, first outer vertex at `rotation_rad`; `corner_radius` clamped).
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_path_make_arc`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_path_make_arc(const LnvAllocator *alloc,
                                                   const LnvPathArcDesc *desc,
                                                   LnvPathOwned *out_path);
```

Construct open arc, pie sector, or annular donut sector (cubic Bezier arcs <= 90 deg).
`inner_radius >= radius` or (`!closed_sector && inner_radius > 0`) returns LNV_ERR_INVALID_ARGUMENT.
Closed sector with `|sweep_angle_rad| >= 2*pi` produces a full circle or annulus (opposite winding).
@thread any-thread @ownership Caller owns `*out_path`; reuses capacity for matching `alloc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

## `lunivect/core/settings.h`

Lunivect Core - three-layer versioned atomic settings store (RFC-0028 §7).
SPDX-License-Identifier: MIT

Manages WORKSPACE > USER > DEFAULT configuration layers with future format
version read-only protection, unknown-key preservation, double round-trip
formatting, dirty-set merge on save, symlink-preserving atomic file writes,
and re-entrancy-safe change listeners.
@stability experimental

#### `LnvSettings`

```c
typedef struct LnvSettings LnvSettings;
```

#### `LnvSettingsLayer`

```c
typedef uint32_t LnvSettingsLayer;
```

```c
#define LNV_SETTINGS_LAYER_DEFAULT   0u
#define LNV_SETTINGS_LAYER_USER      1u
#define LNV_SETTINGS_LAYER_WORKSPACE 2u
```

#### `LnvSettingType`

```c
typedef uint32_t LnvSettingType;
```

```c
#define LNV_SETTING_NONE         0u
#define LNV_SETTING_BOOL         1u
#define LNV_SETTING_INT64        2u
#define LNV_SETTING_DOUBLE       3u
#define LNV_SETTING_STRING       4u
#define LNV_SETTING_STRING_ARRAY 5u
```

```c
#define LNV_SETTINGS_MAX_JSON_BYTES   (1024u * 1024u)
#define LNV_SETTINGS_MAX_KEYS         2048u
#define LNV_SETTINGS_MAX_KEY_BYTES    128u
#define LNV_SETTINGS_MAX_STRING_BYTES (16u * 1024u)
#define LNV_SETTINGS_MAX_ARRAY_ITEMS  256u
#define LNV_SETTINGS_MAX_LISTENERS    64u
```

#### `LnvSettingsListenerId`

```c
typedef uint64_t LnvSettingsListenerId;
```

#### `LnvSettingsLoadReport`

```c
typedef struct LnvSettingsLoadReport {
    uint32_t size;                    /* = sizeof(LnvSettingsLoadReport) */
    uint32_t loaded_format_version;
    uint32_t loaded_schema_version;
    bool file_missing;                /* true when target path did not exist (normal first run) */
    bool newer_version;               /* true when format version > 1 (file untouched, layer read-only) */
    bool read_only;                   /* true when layer cannot be saved until explicitly cleared */
    bool corrupt;                     /* true when syntax/limits/duplicate-key check failed */
    bool fell_back_to_defaults;       /* true when the layer was cleared because the load failed */
    char backup_path[512];            /* preserved .corrupt.* path when corrupt == true and writable */
    char diagnostic[256];             /* short UTF-8 error summary */
    uint32_t skipped_keys;            /* reserved for Decision E single-key tolerance */
} LnvSettingsLoadReport;
```

#### `LnvSettingsMigrateFn`

```c
typedef LnvResult (*LnvSettingsMigrateFn)(uint32_t from_schema_version, LnvSettingsLayer layer,
                                          LnvSettings *settings, void *user);
```

#### `LnvSettingsListenerFn`

```c
typedef void (*LnvSettingsListenerFn)(LnvSettings *settings, const char *key,
                                      LnvSettingsLayer effective_layer, void *user);
```

#### `LnvSettingsDesc`

```c
typedef struct LnvSettingsDesc {
    uint32_t size;                    /* = sizeof(LnvSettingsDesc) */
    uint32_t schema_version;          /* application schema version (>= 1; default 1) */
    LnvSettingsMigrateFn migrate;     /* optional migration callback */
    void *migrate_user;
} LnvSettingsDesc;
```

#### `lnv_settings_desc_default`

```c
LNV_INLINE LnvSettingsDesc lnv_settings_desc_default(void)
;
```

Returns default settings descriptor (schema_version = 1, no migration callback).
@thread any-thread
@ownership None.
@return Initialized LnvSettingsDesc value.

#### `lnv_settings_load_report_default`

```c
LNV_INLINE LnvSettingsLoadReport lnv_settings_load_report_default(void)
;
```

Returns a zeroed LnvSettingsLoadReport with size initialized.
@thread any-thread
@ownership None.
@return Initialized LnvSettingsLoadReport value.

#### `lnv_settings_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc,
                                                     LnvSettings **out_settings);
```

Creates a three-layer settings store bound to `ctx`.
@thread owner-thread
@ownership Caller owns `*out_settings` and must destroy it with `lnv_settings_destroy`.
@return LNV_OK on success, LNV_ERR_INVALID_ARGUMENT or LNV_ERR_OUT_OF_MEMORY on failure.

#### `lnv_settings_destroy`

```c
LNV_API void lnv_settings_destroy(LnvSettings *settings);
```

Destroys `settings` and releases all allocations (NULL-safe).
@thread owner-thread
@ownership Consumes `settings`.
@return None.

#### `lnv_settings_set_bool`

```c
LNV_API LnvResult lnv_settings_set_bool(LnvSettings *s, LnvSettingsLayer layer, const char *key, bool v);
```

Sets a boolean value in `layer` and marks `key` dirty for multi-instance merge.
@thread owner-thread
@ownership Copies `key`.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_set_i64`

```c
LNV_API LnvResult lnv_settings_set_i64(LnvSettings *s, LnvSettingsLayer layer, const char *key, int64_t v);
```

Sets a 64-bit signed integer value in `layer` and marks `key` dirty.
@thread owner-thread
@ownership Copies `key`.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_set_f64`

```c
LNV_API LnvResult lnv_settings_set_f64(LnvSettings *s, LnvSettingsLayer layer, const char *key, double v);
```

Sets a finite double value in `layer` (rejects NaN/Inf) and marks `key` dirty.
@thread owner-thread
@ownership Copies `key`.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_set_string`

```c
LNV_API LnvResult lnv_settings_set_string(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                          const char *utf8);
```

Sets a UTF-8 string value (<= LNV_SETTINGS_MAX_STRING_BYTES) in `layer` and marks `key` dirty.
@thread owner-thread
@ownership Copies `key` and `utf8`.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_set_string_array`

```c
LNV_API LnvResult lnv_settings_set_string_array(LnvSettings *s, LnvSettingsLayer layer, const char *key,
                                                const char *const *items, uint32_t count);
```

Sets a UTF-8 string array value (<= LNV_SETTINGS_MAX_ARRAY_ITEMS) in `layer` and marks `key` dirty.
@thread owner-thread
@ownership Copies `key` and all item strings.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_unset`

```c
LNV_API LnvResult lnv_settings_unset(LnvSettings *s, LnvSettingsLayer layer, const char *key);
```

Removes `key` from `layer`, recording an unset tombstone for merge and revealing lower layers.
@thread owner-thread
@ownership Copies `key` if a tombstone is recorded.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_clear_layer`

```c
LNV_API LnvResult lnv_settings_clear_layer(LnvSettings *s, LnvSettingsLayer layer);
```

Clears all keys, recorded changes, and any in-memory read-only lock on `layer`; the bound path stays.
The next save to the bound path replaces the whole file (see `lnv_settings_save_file`).
A file with a newer format version still cannot be overwritten.
@thread owner-thread
@ownership None.
@return LNV_OK, LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT on invalid `s`/`layer`.

#### `lnv_settings_get_type`

```c
LNV_API LnvSettingType lnv_settings_get_type(const LnvSettings *s, const char *key,
                                             LnvSettingsLayer *out_origin);
```

Queries the effective value type for `key` (WORKSPACE -> USER -> DEFAULT).
@thread owner-thread
@ownership None.
@return Effective LnvSettingType (LNV_SETTING_NONE if absent); writes `*out_origin` when non-NULL and found.

#### `lnv_settings_get_bool`

```c
LNV_API LnvResult lnv_settings_get_bool(const LnvSettings *s, const char *key, bool *out_v);
```

Reads the effective boolean value for `key`.
@thread owner-thread
@ownership None.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.

#### `lnv_settings_get_i64`

```c
LNV_API LnvResult lnv_settings_get_i64(const LnvSettings *s, const char *key, int64_t *out_v);
```

Reads the effective int64 value for `key`.
@thread owner-thread
@ownership None.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.

#### `lnv_settings_get_f64`

```c
LNV_API LnvResult lnv_settings_get_f64(const LnvSettings *s, const char *key, double *out_v);
```

Reads the effective double value for `key` (transparently widens INT64 values to double).
@thread owner-thread
@ownership None.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.

#### `lnv_settings_get_string`

```c
LNV_API LnvResult lnv_settings_get_string(const LnvSettings *s, const char *key,
                                          char *out_buf, size_t cap, size_t *out_len);
```

Reads the effective UTF-8 string for `key` using truncated-copy semantics.
Always writes `*out_len` (excluding NUL) when non-NULL and key exists with string type.
@thread owner-thread
@ownership Writes into caller-owned `out_buf`.
@return LNV_OK, LNV_ERR_LIMIT_EXCEEDED if buffer is too small, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_settings_get_string_array_count`

```c
LNV_API LnvResult lnv_settings_get_string_array_count(const LnvSettings *s, const char *key,
                                                      uint32_t *out_count);
```

Queries the element count of an effective string-array setting.
@thread owner-thread
@ownership None.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, or LNV_ERR_INVALID_DATA on type mismatch.

#### `lnv_settings_get_string_array_item`

```c
LNV_API LnvResult lnv_settings_get_string_array_item(const LnvSettings *s, const char *key,
                                                     uint32_t index, char *out_buf, size_t cap,
                                                     size_t *out_len);
```

Reads element `index` of an effective string-array setting using truncated-copy semantics.
@thread owner-thread
@ownership Writes into caller-owned `out_buf`.
@return LNV_OK, LNV_ERR_LIMIT_EXCEEDED if buffer is too small, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_settings_load_json`

```c
LNV_API LnvResult lnv_settings_load_json(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *json, size_t len,
                                         LnvSettingsLoadReport *out_report);
```

Loads a versioned JSON document into `layer` (USER or WORKSPACE only).
Skips an optional leading UTF-8 BOM. A document that cannot be read (format version > 1, corrupt
JSON, limits, duplicate keys, or out of memory) changes nothing in the layer.
On success the next save to the bound path replaces the whole file. If the `migrate` callback
fails, its result is returned: the document is loaded, but the layer is read-only.
The bound path stays in every case.
@thread owner-thread
@ownership Borrows `json` and optional `out_report` (honors `out_report->size`).
@return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or the result of a failed `migrate` callback.

#### `lnv_settings_save_json`

```c
LNV_API LnvResult lnv_settings_save_json(const LnvSettings *s, LnvSettingsLayer layer,
                                         LnvStrBuf *out_json);
```

Serializes `layer` (USER or WORKSPACE only) as versioned JSON into `out_json`,
preserving unknown keys, `max(loaded_schema_version, app_schema_version)`, and decimal points on doubles.
Rejects serialized output exceeding `LNV_SETTINGS_MAX_JSON_BYTES` with LNV_ERR_LIMIT_EXCEEDED.
@thread owner-thread
@ownership Appends to caller-owned `out_json`.
@return LNV_OK, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_load_file`

```c
LNV_API LnvResult lnv_settings_load_file(LnvSettings *s, LnvSettingsLayer layer,
                                         const char *path_utf8, LnvSettingsLoadReport *out_report);
```

Loads a versioned JSON settings file into `layer` (USER or WORKSPACE only) and binds the layer to
`path_utf8`. Afterwards the layer holds what the file holds:
- Missing file: LNV_OK, `file_missing = true`, the layer is empty.
- Format version > 1: LNV_ERR_UNSUPPORTED, the layer is empty and read-only, the file is not touched.
- Corrupt file: LNV_ERR_INVALID_DATA, the layer is empty. The file is renamed to
  `<real_path>.corrupt.<epoch_sec>` if possible, with `.2`, `.3`... behind that if the name is
  taken; behind a symbolic link it is not touched and the layer is read-only.
- File not read (I/O error or out of memory): the layer stays as it was if it is already bound to
  the same path (a failed reload), otherwise it is emptied and bound to the new path, so one
  project's settings never reach another project's file.
- `migrate` callback failed: its result is returned, the values are loaded, the layer is read-only.
@thread owner-thread
@ownership Borrows `path_utf8` and optional `out_report` (honors `out_report->size`).
@return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or the result of a failed `migrate` callback.

#### `lnv_settings_save_file`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_settings_save_file(LnvSettings *s, LnvSettingsLayer layer,
                                                        const char *path_utf8);
```

Persists `layer` atomically to `path_utf8`. The file is read again and changed, never blindly
overwritten: without a successful `clear_layer` or `load_json`, a key in the file only ever
disappears because of `unset`.
- To the bound path: writes the keys changed since the last load or save, so several running
  instances can share one file. After `clear_layer` or `load_json` the layer replaces the file.
- To any other path (an export): always merges into the file even after `clear_layer` or
  `load_json`, keeping its other keys and higher `schema_version`, writing every key of the
  layer, and removing the unset ones. The bound path and the recorded changes stay, so a later
  save to the bound path is still complete.
The bound path is the string last passed to `lnv_settings_load_file`, or to the first successful
save if nothing was loaded; paths are compared as strings. An application that moves its settings
to a new file calls `lnv_settings_load_file` once for the new path after saving there.
A corrupt file is renamed to `<real_path>.corrupt.<epoch_sec>`, or with `.2`, `.3`... behind that,
once the new content is written and flushed. A failed save changes nothing in the layer.
@thread owner-thread
@ownership Borrows `path_utf8`.
@return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_add_listener`

```c
LNV_API LnvResult lnv_settings_add_listener(LnvSettings *s, const char *key_prefix,
                                            LnvSettingsListenerFn fn, void *user,
                                            LnvSettingsListenerId *out_id);
```

Registers a change listener (`key_prefix == NULL` observes all effective changes).
@thread owner-thread
@ownership Copies `key_prefix`; caller must keep `user` valid until removed or destroyed.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_settings_remove_listener`

```c
LNV_API void lnv_settings_remove_listener(LnvSettings *s, LnvSettingsListenerId id);
```

Removes a previously registered listener (safe to call with 0 or from inside a listener callback).
@thread owner-thread
@ownership None.
@return None.

## `lunivect/core/shape_params.h`

Lunivect Core - corner shape and curvature parameters (RFC-0029 Rev 2 §2.1).
SPDX-License-Identifier: MIT

Pure value types shared by Core, Render2D, and UI without introducing any
dependency from Core onto Render2D.
@stability experimental

#### `LnvCornerShapeKind`

```c
typedef uint32_t LnvCornerShapeKind;
```

```c
#define LNV_CORNER_SHAPE_ROUND        0u /* circular arc (superellipse n = 2, CSS K = 1) */
#define LNV_CORNER_SHAPE_SQUIRCLE     1u /* continuous-curvature corner using `smoothing` [0, 1] only */
#define LNV_CORNER_SHAPE_SUPERELLIPSE 2u /* CSS corner-shape: superellipse(K), using `exponent` = n = 2^K only */
#define LNV_CORNER_SHAPE_BEVEL        3u /* straight chamfer (n = 1, CSS K = 0) */
#define LNV_CORNER_SHAPE_SCOOP        4u /* concave quarter-circle (n = 0.5, CSS K = -1) */
#define LNV_CORNER_SHAPE_NOTCH        5u /* inward right-angle notch (CSS K = -inf) */
```

#### `LnvCornerShape`

```c
typedef struct LnvCornerShape {
    uint32_t size;             /* = sizeof(LnvCornerShape) */
    float top_left;            /* DIP, >= 0, non-finite clamped to 0 */
    float top_right;
    float bottom_right;
    float bottom_left;
    LnvCornerShapeKind kind;
    float smoothing;           /* [0.0f, 1.0f] for SQUIRCLE only; 0 = circular, ~0.6 = iOS/Figma */
    float exponent;            /* superellipse n (> 0, n = 2^K) for SUPERELLIPSE only */
} LnvCornerShape;
```

Per-corner radii and corner-shape parameterization (RFC-0029 Rev 2 §2.1).
Independent of LnvCornerRadii so Core never depends on Render2D.

Parameter separation:
- `SQUIRCLE` uses `smoothing` [0, 1] exclusively (`exponent` is ignored).
- `SUPERELLIPSE` uses `exponent` = actual superellipse exponent n (> 0) exclusively
  (`smoothing` is ignored). Relationship to CSS `superellipse(K)`: n = 2^K:
    round    : K =  1    -> n = 2.0
    squircle : K =  2    -> n = 4.0
    bevel    : K =  0    -> n = 1.0
    scoop    : K = -1    -> n = 0.5
    notch    : K = -inf  -> use LNV_CORNER_SHAPE_NOTCH
    square   : K = +inf  -> sharp corner (radius 0)
- In 1.0 all four corners share one `kind` (and `smoothing`/`exponent`). CSS permits
  per-corner shapes; per-corner overrides can be appended at the tail gated by `size`
  in a future revision without breaking ABI.
@stability experimental

#### `lnv_corner_shape_default`

```c
LNV_INLINE LnvCornerShape lnv_corner_shape_default(float r)
;
```

Default-initialized LnvCornerShape (size set, circular corners of radius `r`).
@thread any-thread
@ownership Pure value.
@return Default LnvCornerShape value.
@stability experimental

#### `lnv_corner_shape_from_css_superellipse`

```c
LNV_INLINE LnvCornerShape lnv_corner_shape_from_css_superellipse(float r, float k)
;
```

Construct an LnvCornerShape from uniform radius `r` and CSS `superellipse(k)` parameter `k`
(`exponent = 2^k`). Special cases:
- `k == -inf` -> `LNV_CORNER_SHAPE_NOTCH` (preserves clamped `r`).
- `k == +inf` -> sharp 90-degree corner (`LNV_CORNER_SHAPE_ROUND`, radii = 0).
- `NaN`       -> `LNV_CORNER_SHAPE_ROUND` (`exponent = 2.0f`, clamped `r`).
- Finite `k`  -> `LNV_CORNER_SHAPE_SUPERELLIPSE` with `exponent` clamped to [0.0625f, 64.0f].
@thread any-thread
@ownership Pure value.
@return Constructed LnvCornerShape value.
@stability experimental

#### `lnv_corner_smoothing_to_exponent`

```c
LNV_API float lnv_corner_smoothing_to_exponent(float smoothing);
```

Map Figma-style smoothing `s` in [0, 1] to an approximate superellipse exponent n >= 2
for analytical SDF/shadow approximations ONLY (NOT for clipping/fill/stroke geometry).
Matches the 45-degree midpoint when paired with effective corner reach L_eff = (1 + s) * R:
  n(s) = -1 / log2(1 - (1 - 1/sqrt(2)) / (1 + s))
  (s = 0 -> n = 2.0, s = 0.6 -> n ~= 3.428, s = 1.0 -> n ~= 4.377).
Measured symmetric Hausdorff deviation vs exact Figma cubic Bezier corner:
  - with L_eff = (1 + s) * R: <= 1.65% of R at s = 0.6, <= 1.81% of R over s in [0, 1].
  - WARNING: using n with unscaled L = R deviates up to 23.1% of R at s = 1.0.
Non-finite inputs clamp to s = 0 (n = 2.0f).
@thread any-thread
@ownership Pure value.
@return Finite exponent >= 2.0f.
@stability experimental

## `lunivect/core/text.h`

Lunivect Core - strings, UTF-8/UTF-16 encoding, hashing, string interning.
SPDX-License-Identifier: MIT

This is the encoding layer only. Grapheme clusters, line breaking, bidi etc. belong to
the Text module.
@stability stable

#### `lnv_str_from_cstr`

```c
LNV_API LnvStr lnv_str_from_cstr(const char *s);
```

View of a NUL-terminated string (NULL -> empty view). @thread any-thread @ownership Borrows `s`. @return View referencing `s`.

#### `lnv_str_eq`

```c
LNV_API bool lnv_str_eq(LnvStr a, LnvStr b);
```

@thread any-thread @ownership Borrows string views. @return true if byte-equal, false otherwise.

#### `lnv_str_cmp`

```c
LNV_API int lnv_str_cmp(LnvStr a, LnvStr b);
```

Byte-wise ordering. @thread any-thread @ownership Borrows string views. @return <0, 0, or >0.

#### `lnv_str_cmp_natural`

```c
LNV_API int lnv_str_cmp_natural(LnvStr a, LnvStr b);
```

Order for names that people read: "track 2" before "track 10". Runs of the digits 0-9 are compared as numbers of any
length, A-Z like a-z, everything else by code point. Names that are equal by these rules are ordered byte by byte, so
0 means identical and sorting always gives the same result.
Not the order of a language: Chinese is ordered by code point, not by pinyin.
@thread any-thread
@ownership Borrows both views.
@return <0, 0, or >0.
@stability experimental

#### `lnv_str_starts_with`

```c
LNV_API bool lnv_str_starts_with(LnvStr s, LnvStr prefix);
```

@thread any-thread @ownership Borrows string views. @return true if `s` starts with `prefix`.

#### `lnv_str_ends_with`

```c
LNV_API bool lnv_str_ends_with(LnvStr s, LnvStr suffix);
```

@thread any-thread @ownership Borrows string views. @return true if `s` ends with `suffix`.

#### `lnv_str_find`

```c
LNV_API size_t lnv_str_find(LnvStr s, LnvStr needle);
```

@thread any-thread @ownership Borrows string views. @return Byte offset of the first occurrence, or SIZE_MAX.

#### `lnv_str_find_char`

```c
LNV_API size_t lnv_str_find_char(LnvStr s, char c);
```

@thread any-thread @ownership Borrows `s`. @return Byte offset of the first occurrence, or SIZE_MAX.

#### `lnv_str_slice`

```c
LNV_API LnvStr lnv_str_slice(LnvStr s, size_t begin, size_t end);
```

Sub-view clamped to the string bounds. @thread any-thread @ownership Borrows `s`. @return Clamped sub-view.

#### `LnvStrBuf`

```c
typedef struct LnvStrBuf {
    char *data;        /* NULL until first append */
    size_t len;
    size_t capacity;   /* bytes allocated including the terminator */
    const LnvAllocator *allocator;
} LnvStrBuf;
```

---- Growable string buffer (always NUL-terminated once non-empty) -------------

#### `lnv_strbuf_init`

```c
LNV_API void lnv_strbuf_init(LnvStrBuf *b, const LnvAllocator *allocator);
```

@thread owner-thread (unsynchronized) @ownership Initializes caller-owned `b`; `allocator` (if non-NULL) must outlive `b`. @return None.

#### `lnv_strbuf_destroy`

```c
LNV_API void lnv_strbuf_destroy(LnvStrBuf *b);
```

@thread owner-thread (unsynchronized) @ownership Releases storage owned by `b`. @return None.

#### `lnv_strbuf_clear`

```c
LNV_API void lnv_strbuf_clear(LnvStrBuf *b);
```

@thread owner-thread (unsynchronized) @ownership Borrows `b`. @return None.

#### `lnv_strbuf_reserve`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_strbuf_reserve(LnvStrBuf *b, size_t len);
```

@thread owner-thread (unsynchronized) @ownership Borrows `b`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_strbuf_append`

```c
LNV_API LnvResult lnv_strbuf_append(LnvStrBuf *b, LnvStr s);
```

`s` may be a part of `b`. @thread owner-thread (unsynchronized) @ownership Copies bytes from `s` into `b`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_strbuf_append_cstr`

```c
LNV_API LnvResult lnv_strbuf_append_cstr(LnvStrBuf *b, const char *s);
```

`s` may be a part of `b`. @thread owner-thread (unsynchronized) @ownership Copies bytes from `s` into `b`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_strbuf_append_char`

```c
LNV_API LnvResult lnv_strbuf_append_char(LnvStrBuf *b, char c);
```

@thread owner-thread (unsynchronized) @ownership Borrows `b`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_strbuf_appendf`

```c
LNV_API LnvResult lnv_strbuf_appendf(LnvStrBuf *b, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
```

Neither `fmt` nor a string argument may be a part of `b`. @thread owner-thread (unsynchronized) @ownership Borrows `b` and `fmt`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_strbuf_appendfv`

```c
LNV_API LnvResult lnv_strbuf_appendfv(LnvStrBuf *b, const char *fmt, va_list args) LNV_PRINTF_FORMAT(2, 0);
```

Neither `fmt` nor a string argument may be a part of `b`. @thread owner-thread (unsynchronized) @ownership Borrows `b` and `fmt`; caller owns `args`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.

#### `lnv_strbuf_cstr`

```c
LNV_API const char *lnv_strbuf_cstr(const LnvStrBuf *b);
```

Always returns a valid NUL-terminated string ("" when empty). @thread owner-thread (unsynchronized) @ownership Returned pointer is borrowed from `b`. @return NUL-terminated C string.

#### `lnv_strbuf_view`

```c
LNV_INLINE LnvStr lnv_strbuf_view(const LnvStrBuf *b);
```

```c
#define LNV_REPLACEMENT_CHAR 0xFFFDu
```

---- UTF-8 -----------------------------------------------------------------------

#### `lnv_utf8_decode`

```c
LNV_API uint32_t lnv_utf8_decode(const char *s, size_t len, size_t *offset);
```

Decode one code point starting at *offset and advance *offset. Invalid input yields
U+FFFD and advances past the maximal invalid subpart (Unicode / WHATWG semantics), so a
decoding loop always terminates. Requires *offset < len.
@thread any-thread
@ownership Borrows `s`; updates caller-owned `*offset`.
@return Decoded Unicode scalar value or `LNV_REPLACEMENT_CHAR`.

#### `lnv_utf8_encode`

```c
LNV_API size_t lnv_utf8_encode(uint32_t cp, char out[4]);
```

Encode `cp` into out (4 bytes available). Surrogates/out-of-range encode U+FFFD. @thread any-thread @ownership Writes caller-owned `out`. @return bytes written (1..4).

#### `lnv_utf8_validate`

```c
LNV_API bool lnv_utf8_validate(const char *s, size_t len, size_t *out_error_offset);
```

@thread any-thread @ownership Borrows `s`; writes optional `*out_error_offset`. @return true if valid; otherwise `*out_error_offset` (may be NULL) receives the first bad byte offset.

#### `lnv_utf8_count`

```c
LNV_API size_t lnv_utf8_count(const char *s, size_t len);
```

@thread any-thread @ownership Borrows `s`. @return Number of decoded code points (invalid sequences counted as U+FFFD).

#### `lnv_utf8_sanitize`

```c
LNV_API LnvResult lnv_utf8_sanitize(const char *s, size_t len, LnvStrBuf *out);
```

Append `s` to `out`, replacing invalid sequences with U+FFFD. @thread owner-thread (`out` unsynchronized) @ownership Borrows `s`, appends into `out`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.

#### `lnv_utf8_to_utf16`

```c
LNV_API LnvResult lnv_utf8_to_utf16(const char *s, size_t len, uint16_t *out, size_t out_cap, size_t *out_len);
```

Strict UTF-8 -> UTF-16. Invalid UTF-8 -> LNV_ERR_INVALID_DATA. *out_len always receives the
required length (uint16 units, no terminator). Pass out = NULL to query the length (LNV_OK);
a non-NULL `out` that is too small yields LNV_ERR_LIMIT_EXCEEDED (contents unspecified).
@thread any-thread
@ownership Borrows `s`; writes caller-owned `out` and `*out_len`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, or LNV_ERR_LIMIT_EXCEEDED.

#### `lnv_utf16_to_utf8`

```c
LNV_API LnvResult lnv_utf16_to_utf8(const uint16_t *s, size_t len, char *out, size_t out_cap, size_t *out_len);
```

Strict UTF-16 -> UTF-8 (unpaired surrogates -> LNV_ERR_INVALID_DATA). Same buffer contract as above. @thread any-thread @ownership Borrows `s`; writes caller-owned `out` and `*out_len`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, or LNV_ERR_LIMIT_EXCEEDED.

#### `lnv_hash_u64`

```c
LNV_INLINE uint64_t lnv_hash_u64(uint64_t x)
;
```

64-bit finalizer (SplitMix64).

#### `lnv_hash_bytes`

```c
LNV_API uint64_t lnv_hash_bytes(const void *data, size_t len, uint64_t seed);
```

Hash of a byte range. Use a random seed for maps keyed by untrusted input. @thread any-thread @ownership Borrows `data`. @return 64-bit hash value.

#### `lnv_crc32c_update`

```c
LNV_API uint32_t lnv_crc32c_update(uint32_t crc, const void *data, size_t len);
```

Update a running Castagnoli CRC32C checksum (polynomial 0x82F63B78, reflected, iSCSI / RFC 3720)
with `len` bytes from `data`. Pass `crc = 0u` for the first chunk; the returned value is already
finalized so `lnv_crc32c_update(0u, data, len) == lnv_crc32c(data, len)` and multi-chunk streaming
equals one-shot computation bit-for-bit. Returns `crc` unchanged if `data == NULL` or `len == 0`.

@thread any-thread (pure, stateless)
@ownership Borrows `data` for the call.
@return Updated CRC32C value.
@stability stable

#### `lnv_crc32c`

```c
LNV_API uint32_t lnv_crc32c(const void *data, size_t len);
```

Compute Castagnoli CRC32C over `len` bytes (`lnv_crc32c("123456789", 9) == 0xE3069283u`).
Returns 0u when `data == NULL` or `len == 0`.

@thread any-thread (pure, stateless)
@ownership Borrows `data` for the call.
@return CRC32C value.
@stability stable

#### `LnvStrIntern`

```c
typedef struct LnvStrIntern {
    LnvArena arena_;
    LnvHashMapU64 map_;   /* hash -> first entry index + 1 */
    LnvVec entries_;      /* LnvStrInternEntry_ */
    uint64_t seed_;
} LnvStrIntern;
```

Maps equal strings to the same small id (1-based; 0 = none). Not synchronized.

#### `lnv_str_intern_init`

```c
LNV_API void lnv_str_intern_init(LnvStrIntern *in, const LnvAllocator *allocator, uint64_t seed);
```

@thread owner-thread (unsynchronized) @ownership Initializes caller-owned `in`; `allocator` (if non-NULL) must outlive `in`. @return None.

#### `lnv_str_intern_destroy`

```c
LNV_API void lnv_str_intern_destroy(LnvStrIntern *in);
```

@thread owner-thread (unsynchronized) @ownership Releases storage owned by `in`. @return None.

#### `lnv_str_intern`

```c
LNV_API LnvResult lnv_str_intern(LnvStrIntern *in, LnvStr s, uint32_t *out_id);
```

@param out_id Receives the id (stable for the lifetime of the table). @thread owner-thread (unsynchronized) @ownership Copies `s` into `in`; writes `*out_id`. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_LIMIT_EXCEEDED.

#### `lnv_str_intern_find`

```c
LNV_API uint32_t lnv_str_intern_find(const LnvStrIntern *in, LnvStr s);
```

@thread owner-thread (unsynchronized) @ownership Borrows `in` and `s`. @return Id or 0 if not interned.

#### `lnv_str_intern_get`

```c
LNV_API LnvStr lnv_str_intern_get(const LnvStrIntern *in, uint32_t id);
```

@thread owner-thread (unsynchronized) @ownership Returned view is borrowed from `in` until destroy. @return The string (NUL-terminated storage) or an empty view for an invalid id.

#### `lnv_str_intern_count`

```c
LNV_API uint32_t lnv_str_intern_count(const LnvStrIntern *in);
```

@thread owner-thread (unsynchronized) @ownership Borrows `in`. @return Number of interned strings.

#### `lnv_parse_f64`

```c
LNV_API LnvResult lnv_parse_f64(const char *str, size_t len, double *out_value, size_t *out_consumed);
```

Parse a decimal floating-point number from `str[0..len)` using the "C" locale regardless of
the process LC_NUMERIC. Does not require NUL termination and does not skip leading whitespace.
Accepts `[+|-] (digits [. digits] | . digits) [(e|E) [+|-] digits]` up to 127 bytes; rejects
`inf`, `infinity`, `nan`, hex floats, and locale comma decimal separators (stopping before
unconsumed characters and reporting bytes consumed in `*out_consumed` when non-NULL).
Underflow rounds to `±0.0` and returns `LNV_OK`.

@param str          Input byte slice (borrowed; need not be NUL-terminated).
@param len          Maximum bytes to inspect from `str`.
@param out_value    Receives the parsed value (set to `0.0` on error, or `±HUGE_VAL` on overflow).
@param out_consumed Optional; receives the number of bytes consumed (`0` on `INVALID_ARGUMENT`/`INVALID_DATA`).
@thread any-thread
@ownership Borrows `str` for the call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL `str` or `out_value`),
        LNV_ERR_INVALID_DATA (empty slice, no decimal number at `str`, `inf`/`nan`, or token > 127 B),
        LNV_ERR_LIMIT_EXCEEDED (overflow; `±HUGE_VAL` is still written to `*out_value`).
@stability stable

#### `lnv_format_f64`

```c
LNV_API LnvResult lnv_format_f64(double value, int significant_digits, char *buf, size_t cap, size_t *out_len);
```

Format a finite `double` with `"%.*g"` semantics using the "C" locale (`'.'` decimal point
regardless of the process LC_NUMERIC). Output is NUL-terminated on `LNV_OK`.
Non-finite values (`NaN`, `±Inf`) and `significant_digits` outside `[1, 17]` are rejected.

@param value              Finite floating-point value to format.
@param significant_digits Precision passed to `"%.*g"` (`1..17`).
@param buf                Destination buffer (may be NULL only when `cap == 0` and `out_len != NULL` to query length).
@param cap                Capacity of `buf` in bytes, including space for the NUL terminator.
@param out_len            Optional; receives formatted length excluding NUL (including required length on `LNV_ERR_LIMIT_EXCEEDED`).
@thread any-thread
@ownership Writes to caller-owned `buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (non-finite `value`, `significant_digits` not in `1..17`, or invalid `buf`/`cap`),
        LNV_ERR_LIMIT_EXCEEDED (`cap` too small for output + NUL; `*out_len` receives required length excluding NUL).
@stability stable

## `lunivect/core/thread.h`

Lunivect Core - threads and synchronization primitives.
SPDX-License-Identifier: MIT

Why not <threads.h>: unavailable or incomplete on MSVC and Apple platforms.
Mutex and condition variable live in caller-provided storage (no allocation), so they
can be embedded in other structures. They are not recursive.
@stability stable

#### `LnvMutex`

```c
typedef union LnvMutex {
    unsigned char storage_[64];
    uint64_t align_u64_;
    void *align_ptr_;
    double align_double_;
} LnvMutex;
```

Opaque storage large enough for SRWLOCK / pthread_mutex_t (checked in thread.c).

#### `LnvCondVar`

```c
typedef union LnvCondVar {
    unsigned char storage_[64];
    uint64_t align_u64_;
    void *align_ptr_;
    double align_double_;
} LnvCondVar;
```

#### `lnv_mutex_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_mutex_init(LnvMutex *mutex);
```

Must be destroyed with lnv_mutex_destroy. @thread any-thread @ownership Initializes caller-owned `mutex`. @return LNV_OK or LNV_ERR_UNSUPPORTED.

#### `lnv_mutex_destroy`

```c
LNV_API void lnv_mutex_destroy(LnvMutex *mutex);
```

@thread any-thread (exclusive; no thread holding or waiting on `mutex`) @ownership Releases resources held by `mutex`. @return None.

#### `lnv_mutex_lock`

```c
LNV_API void lnv_mutex_lock(LnvMutex *mutex);
```

@thread any-thread @ownership Borrows `mutex`. @return None.

#### `lnv_mutex_try_lock`

```c
LNV_API bool lnv_mutex_try_lock(LnvMutex *mutex);
```

@thread any-thread @ownership Borrows `mutex`. @return true if lock was acquired, false otherwise.

#### `lnv_mutex_unlock`

```c
LNV_API void lnv_mutex_unlock(LnvMutex *mutex);
```

@thread any-thread (owning lock holder) @ownership Borrows `mutex`. @return None.

#### `lnv_cond_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_cond_init(LnvCondVar *cond);
```

@thread any-thread @ownership Initializes caller-owned `cond`. @return LNV_OK or LNV_ERR_UNSUPPORTED.

#### `lnv_cond_destroy`

```c
LNV_API void lnv_cond_destroy(LnvCondVar *cond);
```

@thread any-thread (exclusive; no waiters) @ownership Releases resources held by `cond`. @return None.

#### `lnv_cond_wait`

```c
LNV_API void lnv_cond_wait(LnvCondVar *cond, LnvMutex *mutex);
```

Atomically unlocks `mutex` and waits. Spurious wake-ups are possible; always wait in a loop. @thread any-thread (holding `mutex`) @ownership Borrows `cond` and `mutex`. @return None.

#### `lnv_cond_wait_timeout`

```c
LNV_API LnvResult lnv_cond_wait_timeout(LnvCondVar *cond, LnvMutex *mutex, int64_t timeout_ns);
```

Waits at most `timeout_ns` (monotonic). @thread any-thread (holding `mutex`) @ownership Borrows `cond` and `mutex`. @return LNV_OK if signalled (or spurious), LNV_ERR_TIMEOUT otherwise.

#### `lnv_cond_signal`

```c
LNV_API void lnv_cond_signal(LnvCondVar *cond);
```

@thread any-thread @ownership Borrows `cond`. @return None.

#### `lnv_cond_broadcast`

```c
LNV_API void lnv_cond_broadcast(LnvCondVar *cond);
```

@thread any-thread @ownership Borrows `cond`. @return None.

#### `LnvSemaphore`

```c
typedef struct LnvSemaphore {
    LnvMutex mutex_;
    LnvCondVar cond_;
    uint32_t count_;
} LnvSemaphore;
```

Counting semaphore built on a mutex and a condition variable. Not for real-time threads.

#### `lnv_semaphore_init`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_semaphore_init(LnvSemaphore *sem, uint32_t initial_count);
```

@thread any-thread @ownership Initializes caller-owned `sem`. @return LNV_OK or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_semaphore_destroy`

```c
LNV_API void lnv_semaphore_destroy(LnvSemaphore *sem);
```

Precondition: no thread is waiting. @thread any-thread (exclusive) @ownership Releases resources held by `sem`. @return None.

#### `lnv_semaphore_post`

```c
LNV_API void lnv_semaphore_post(LnvSemaphore *sem, uint32_t count);
```

Add `count` permits and wake up to `count` waiters. The count saturates at UINT32_MAX. @thread any-thread @ownership Borrows `sem`. @return None.

#### `lnv_semaphore_wait`

```c
LNV_API void lnv_semaphore_wait(LnvSemaphore *sem);
```

Take one permit, blocking until one is available. @thread any-thread @ownership Borrows `sem`. @return None.

#### `lnv_semaphore_try_wait`

```c
LNV_API bool lnv_semaphore_try_wait(LnvSemaphore *sem);
```

Take one permit if available without blocking. @thread any-thread @ownership Borrows `sem`. @return true if a permit was taken, false otherwise.

#### `lnv_semaphore_wait_timeout`

```c
LNV_API LnvResult lnv_semaphore_wait_timeout(LnvSemaphore *sem, int64_t timeout_ns);
```

Take one permit, waiting at most `timeout_ns`. @thread any-thread @ownership Borrows `sem`. @return LNV_OK or LNV_ERR_TIMEOUT.

#### `LnvOnce`

```c
typedef struct LnvOnce { LnvAtomicU32 state_; } LnvOnce;
```

One-time initialization. Zero-initialize: LnvOnce once = LNV_ONCE_INIT;

```c
#define LNV_ONCE_INIT {{0u}}
```

#### `lnv_once`

```c
LNV_API void lnv_once(LnvOnce *once, void (*fn)(void *user), void *user);
```

Runs `fn(user)` exactly once across all threads; other callers wait until it finished. @thread any-thread @ownership Borrows `once` and `user`. @return None.

#### `LnvThread`

```c
typedef struct LnvThread LnvThread;
```

Threads

#### `LnvThreadFn`

```c
typedef void (*LnvThreadFn)(void *user);
```

#### `lnv_thread_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_thread_create(const LnvAllocator *allocator, LnvThreadFn fn, void *user,
                                                   const char *name, LnvThread **out_thread);
```

Start a thread running fn(user).
@param allocator  Used for the thread record; NULL = default allocator.
@param name       Optional debug name (UTF-8), applied to the new thread.
@param out_thread Receives the thread; must be joined with lnv_thread_join exactly once.
@ownership Caller owns `*out_thread`; join with `lnv_thread_join`. `allocator` (if non-NULL) must outlive it.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (thread creation failed).
@thread any-thread

#### `lnv_thread_join`

```c
LNV_API void lnv_thread_join(LnvThread *thread);
```

Wait for the thread to finish and release it. Accepts NULL. @thread any-thread (not the thread itself; join exactly once) @ownership Consumes `thread`. @return None.

#### `lnv_thread_current_id`

```c
LNV_API uint64_t lnv_thread_current_id(void);
```

Operating-system thread id of the calling thread (stable for its lifetime, never 0). @thread any-thread @ownership None. @return Non-zero OS thread id.

#### `lnv_thread_set_current_name`

```c
LNV_API void lnv_thread_set_current_name(const char *name);
```

Set the debug name of the calling thread (best effort, may be truncated by the OS). @thread any-thread @ownership Borrows `name`. @return None.

#### `lnv_thread_yield`

```c
LNV_API void lnv_thread_yield(void);
```

Yield execution to another runnable thread. @thread any-thread @ownership None. @return None.

#### `LnvThreadPriority`

```c
typedef uint32_t LnvThreadPriority;
```

Scheduling hints (docs/architecture/08-threading.md §6).

```c
#define LNV_THREAD_PRIORITY_LOW 0u      /* background work, e.g. job workers */
#define LNV_THREAD_PRIORITY_NORMAL 1u
#define LNV_THREAD_PRIORITY_HIGH 2u     /* latency-sensitive UI/render threads */
#define LNV_THREAD_PRIORITY_AUDIO 3u    /* real-time audio: MMCSS "Pro Audio" / SCHED_FIFO */
```

#### `lnv_thread_set_current_priority`

```c
LNV_API LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority);
```

Apply a priority hint to the calling thread. Best effort: on failure the thread keeps its
previous priority and the caller decides whether to log the downgrade.
Mechanisms: Windows SetThreadPriority, MMCSS for AUDIO; Linux per-thread nice value, SCHED_FIFO
for AUDIO; Android per-thread nice value (AUDIO = -16); Apple platforms pthread_set_qos_class_self_np
(AUDIO uses QOS_CLASS_USER_INTERACTIVE).
@ownership Value arguments; affects only the calling thread.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED (needs a privilege the process
        lacks, e.g. RLIMIT_RTPRIO for SCHED_FIFO), LNV_ERR_UNSUPPORTED (no mechanism on this platform).
@thread any-thread (affects only the calling thread)

#### `LnvCpuInfo`

```c
typedef struct LnvCpuInfo {
    uint32_t logical_cores;    /* CPUs this process may run on; always >= 1 */
    uint32_t physical_cores;   /* 0 if the platform does not report it */
} LnvCpuInfo;
```

#### `lnv_cpu_info`

```c
LNV_API LnvCpuInfo lnv_cpu_info(void);
```

Processor counts, queried from the OS on each call. @thread any-thread @ownership None. @return Value `LnvCpuInfo`.

## `lunivect/core/time.h`

Lunivect Core - monotonic time and clock-domain mapping.
SPDX-License-Identifier: MIT

See docs/multimedia/01-time-and-clocks.md. H = host monotonic clock in nanoseconds.
@stability stable

#### `lnv_time_now_ns`

```c
LNV_API int64_t lnv_time_now_ns(void);
```

Host monotonic clock in nanoseconds (QPC / CLOCK_MONOTONIC). @thread any-thread @ownership None. @return Monotonic timestamp in nanoseconds.

#### `lnv_sleep_ns`

```c
LNV_API void lnv_sleep_ns(int64_t ns);
```

Sleep at least `ns` nanoseconds (granularity is OS-dependent, often ~1 ms). @thread any-thread @ownership None. @return None.

```c
#define LNV_NS_PER_MS 1000000ll
#define LNV_NS_PER_SEC 1000000000ll
```

```c
#define LNV_CLOCK_MAP_MAX_SAMPLES 256
```

---- Clock map -------------------------------------------------------------------
Linear mapping between H and another clock X (e.g. audio frames):
    x(h) = anchor_x + (h - anchor_h) * rate
fed by (h, x) observations. The fit is a robust least-squares line over a time window.
Small corrections are slewed (continuous, rate-limited); large errors or explicit
resets jump and increment `generation` so consumers can reset their own state.

#### `LnvClockMap`

```c
typedef struct LnvClockMap {
    /* current mapping (read these through the functions below) */
    int64_t anchor_h_ns;
    double anchor_x;
    double rate;              /* x units per ns currently applied (fitted rate + slew correction) */
    double fitted_rate;       /* last fitted rate (diagnostics) */
    uint32_t generation;
    double residual_ns;       /* RMS residual of the last fit, in ns */
    /* configuration (set by init; may be adjusted before the first observation) */
    double nominal_rate;
    int64_t window_ns;        /* observations older than this are dropped (default 2 s) */
    double jump_threshold_ns; /* corrections above this jump instead of slewing (default 2 ms) */
    int64_t slew_ns;          /* time over which a correction is absorbed (default 500 ms) */
    double max_rate_dev;      /* max relative deviation from the fitted rate while slewing (default 0.005) */
    double max_drift;         /* fitted rate is clamped to nominal * (1 +- max_drift) (default 0.001 = 1000 ppm) */
    uint32_t warmup_samples;  /* until this many observations, the mapping follows the fit directly
                                 without counting jumps (default 24) */
    /* observation ring */
    int64_t sample_h_[LNV_CLOCK_MAP_MAX_SAMPLES];
    double sample_x_[LNV_CLOCK_MAP_MAX_SAMPLES];
    uint32_t sample_head_;
    uint32_t sample_count_;
    uint32_t rejected_count_;
} LnvClockMap;
```

#### `lnv_clock_map_init`

```c
LNV_API void lnv_clock_map_init(LnvClockMap *m, double nominal_rate);
```

@param nominal_rate Expected x units per nanosecond (e.g. 48000.0 / 1e9 for audio frames). @thread owner-thread (unsynchronized) @ownership Initializes caller-owned `m`. @return None.

#### `lnv_clock_map_reset`

```c
LNV_API void lnv_clock_map_reset(LnvClockMap *m, int64_t h_ns, double x);
```

Discontinuity (seek, device change): forget history, anchor at (h, x), generation + 1. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return None.

#### `lnv_clock_map_observe`

```c
LNV_API void lnv_clock_map_observe(LnvClockMap *m, int64_t h_ns, double x);
```

Add an observation. Observations must have non-decreasing h; others are rejected. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return None.

#### `lnv_clock_map_from_h`

```c
LNV_API double lnv_clock_map_from_h(const LnvClockMap *m, int64_t h_ns);
```

X at host time h. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return Mapped clock coordinate X.

#### `lnv_clock_map_to_h`

```c
LNV_API int64_t lnv_clock_map_to_h(const LnvClockMap *m, double x);
```

Host time at which X reaches x. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return Mapped host timestamp in nanoseconds.

## `lunivect/core/transfer.h`

Lunivect Core - content that goes from one place to another: dragging and the clipboard (RFC-0040).
SPDX-License-Identifier: MIT

Shared by Platform and UI, which do not depend on each other. An offer names the types that somebody can have and
makes the content when it is asked for. A drop input is a drag of the system over a window.
@stability experimental

```c
#define LNV_TRANSFER_MAX_TYPES    64u                    /* more types than this: the first 64 count */
#define LNV_TRANSFER_MAX_TYPE_LEN 128u                   /* bytes of a type name */
#define LNV_TRANSFER_MAX_BYTES    (64u * 1024u * 1024u)  /* one content */
#define LNV_TRANSFER_MAX_FILES    65536u                 /* files in one content */
```

#### `LnvDataOffer`

```c
typedef struct LnvDataOffer {
    uint32_t size;                     /* = sizeof(LnvDataOffer) */
    uint32_t type_count;               /* 1 .. LNV_TRANSFER_MAX_TYPES */
    const char *const *types;
    LnvResult (*provide)(void *user, const char *type, LnvStrBuf *out);
    void (*release)(void *user);
    void *user;
    LnvResult (*make_files)(void *user);   /* default NULL: the files are there; read only when `size` covers it */
} LnvDataOffer;
```

Content that is made when somebody asks for it. Used for dragging and for the clipboard.
`types` are MIME types, best first. Two have a meaning on every platform:
  "text/plain"    UTF-8 text
  "text/uri-list" files, as file: URLs separated by CRLF (RFC 2483)
`provide` appends the content of one type to `out`. It runs on the platform thread, possibly in the middle of an
event of the application: it may read application data, but not change the UI, the clipboard or a drag, and not
wait for the user. It may run several times or never, and long before anything is dropped: the Explorer asks for the
files as soon as the pointer comes over one of its windows. After a failure the receiver gets nothing for that type.
`make_files` (optional) is for programs that first have to make the files, such as those in an archive: `provide` may
give "text/uri-list" the names of files that are not there yet then. It runs under the same rules, at most once, when
the receiver is about to open them: when a drag was dropped somewhere and somebody has asked for the files, or after
`provide` when they are pasted. All of them have to be there when it returns. After a failure nothing was dropped or
pasted. Where a clipboard cannot ask later, that is right after they were copied.
`release` (optional) runs exactly once, when nobody can ask any more.
A function that takes an offer owns it after LNV_OK and calls `release` later; after an error it does not own it
and `release` does not run. The array `types` and its strings are copied.
@stability experimental

#### `lnv_data_offer_default`

```c
LNV_INLINE LnvDataOffer lnv_data_offer_default(void)
;
```

Return an empty LnvDataOffer with `size = sizeof(LnvDataOffer)`.
@thread any-thread
@ownership None.
@return The offer by value.
@stability experimental

#### `LnvDropPhase`

```c
typedef uint32_t LnvDropPhase;
```

What happens to a drag of the system over a window. @stability experimental

```c
#define LNV_DROP_PHASE_OVER  0u        /* entered, moved, or the modifier keys changed */
#define LNV_DROP_PHASE_LEAVE 1u        /* left the window, or cancelled */
#define LNV_DROP_PHASE_DROP  2u        /* released, and the content is here (or has failed) */
```

#### `LnvDropInput`

```c
typedef struct LnvDropInput {
    uint32_t size;                     /* = sizeof(LnvDropInput) */
    LnvDropPhase phase;
    uint64_t window_id;
    LnvVec2 position;                  /* in the window, DIP */
    LnvKeyMods mods;
    LnvDragAction allowed;             /* by the source; COPY when the system does not tell. With `session`: to other programs,
                                        * lnv_ui_drop_input knows itself what its own windows may do */
    LnvDragAction proposed;            /* by the system, one of `allowed`; NONE: it does not tell */
    const char *const *types;          /* MIME types, best first */
    uint32_t type_count;
    void *session;                     /* what the program that receives it gave the system when it started this very
                                        * drag itself; NULL: the drag comes from another program */
    /* DROP: the content of the type that the last reply asked for */
    LnvResult result;                  /* not LNV_OK: it could not be fetched, there is no data */
    const char *type;                  /* one of `types`; not NULL when `result` is LNV_OK, unless `session` is set */
    const uint8_t *data;
    size_t data_size;
    const char *const *files;          /* "text/uri-list": the local files, checked, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;                  /* entries that are not local files, or whose name is not valid Unicode */
} LnvDropInput;
```

A drag of the system over a window. Pointers are valid during the call that gets it.
@stability experimental

#### `lnv_drop_input_default`

```c
LNV_INLINE LnvDropInput lnv_drop_input_default(void)
;
```

Return an empty LnvDropInput (OVER, no types) with `size = sizeof(LnvDropInput)`.
@thread any-thread
@ownership None.
@return The input by value.
@stability experimental

#### `LnvDropReply`

```c
typedef struct LnvDropReply {
    LnvDragAction action;
    uint32_t type;
} LnvDropReply;
```

The answer to an LnvDropInput.
OVER: `action` NONE refuses; `type` is an index into `types`, the content to fetch when it is released.
DROP: `action` is what was done with the content; NONE: nothing, which it always is when LnvDropInput.result is not LNV_OK.
@stability experimental

#### `LnvDropFn`

```c
typedef void (*LnvDropFn)(void *user, const LnvDropInput *in, LnvDropReply *out);
```

Receives drags of the system. Answer in `out` before returning. @stability experimental

## `lunivect/core/undo.h`

Lunivect Core - document-level undo/redo stack (RFC-0028 §6).
SPDX-License-Identifier: MIT

Manages command history with ownership transfer solely on LNV_OK push,
coalescing across identical merge_id values, nestable transaction groups
with reverse-rollback on partial failure, whole-group eviction, and clean-state
tracking. Bound to its LnvContext's owner thread and allocator.
@stability experimental

#### `LnvUndoStack`

```c
typedef struct LnvUndoStack LnvUndoStack;
```

```c
#define LNV_UNDO_MAX_GROUP_DEPTH      16u
#define LNV_UNDO_MAX_LABEL_BYTES      256u
#define LNV_UNDO_DEFAULT_MAX_BYTES    (64u * 1024u * 1024u)
#define LNV_UNDO_DEFAULT_MAX_ENTRIES  4096u
```

#### `LnvUndoPushFlags`

```c
typedef uint32_t LnvUndoPushFlags;
```

```c
#define LNV_UNDO_PUSH_EXECUTE         0u   /* call redo() on push; if redo() fails, do not push */
#define LNV_UNDO_PUSH_ALREADY_APPLIED 0x1u /* mutation already applied; record without calling redo() */
```

#### `LnvUndoCommandVtbl`

```c
typedef struct LnvUndoCommandVtbl {
    uint32_t size;                    /* = sizeof(LnvUndoCommandVtbl) */
    LnvResult (*redo)(void *cmd_user);
    LnvResult (*undo)(void *cmd_user);
    /* Optional: absorb `incoming_user` into `existing_user`; write updated size to `*inout_bytes`. */
    bool (*try_merge)(void *existing_user, void *incoming_user, size_t *inout_bytes);
    /* Called on eviction, redo-truncation, merge-absorb of incoming, abort, clear, destroy. */
    void (*destroy)(void *cmd_user, const LnvAllocator *allocator);
} LnvUndoCommandVtbl;
```

#### `lnv_undo_command_vtbl_default`

```c
LNV_INLINE LnvUndoCommandVtbl lnv_undo_command_vtbl_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvUndoCommandVtbl with `size` set. @stability experimental

#### `LnvUndoCommandDesc`

```c
typedef struct LnvUndoCommandDesc {
    uint32_t size;                    /* = sizeof(LnvUndoCommandDesc) */
    const LnvUndoCommandVtbl *vtbl;   /* required; must outlive stack (typically static const) */
    void *cmd_user;                   /* transferred to stack ONLY on LNV_OK; caller keeps on any error */
    const char *label_utf8;           /* <= 256B UTF-8, deep-copied */
    uint64_t merge_id;                /* 0 = never merge */
    size_t memory_bytes;              /* caller-estimated payload footprint */
    LnvUndoPushFlags flags;
} LnvUndoCommandDesc;
```

#### `LnvUndoStateSnapshot`

```c
typedef struct LnvUndoStateSnapshot {
    uint32_t size;
    uint32_t count;
    uint32_t index;                   /* next redo slot; 0 = at bottom */
    size_t used_bytes;
    bool can_undo;
    bool can_redo;
    bool is_clean;
    const char *undo_label;           /* borrowed until next stack mutation; NULL if !can_undo */
    const char *redo_label;           /* borrowed until next stack mutation; NULL if !can_redo */
} LnvUndoStateSnapshot;
```

#### `lnv_undo_state_snapshot_default`

```c
LNV_INLINE LnvUndoStateSnapshot lnv_undo_state_snapshot_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvUndoStateSnapshot with `size` set. @stability experimental

#### `LnvUndoListenerFn`

```c
typedef void (*LnvUndoListenerFn)(LnvUndoStack *stack, const LnvUndoStateSnapshot *state, void *user);
```

#### `LnvUndoStackDesc`

```c
typedef struct LnvUndoStackDesc {
    uint32_t size;                    /* = sizeof(LnvUndoStackDesc) */
    size_t max_bytes;                 /* 0 = 64 MiB; minimum 4096 when non-zero */
    uint32_t max_entries;             /* 0 = 4096; minimum 1 */
} LnvUndoStackDesc;
```

#### `lnv_undo_stack_desc_default`

```c
LNV_INLINE LnvUndoStackDesc lnv_undo_stack_desc_default(void)
;
```

Initialize an undo stack descriptor with defaults. @stability experimental

#### `lnv_undo_command_desc_default`

```c
LNV_INLINE LnvUndoCommandDesc lnv_undo_command_desc_default(void)
;
```

Initialize an undo command descriptor with defaults. @stability experimental

#### `lnv_undo_stack_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_undo_stack_create(LnvContext *ctx, const LnvUndoStackDesc *desc,
                                                       LnvUndoStack **out_stack);
```

Create a document undo stack bound to `ctx`'s owner thread and allocator.
@thread owner-thread
@ownership Borrows `ctx` and `desc`; caller owns `*out_stack` (destroy with lnv_undo_stack_destroy).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_destroy`

```c
LNV_API void lnv_undo_stack_destroy(LnvUndoStack *stack);
```

Destroy `stack` and invoke `destroy` on every retained command. Accepts NULL.
@thread owner-thread
@ownership Consumes `stack`.
@return void
@stability experimental

#### `lnv_undo_stack_push`

```c
LNV_API LnvResult lnv_undo_stack_push(LnvUndoStack *stack, const LnvUndoCommandDesc *desc);
```

Push a command onto `stack`. Ownership of `desc->cmd_user` transfers to `stack` ONLY on `LNV_OK`;
on ANY error (validation, redo failure, limit exceeded, OOM, precondition), caller retains `cmd_user`.
@thread owner-thread
@ownership Borrows `stack` and `desc`; takes `desc->cmd_user` solely on LNV_OK.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or error from `redo()`.
@stability experimental

#### `lnv_undo_stack_undo`

```c
LNV_API LnvResult lnv_undo_stack_undo(LnvUndoStack *stack);
```

Undo top command or transaction group with rollback-on-partial-failure semantics (RFC-0028 §6.1).
No-op returning LNV_OK when at the bottom of the stack.
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (group open or reentrant call),
        LNV_ERR_WRONG_THREAD, or error from `undo()`.
@stability experimental

#### `lnv_undo_stack_redo`

```c
LNV_API LnvResult lnv_undo_stack_redo(LnvUndoStack *stack);
```

Redo next command or transaction group with rollback-on-partial-failure semantics (RFC-0028 §6.1).
No-op returning LNV_OK when at the top of the stack.
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (group open or reentrant call),
        LNV_ERR_WRONG_THREAD, or error from `redo()`.
@stability experimental

#### `lnv_undo_stack_begin_group`

```c
LNV_API LnvResult lnv_undo_stack_begin_group(LnvUndoStack *stack, const char *label_utf8);
```

Begin a transaction group (nestable up to depth LNV_UNDO_MAX_GROUP_DEPTH).
@thread owner-thread
@ownership Borrows `stack` and `label_utf8` (copied internally).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_end_group`

```c
LNV_API LnvResult lnv_undo_stack_end_group(LnvUndoStack *stack);
```

Commit the innermost open transaction group. Empty group is a no-op.
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_abort_group`

```c
LNV_API LnvResult lnv_undo_stack_abort_group(LnvUndoStack *stack);
```

Abort innermost open group, undoing and destroying its commands in reverse order (RFC-0028 §6.1).
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, or error from `undo()`.
@stability experimental

#### `lnv_undo_stack_seal_merge`

```c
LNV_API void lnv_undo_stack_seal_merge(LnvUndoStack *stack);
```

Prevent the next push from merging with the current top entry. Accepts NULL.
@thread owner-thread
@ownership Borrows `stack`.
@return void
@stability experimental

#### `lnv_undo_stack_set_clean`

```c
LNV_API LnvResult lnv_undo_stack_set_clean(LnvUndoStack *stack);
```

Mark current cursor position as clean (saved). Forbidden inside an open group.
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_clear`

```c
LNV_API LnvResult lnv_undo_stack_clear(LnvUndoStack *stack);
```

Clear all history entries and reset clean state to true. Forbidden inside an open group.
@thread owner-thread
@ownership Borrows `stack`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_state`

```c
LNV_API LnvResult lnv_undo_stack_state(const LnvUndoStack *stack, LnvUndoStateSnapshot *out_state);
```

Snapshot current stack state into `*out_state`.
@thread owner-thread
@ownership Borrows `stack`; writes snapshot with borrowed label pointers into `*out_state`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_undo_stack_set_listener`

```c
LNV_API LnvResult lnv_undo_stack_set_listener(LnvUndoStack *stack, LnvUndoListenerFn fn, void *user);
```

Set or clear (`fn == NULL`) single change listener.
@thread owner-thread
@ownership Borrows `stack` and `user` (must remain valid while registered).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
@stability experimental

## `lunivect/core/url.h`

Lunivect Core - URLs: taking them apart, relative references, percent-encoding, file: addresses (design: RFC-0039
section 6).
SPDX-License-Identifier: MIT

RFC 3986 with two additions, because people paste addresses as browsers show them: characters outside ASCII, and in the
path, the query and the fragment also  [ ] { } | ^ `  ("https://a/?id[]=1"). In front of the path nothing is added.

Browsers find another host in some of these texts. They do not mind how many '/' are in front of it: "https:/a.com" and
"https:///a.com" lead to a.com, and have no host here. They read numbers as an address: "http://0x7f.1/" and
"http://2130706433/" lead to 127.0.0.1. And they decode the host, see LNV_URL_HOST_UNICODE. So before you open an address
that comes from outside, compare its host, or show it as a proof of where the address leads:
  - compare the scheme with those that you expect;
  - refuse "http" and "https" without a host (host.len == 0);
  - be careful when LNV_URL_HOST_UNICODE is set.
Nothing here uses the network or the disk.
@stability experimental

```c
#define LNV_URL_MAX_BYTES (1024u * 1024u)
```

#### `LnvUrlFlags`

```c
typedef uint32_t LnvUrlFlags;
```

```c
#define LNV_URL_HAS_AUTHORITY 0x01u   /* "//" was there, even if the host is empty (file:///a) */
#define LNV_URL_HAS_USERINFO  0x02u
#define LNV_URL_HAS_PORT      0x04u   /* `port` is a number; "host:" has none */
#define LNV_URL_HAS_QUERY     0x08u   /* "a?" has an empty query, "a" has none */
#define LNV_URL_HAS_FRAGMENT  0x10u
#define LNV_URL_HOST_IPV6     0x20u   /* `host` was in brackets, which are not part of it; not checked any further */
```

```c
#define LNV_URL_HOST_UNICODE  0x40u
```

`host` is not plain ASCII: it has letters outside ASCII, or %XX. The name that a browser goes to is another text then: it
decodes "%65vil.com" to "evil.com", and a Cyrillic letter can look like "a". So do not compare such a host with a list of
names, and be careful with showing it.

#### `LnvUrl`

```c
typedef struct LnvUrl {
    LnvUrlFlags flags;
    LnvStr scheme;       /* without ':'; empty: a relative reference */
    LnvStr userinfo;     /* without '@' */
    LnvStr host;
    LnvStr path;
    LnvStr query;        /* without '?' */
    LnvStr fragment;     /* without '#' */
    uint16_t port;       /* 0 without LNV_URL_HAS_PORT; the usual port of a scheme is not filled in */
} LnvUrl;
```

The parts of a URL, as they are in the text: not decoded. A part that is not there is empty.

#### `lnv_url_parse`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_url_parse(LnvStr text, LnvUrl *out_url);
```

Split a URL or a relative reference ("../a?b"; "" is one, too). Nothing is decoded or changed.
Errors are, among others: spaces, ASCII control characters, '\', '"', '<' and '>', '%' without two hex digits, a second '@' in
front of the path, a port above 65535. Browsers take '\' for '/', so they would find another host in "https://a\@b/".
"C:/music" is a valid URL with the scheme "C": when a text can be a path or a URL, test for a path first
(lnv_file_path_is_absolute).
@thread any-thread
@return LNV_OK, LNV_ERR_PARSE, LNV_ERR_LIMIT_EXCEEDED (longer than LNV_URL_MAX_BYTES), LNV_ERR_INVALID_ARGUMENT. After a
        failure all of `*out_url` is zero.
@ownership The parts are borrowed from `text`.
@stability experimental

#### `lnv_url_scheme_is`

```c
LNV_API bool lnv_url_scheme_is(const LnvUrl *url, const char *scheme);
```

Compare the scheme without regard to case: lnv_url_scheme_is(&u, "https"). @thread any-thread @ownership Borrows both. @return true if equal. @stability experimental

#### `lnv_url_resolve`

```c
LNV_API LnvResult lnv_url_resolve(LnvStr base, LnvStr reference, LnvStrBuf *out);
```

The address that `reference` means on the page `base` (RFC 3986 section 5.2, strict): ("http://a/b/c?x", "../g") ->
"http://a/g". "." and ".." are taken out of the path, but not "%2E". A `base` that is a folder has to end with '/'.
Where the path would begin with "//" and there is no host, "/." is put in front: ("a:/b", "..//c") -> "a:/.//c", because
in "a://c" the name "c" would be a host.
@thread any-thread
@param base Must have a scheme.
@return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (`base` has no scheme), LNV_ERR_LIMIT_EXCEEDED (also if the result is
        longer than LNV_URL_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. Neither text may be a part of `out`.
@stability experimental

```c
#define LNV_URL_KEEP_SLASH    0x1u   /* lnv_url_append_encoded: leave '/' as it is, for a whole path */
#define LNV_URL_PLUS_IS_SPACE 0x2u   /* lnv_url_decode: '+' means a space, as in the query of a web form */
#define LNV_URL_ALLOW_NETWORK 0x4u   /* lnv_url_to_file_path: also shares of other computers */
```

#### `lnv_url_append_encoded`

```c
LNV_API LnvResult lnv_url_append_encoded(LnvStrBuf *out, LnvStr text, uint32_t flags);
```

Append `text` to `out` with every byte but A-Z a-z 0-9 - . _ ~ written as %XX. Good for any part of a URL.
@thread owner-thread (`out` is unsynchronized)
@param text  Any bytes. Must not be a part of `out`.
@param flags 0 or LNV_URL_KEEP_SLASH.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW; on failure `out` is unchanged.
@ownership Borrows `text`, appends to `out`.
@stability experimental

#### `lnv_url_decode`

```c
LNV_API LnvResult lnv_url_decode(LnvStr text, uint32_t flags, LnvStrBuf *out);
```

Replace %XX by the byte it stands for. Split a URL first and decode the parts: afterwards nobody can tell a '/' or '&'
that belongs to a name from one that separates.
@thread any-thread
@param flags 0 or LNV_URL_PLUS_IS_SPACE.
@return LNV_OK, LNV_ERR_PARSE ('%' without two hex digits), LNV_ERR_INVALID_DATA (the result is not valid UTF-8 or contains
        U+0000), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. `text` must not be a part of `out`.
@stability experimental

#### `lnv_url_next_param`

```c
LNV_API bool lnv_url_next_param(LnvStr *query, LnvStr *out_name, LnvStr *out_value);
```

Take the next "name=value" off the front of `*query`, not decoded: "a=1&b" gives ("a", "1"), then ("b", ""). Empty
places are left out: "&&a&" has one parameter. The first '=' separates: "a=b=c" is ("a", "b=c").
@thread any-thread
@return false when there is no more; then all three are empty.
@ownership The parts are borrowed from `*query`.
@stability experimental

#### `lnv_url_from_file_path`

```c
LNV_API LnvResult lnv_url_from_file_path(LnvStr path, LnvStrBuf *out);
```

"C:/a b.txt" -> "file:///C:/a%20b.txt"; "//server/share/x" -> "file://server/share/x"; "/a" -> "file:///a".
The path is normalized as lnv_file_path_normalize does ("\\?\C:\a\..\b" -> "file:///C:/b"), but '/' at the end stays: a
folder needs it to be the `base` of lnv_url_resolve.
@thread any-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not absolute, or refused by lnv_file_path_normalize: invalid UTF-8, U+0000, on
        Windows a device or ':' in a name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES),
        LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
@stability experimental

#### `lnv_url_to_file_path`

```c
LNV_API LnvResult lnv_url_to_file_path(LnvStr url, uint32_t flags, LnvStrBuf *out);
```

The path that a file: address means, normalized: with '/' only, without "." and "..", and without '/' at the end. So there
and back again gives what lnv_file_path_normalize makes of a path. The query and the fragment are ignored. The host may be
missing, empty or "localhost", in capitals or not.
Windows: another host is a network share ("file://server/share/x" and the older "file:////server/share/x" are
"//server/share/x"). "localhost" is no host in front of a drive ("file://localhost/C:/x" is "C:/x"), and otherwise the
share of this computer that "//localhost/share/x" is. To open a file of a share sends the sign-in of the user to that
server, so all shares are refused unless `flags` has LNV_URL_ALLOW_NETWORK; do not set it for addresses that come from a
document.
The result can be any file of this computer, on Windows also the name of a device ("file:///C:/NUL"): whether the address
may be used at all is for the caller to decide.
@thread any-thread
@param flags 0 or LNV_URL_ALLOW_NETWORK, which changes nothing on other systems than Windows.
@return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (not a file: URL, or the path is not absolute or refused by
        lnv_file_path_normalize), LNV_ERR_UNSUPPORTED (another host, on Windows only without
        LNV_URL_ALLOW_NETWORK; a port or a user name), LNV_ERR_INVALID_DATA (an encoded '/', on Windows also '\'; U+0000
        or invalid UTF-8 after decoding), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
@ownership Replaces the content of `out`; on failure it is empty. `url` must not be a part of `out`.
@stability experimental
