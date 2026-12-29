/*
 * Lunivect Inspect - read-only UI tree snapshots as text or JSON (T5-DEV-01, RFC-0026 §8.0).
 * SPDX-License-Identifier: MIT
 *
 * @stability experimental
 */
#ifndef LUNIVECT_INSPECT_H
#define LUNIVECT_INSPECT_H

#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvInspectSnapshotFlags;
#define LNV_INSPECT_SNAP_BOUNDS     0x01u /* viewport-space DIP bounds (x, y, w, h) */
#define LNV_INSPECT_SNAP_PROPERTIES 0x02u /* properties that are set (style, local, binding, animation; not defaults), and what a state machine is doing */
#define LNV_INSPECT_SNAP_SEMANTICS  0x04u /* accessible label, value, states, and widget metrics (passwords redacted) */
#define LNV_INSPECT_SNAP_HIDDEN     0x08u /* include hidden/collapsed nodes and parent-hidden pages */
#define LNV_INSPECT_SNAP_JSON       0x10u /* emit JSON instead of the default one-line-per-node text format */

#define LNV_INSPECT_MAX_SNAPSHOT_DEPTH 256u
#define LNV_INSPECT_MAX_SNAPSHOT_NODES 200000u
#define LNV_INSPECT_MAX_SNAPSHOT_BYTES (32u * 1024u * 1024u)

typedef struct LnvInspectSnapshotOpts {
    uint32_t size;                 /* = sizeof(LnvInspectSnapshotOpts) */
    LnvInspectSnapshotFlags flags; /* default LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_SEMANTICS */
    uint32_t max_depth;            /* default 256u; 0 = 256, clamped to LNV_INSPECT_MAX_SNAPSHOT_DEPTH */
    uint32_t max_nodes;            /* default 200000u; 0 = 200000, clamped to LNV_INSPECT_MAX_SNAPSHOT_NODES */
    size_t max_bytes;              /* default 32 MiB; 0 = 32 MiB, clamped to LNV_INSPECT_MAX_SNAPSHOT_BYTES */
    bool pretty;                   /* default false; JSON indentation only */
} LnvInspectSnapshotOpts;

/**
 * Return default snapshot options (text format, bounds + semantics, 256 depth, 200,000 nodes, 32 MiB).
 * @thread any
 * @ownership Value return.
 * @return Initialized LnvInspectSnapshotOpts with `size` set.
 * @stability experimental
 */
LNV_INLINE LnvInspectSnapshotOpts lnv_inspect_snapshot_opts_default(void)
{
    LnvInspectSnapshotOpts o;
    o.size = (uint32_t)sizeof(LnvInspectSnapshotOpts);
    o.flags = LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_SEMANTICS;
    o.max_depth = LNV_INSPECT_MAX_SNAPSHOT_DEPTH;
    o.max_nodes = LNV_INSPECT_MAX_SNAPSHOT_NODES;
    o.max_bytes = LNV_INSPECT_MAX_SNAPSHOT_BYTES;
    o.pretty = false;
    return o;
}

/**
 * Export a read-only, password-redacted text or JSON snapshot of `ui` into `out` (RFC-0026 §8.0).
 * Does not trigger layout or mutate dirty flags; safe to call from callbacks and during draw.
 * `root` of `{0}` exports the entire `viewport` including its open popups; `opts == NULL` uses defaults.
 * Depth/node limits truncate cleanly and return LNV_OK (valid JSON with `"truncated": true`, text whose last line says so); exceeding
 * `max_bytes` or OOM leaves `out` unchanged and returns LNV_ERR_LIMIT_EXCEEDED or LNV_ERR_OUT_OF_MEMORY.
 * @thread owner-thread of `ui`
 * @ownership Borrows `ui` and `opts`; appends to `out` only on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (unknown viewport or `root` outside viewport),
 *         LNV_ERR_STALE_HANDLE (`root`), LNV_ERR_PRECONDITION (not laid out yet), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_inspect_snapshot(const LnvUi *ui, LnvViewportId viewport, LnvNode root,
                                       const LnvInspectSnapshotOpts *opts, LnvStrBuf *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_INSPECT_H */
