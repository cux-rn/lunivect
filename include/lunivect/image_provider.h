/*
 * Lunivect Image - asynchronous image provider (T5-OPUS-I, RFC-0034).
 * SPDX-License-Identifier: MIT
 *
 * Fetches encoded image bytes via app-registered URL schemes on worker jobs (a private lazy
 * LnvJobPool by default, or an app-supplied LnvJobExecutor), decodes and resizes with premultiplied
 * sRGB area-averaging downscale / bilinear upscale to bucketed target pixels, deduplicates in-flight
 * keys, caches decoded pixels in a byte-budgeted pinned LRU, caches repeatable failures (bounded
 * to 1024), and notifies idle UIs outside provider locks.
 *
 * No network client or default filesystem access is built in; register `lnv_image_fetch_file`
 * explicitly if you want `file://` loading from a sandboxed `LnvFileSystem`.
 * @stability experimental
 */
#ifndef LUNIVECT_IMAGE_PROVIDER_H
#define LUNIVECT_IMAGE_PROVIDER_H

#include "lunivect/core/context.h"
#include "lunivect/core/job.h"
#include "lunivect/image.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvImageProvider LnvImageProvider;

typedef uint32_t LnvImageReqId;           /* 0 = invalid */

typedef uint32_t LnvImagePriority;
#define LNV_IMAGE_PRIORITY_LOW    0u      /* prefetch / near-viewport items */
#define LNV_IMAGE_PRIORITY_NORMAL 1u      /* default */
#define LNV_IMAGE_PRIORITY_HIGH   2u      /* visible viewport items */

typedef uint32_t LnvImageStatus;
#define LNV_IMAGE_STATUS_PENDING   0u     /* queued or fetching/decoding */
#define LNV_IMAGE_STATUS_READY     1u     /* decoded pixels valid on owner thread until release/destroy */
#define LNV_IMAGE_STATUS_FAILED    2u     /* fetch, decode, or limit error */
#define LNV_IMAGE_STATUS_CANCELLED 3u     /* cancelled or evicted while queued */

typedef uint32_t LnvImageRequestFlags;
#define LNV_IMAGE_REQUEST_EXACT_SIZE (1u << 0) /* skip size bucketing; still preserves aspect & max_target_dim */

#define LNV_IMAGE_PROVIDER_MAX_SCHEMES        32u
#define LNV_IMAGE_PROVIDER_MAX_FAILED_ENTRIES 1024u

/**
 * Worker-thread callback that loads encoded image bytes for a custom URL scheme.
 * Returned `*out_bytes` must be allocated with `allocator` (freed via `lnv_free(allocator, *out_bytes, *out_size, 1)`)
 * and must not exceed `max_source_bytes`. Implementations must poll `cancel_flag` via
 * `lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE)` and return `LNV_ERR_CANCELLED` promptly
 * when non-zero, otherwise `lnv_image_provider_destroy` will block in `lnv_job_group_wait`.
 * Long-blocking sources (such as network I/O) should pass a dedicated `LnvJobExecutor`;
 * the default private pool only has `min(4, cpu/2)` worker threads.
 * Never touch UI/GPU/owner-thread objects or call back into `provider`.
 * @thread worker thread
 * @stability experimental
 */
typedef LnvResult (*LnvImageSchemeFetchFn)(void *user,
                                           const char *uri,
                                           const LnvAtomicU32 *cancel_flag,
                                           size_t max_source_bytes,
                                           const LnvAllocator *allocator,
                                           uint8_t **out_bytes,
                                           size_t *out_size);

/**
 * Optional wake callback invoked once when the ready queue transitions from empty to non-empty,
 * regardless of whether the entry was pushed by a worker thread or the owner thread (including
 * `cancel`, full-queue eviction, and cache hits with `out_immediate == NULL`).
 * Always called with NO provider mutex held; never called after destroy returns.
 * Because it may fire synchronously inside `request` / `cancel`, the callback must only wake the
 * UI (e.g. `lnv_platform_wake` / `lnv_app_wake`) and must NEVER call back into `provider`.
 * @thread worker thread or owner thread
 * @stability experimental
 */
typedef void (*LnvImageReadyNotifyFn)(void *user);

typedef struct LnvImageSchemeDesc {
    uint32_t size;                        /* = sizeof(LnvImageSchemeDesc) */
    const char *scheme;                   /* lowercase ASCII [a-z][a-z0-9+.-]{0,31}, without "://" */
    LnvImageSchemeFetchFn fetch;          /* required */
    void *user;                           /* optional; must outlive destroy */
} LnvImageSchemeDesc;

LNV_INLINE LnvImageSchemeDesc lnv_image_scheme_desc_default(void)
{
    LnvImageSchemeDesc s;
    s.size = (uint32_t)sizeof(LnvImageSchemeDesc);
    s.scheme = NULL;
    s.fetch = NULL;
    s.user = NULL;
    return s;
}

typedef struct LnvImageProviderDesc {
    uint32_t size;                        /* = sizeof(LnvImageProviderDesc) */
    const LnvJobExecutor *jobs;           /* NULL = private lazy LnvJobPool (does NOT borrow ctx jobs);
                                           * explicit executor risks blocking shared workers on slow IO
                                           * and running fetch on the owner thread during help-work. */
    uint32_t worker_count;                /* private lazy pool threads only; 0 = min(4, max(1, cpu/2)), cap 8 */
    uint32_t concurrency;                 /* max concurrent pull jobs; 0 = auto from pool/executor */
    LnvImageReadyNotifyFn on_ready;       /* optional lock-free wake callback */
    void *on_ready_user;                  /* borrowed; must outlive destroy */
    size_t cache_budget_bytes;            /* 0 = 64 MiB decoded RGBA8 LRU budget */
    size_t max_decode_bytes;              /* 0 = 128 MiB concurrent header-estimated decode peak */
    size_t max_source_bytes;              /* 0 = 16 MiB encoded source byte cap */
    uint32_t max_queued_requests;         /* 0 = 512, cap 4096 */
    uint32_t max_target_dim;              /* 0 = 2048 */
    LnvImageAlpha output_alpha;           /* default LNV_IMAGE_ALPHA_PREMULTIPLIED */
    LnvImageLimits decode_limits;         /* forwarded to lnv_image_decode */
    const LnvImageCodec *const *codecs;   /* optional extra codecs (up to 8); array borrowed until destroy; @stability experimental */
    uint32_t codec_count;                 /* number of entries in `codecs` (0..8); @stability experimental */
    const LnvImageColorMode *color;       /* default NULL, lnv_image_color_srgb() or lnv_image_color_wide(); @stability experimental */
} LnvImageProviderDesc;

LNV_INLINE LnvImageProviderDesc lnv_image_provider_desc_default(void)
{
    LnvImageProviderDesc d;
    d.size = (uint32_t)sizeof(LnvImageProviderDesc);
    d.jobs = NULL;
    d.worker_count = 0u;
    d.concurrency = 0u;
    d.on_ready = NULL;
    d.on_ready_user = NULL;
    d.cache_budget_bytes = 0u;
    d.max_decode_bytes = 0u;
    d.max_source_bytes = 0u;
    d.max_queued_requests = 0u;
    d.max_target_dim = 0u;
    d.output_alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    d.decode_limits.max_width = 0u;
    d.decode_limits.max_height = 0u;
    d.decode_limits.max_pixels = 0u;
    d.codecs = NULL;
    d.codec_count = 0u;
    d.color = NULL;
    return d;
}

typedef struct LnvImageRequestDesc {
    uint32_t size;                        /* = sizeof(LnvImageRequestDesc) */
    const char *uri;                      /* required UTF-8, <= 4096 B, must start with "scheme:" */
    uint32_t target_width;                /* 0 = aspect-derived; both 0 = source size, scaled down proportionally if exceeding max_target_dim */
    uint32_t target_height;               /* 0 = aspect-derived */
    uint32_t fit_mode;                    /* 0 = contain, 1 = cover (center crop to bucketed dims;
                                           * pass LNV_IMAGE_REQUEST_EXACT_SIZE for exact aspect ratio) */
    LnvImagePriority priority;            /* LOW / NORMAL / HIGH */
    LnvImageRequestFlags flags;           /* 0 or LNV_IMAGE_REQUEST_EXACT_SIZE */
} LnvImageRequestDesc;

LNV_INLINE LnvImageRequestDesc lnv_image_request_desc_default(void)
{
    LnvImageRequestDesc r;
    r.size = (uint32_t)sizeof(LnvImageRequestDesc);
    r.uri = NULL;
    r.target_width = 0u;
    r.target_height = 0u;
    r.fit_mode = 0u;
    r.priority = LNV_IMAGE_PRIORITY_NORMAL;
    r.flags = 0u;
    return r;
}

typedef struct LnvImageReadyView {
    uint32_t size;                        /* = sizeof(LnvImageReadyView) */
    LnvImageReqId req_id;
    LnvImageStatus status;
    LnvResult error;                      /* set when status == LNV_IMAGE_STATUS_FAILED */
    uint32_t width;                       /* actual output width (may differ due to bucketing/aspect) */
    uint32_t height;                      /* actual output height */
    LnvImageAlpha alpha;
    bool from_cache;                      /* true on LRU or failure cache hit (incl. poll_ready) */
    uint8_t format;                       /* LNV_IMAGE_PIXELS_*: RGBA8, except with lnv_image_color_wide() for pictures that need more */
    uint8_t reserved[2];                  /* must be 0; eliminates internal and tail padding */
    const uint8_t *rgba_pixels;           /* valid until release(req_id) or destroy; rows of width * 4 bytes, or * 8 with RGBA16F */
    size_t byte_size;
} LnvImageReadyView;

#if defined(__cplusplus)
static_assert(sizeof(void *) == 8u ? sizeof(LnvImageReadyView) == 48u : sizeof(LnvImageReadyView) == 40u,
              "LnvImageReadyView must have zero internal or tail padding");
#else
_Static_assert(sizeof(void *) == 8u ? sizeof(LnvImageReadyView) == 48u : sizeof(LnvImageReadyView) == 40u,
               "LnvImageReadyView must have zero internal or tail padding");
#endif

LNV_INLINE LnvImageReadyView lnv_image_ready_view_init(void)
{
    LnvImageReadyView v;
    v.size = (uint32_t)sizeof(LnvImageReadyView);
    v.req_id = 0u;
    v.status = LNV_IMAGE_STATUS_PENDING;
    v.error = LNV_OK;
    v.width = 0u;
    v.height = 0u;
    v.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    v.from_cache = false;
    v.format = LNV_IMAGE_PIXELS_RGBA8;
    v.reserved[0] = 0u;
    v.reserved[1] = 0u;
    v.rgba_pixels = NULL;
    v.byte_size = 0u;
    return v;
}

typedef struct LnvImageProviderStats {
    uint32_t size;                        /* = sizeof(LnvImageProviderStats) */
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t failed_cache_hits;
    uint64_t inflight_dedups;
    uint64_t completed_count;
    uint64_t failed_count;
    uint64_t cancelled_count;
    uint64_t evicted_count;
    uint64_t total_decode_ns;
    size_t lru_bytes;
    size_t pinned_bytes;
    size_t active_decode_bytes;
    uint32_t active_workers;
    uint32_t queued_requests;
    uint32_t inflight_requests;
    uint32_t failed_cache_entries;
} LnvImageProviderStats;

LNV_INLINE LnvImageProviderStats lnv_image_provider_stats_init(void)
{
    LnvImageProviderStats s;
    s.size = (uint32_t)sizeof(LnvImageProviderStats);
    s.cache_hits = 0u;
    s.cache_misses = 0u;
    s.failed_cache_hits = 0u;
    s.inflight_dedups = 0u;
    s.completed_count = 0u;
    s.failed_count = 0u;
    s.cancelled_count = 0u;
    s.evicted_count = 0u;
    s.total_decode_ns = 0u;
    s.lru_bytes = 0u;
    s.pinned_bytes = 0u;
    s.active_decode_bytes = 0u;
    s.active_workers = 0u;
    s.queued_requests = 0u;
    s.inflight_requests = 0u;
    s.failed_cache_entries = 0u;
    return s;
}

/**
 * Create an asynchronous image provider bound to `ctx`. Does not spawn threads on create.
 * @ownership Borrows `ctx`, `desc`, and `desc->jobs`; caller owns `*out` (destroy with `lnv_image_provider_destroy`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @thread owner thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_image_provider_create(LnvContext *ctx,
                                                           const LnvImageProviderDesc *desc,
                                                           LnvImageProvider **out);

/**
 * Cancel all queued/in-flight requests, wait via `lnv_job_group_wait`, destroy any lazy pool,
 * and release all cached pixels. `on_ready` is never called after return. Accepts NULL.
 * @ownership Consumes `provider`; callers must not retain `LnvImageReadyView::rgba_pixels` past return.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_destroy(LnvImageProvider *provider);

/**
 * Register a custom URL scheme (append-only; overwriting is rejected).
 * @ownership Borrows `provider` and `scheme`; `scheme->user` must remain valid until destroy returns.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_register_scheme(LnvImageProvider *provider,
                                                     const LnvImageSchemeDesc *scheme);

/**
 * Request an image at target pixel dimensions. Always assigns a distinct `*out_id` (even when deduplicated).
 * On LRU hit or repeatable-failure-cache hit, populates `*out_immediate` (caller passes initialized `size`)
 * and returns LNV_OK immediately. Only repeatable errors (`NOT_FOUND`, `INVALID_DATA`,
 * `UNSUPPORTED`, `LIMIT_EXCEEDED`) are cached; `CANCELLED`, `ACCESS_DENIED` (e.g. transient sharing
 * violation), `OUT_OF_MEMORY`, `IO`, and pool-creation failures are never cached.
 * Every non-immediate request yields exactly one terminal result via `lnv_image_provider_poll_ready`.
 * @ownership Borrows `provider` and `req`; writes `*out_id` and optionally `*out_immediate`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_request(LnvImageProvider *provider,
                                             const LnvImageRequestDesc *req,
                                             LnvImageReqId *out_id,
                                             LnvImageReadyView *out_immediate);

/**
 * Adjust priority of a queued request (effective until a worker pops it). No-op if unknown/started.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_set_priority(LnvImageProvider *provider,
                                             LnvImageReqId id,
                                             LnvImagePriority priority);

/**
 * Cancel a request on the owner thread. Queued requests emit CANCELLED immediately; in-flight jobs
 * set their atomic `cancel_flag` once no active caller remains. No-op for NULL or unknown/finished `id`.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_cancel(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Pop one completed result without blocking or running IO/decode.
 * Only `LNV_IMAGE_STATUS_READY` holds a pin that requires `lnv_image_provider_release`.
 * @ownership Borrows `provider`; writes caller-owned `out_view` (caller initializes `out_view->size`).
 * @return true if a view was written, false if the ready queue is empty or args are invalid.
 * @thread owner thread
 * @stability experimental
 */
LNV_API bool lnv_image_provider_poll_ready(LnvImageProvider *provider,
                                           LnvImageReadyView *out_view);

/**
 * Release the pin associated with `id`. Harmless no-op for NULL, unknown, FAILED, or CANCELLED ids.
 * @ownership Releases pin held for `id`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_release(LnvImageProvider *provider, LnvImageReqId id);

/**
 * How bright the brightest pixel of a picture is that is READY and not released, in times white, linear. More than 1 only with
 * lnv_image_color_wide() for HDR pictures: make the image with lnv_render2d_image_create_hdr then.
 * @ownership Borrows `provider`.
 * @return At least 1; 1 also for NULL and for an id that has no picture.
 * @thread owner thread
 * @stability experimental
 */
LNV_API float lnv_image_provider_max_light(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Drop all cached sizes and failure-cache entries for `uri`. Already-pinned views remain valid
 * until released; in-flight results for `uri` still deliver once to waiters but do not enter cache.
 * @ownership Borrows `provider` and `uri`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_invalidate(LnvImageProvider *provider, const char *uri);

/**
 * Immediately free all unpinned LRU entries and clear the failure cache (e.g. on LNV_EVENT_LOW_MEMORY).
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_clear_cache(LnvImageProvider *provider);

/**
 * Snapshot cache, queue, decode, and memory statistics.
 * @ownership Borrows `provider`; writes caller-owned `out` (caller initializes `out->size`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_get_stats(const LnvImageProvider *provider,
                                               LnvImageProviderStats *out);

/**
 * Optional built-in `LnvImageSchemeFetchFn` backed by `lnv_fs_read_all`.
 * `user` must be a non-NULL borrowed `const LnvFileSystem *` (e.g. from `lnv_dir_file_system_create`).
 * Strips the `"file://"` prefix and one `'/'`, checks `cancel_flag`, and enforces `max_source_bytes` before reading.
 * What is left is a name in that file system ("file:///icons/a.png" and "file://icons/a.png" are "icons/a.png"), not a
 * path of this computer: for the address that `lnv_url_from_file_path` makes take `lnv_image_fetch_local_file`. `%XX` in it stands for
 * a byte ("my%20cover.png" is "my cover.png"), so a '%' of the name is written "%25"; '?' and '#' belong to the name.
 * Only linked into static binaries when explicitly referenced.
 * @ownership Borrows `user`, `uri`, `cancel_flag`, and `allocator`; caller frees `*out_bytes` via `lnv_free`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PARSE (a '%' without two hexadecimal digits), LNV_ERR_INVALID_DATA
 *         (the name is not UTF-8 or has U+0000 in it, or the file is empty), LNV_ERR_CANCELLED, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED (also "..", written as it is or as "%2E%2E", that leaves the folder),
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
 * @thread worker thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_image_fetch_file(void *user,
                                                      const char *uri,
                                                      const LnvAtomicU32 *cancel_flag,
                                                      size_t max_source_bytes,
                                                      const LnvAllocator *allocator,
                                                      uint8_t **out_bytes,
                                                      size_t *out_size);

/**
 * The same for pictures anywhere on this computer: the address is the one that `lnv_url_from_file_path` makes of a whole path
 * ("file:///C:/Photos/a%20b.jpg", "file:///home/me/a.png"). For a program in which the user chooses the files. **Do not
 * register it when addresses come from a document, a web page or another person**: whoever writes the address decides which
 * file is read. `lnv_image_fetch_file` reads only what is in one folder.
 * Files of other computers ("file://server/share/a.png") are refused on Windows, because to open one sends the sign-in of the
 * user there. Devices and pipes are refused, too.
 * @param user Not used; NULL.
 * @ownership Borrows `uri`, `cancel_flag`, and `allocator`; caller frees `*out_bytes` via `lnv_free`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a file: address, no whole path, a device or a pipe), LNV_ERR_UNSUPPORTED (another
 *         computer), LNV_ERR_PARSE, LNV_ERR_INVALID_DATA (the file is empty; an encoded '/' or U+0000), LNV_ERR_CANCELLED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_NOT_FOUND (also for a
 *         folder), LNV_ERR_ACCESS_DENIED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
 * @thread worker thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_image_fetch_local_file(void *user,
                                                            const char *uri,
                                                            const LnvAtomicU32 *cancel_flag,
                                                            size_t max_source_bytes,
                                                            const LnvAllocator *allocator,
                                                            uint8_t **out_bytes,
                                                            size_t *out_size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_PROVIDER_H */
