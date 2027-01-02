/*
 * Lunivect Layout - declarative UI (.lnvl / .lnvlb) loader, bounded binding VM,
 * and differential hot-reload runtime (T3-LAY-03, RFC-0015 §6).
 * SPDX-License-Identifier: MIT
 *
 * Depends on Core and UI (04-modules); does NOT depend on Platform or App.
 * All declarations are @stability stable in Phase 3.
 */
#ifndef LUNIVECT_LAYOUT_H
#define LUNIVECT_LAYOUT_H

#include "lunivect/core.h"
#include "lunivect/ui.h"

#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* ==== Limits & Constants (RFC-0015 §6.1, 07-memory-and-lifetime.md §6) ======================= */

#define LNV_LAYOUT_MAX_FILE_BYTES   (8u << 20)   /* 8 MiB */
#define LNV_LAYOUT_MAX_DEPTH        256u
#define LNV_LAYOUT_MAX_NODES        200000u
#define LNV_LAYOUT_MAX_USES_DEPTH   16u
#define LNV_LAYOUT_MAX_EXPR_BYTES   4096u
#define LNV_LAYOUT_MAX_EXPR_AST     512u
#define LNV_LAYOUT_MAX_VM_STEPS     10000u
#define LNV_LAYOUT_MAX_VM_STACK     64u
#define LNV_LAYOUT_MAX_STRING_BYTES 65536u
#define LNV_LAYOUT_MAX_REPEAT_ITEMS 4096u

/* ==== Opaque Objects & Enums (RFC-0015 §6.1) ================================================= */

typedef struct LnvLayoutDoc      LnvLayoutDoc;      /* immutable; ref-counted [any-thread] */
typedef struct LnvLayoutInstance LnvLayoutInstance; /* bound to one LnvUi [owner-thread] */
typedef struct LnvLayoutDiagList LnvLayoutDiagList; /* owned diagnostic list [any-thread read] */
/** The widgets that a layout may use: the built-in ones and those of an application. Immutable, reference-counted. */
typedef struct LnvLayoutSchema LnvLayoutSchema;

typedef uint32_t LnvLayoutDocKind;
#define LNV_LAYOUT_DOC_UI          0u
#define LNV_LAYOUT_DOC_LIBRARY     1u
#define LNV_LAYOUT_DOC_COMPONENT   2u
#define LNV_LAYOUT_DOC_STYLE_SHEET 3u
#define LNV_LAYOUT_DOC_THEME       4u

typedef uint32_t LnvLayoutSeverity;
#define LNV_LAYOUT_DIAG_ERROR   0u
#define LNV_LAYOUT_DIAG_WARNING 1u
#define LNV_LAYOUT_DIAG_INFO    2u
#define LNV_LAYOUT_DIAG_HINT    3u

typedef struct LnvLayoutDiag {
    const char       *code;        /* e.g. "LNVL3002" */
    LnvLayoutSeverity severity;
    const char       *file;        /* source URI or "<memory>" */
    uint32_t          byte_offset;
    uint32_t          byte_length;
    uint32_t          line;        /* 1-based */
    uint32_t          column;      /* 1-based UTF-8 byte column */
    const char       *message;
    const char       *hint;        /* NULL if none */
} LnvLayoutDiag;

/* ==== Diagnostics (RFC-0015 §6.1) ============================================================ */

/**
 * Return the number of diagnostics stored in `list` (0 if `list` is NULL).
 * @return Diagnostic count.
 * @ownership Pure read-only query.
 * @thread any-thread
 * @stability stable
 */
LNV_API uint32_t lnv_layout_diag_count(const LnvLayoutDiagList *list);

/**
 * Copy diagnostic `index` into `*out_diag`. String pointers inside `*out_diag` are borrowed from
 * `list` and remain valid until `lnv_layout_diag_list_destroy(list)`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT if `list`/`out_diag` is NULL or `index` is out of range.
 * @ownership Borrowed pointers owned by `list`.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvResult lnv_layout_diag_get(const LnvLayoutDiagList *list, uint32_t index,
                                      LnvLayoutDiag *out_diag);

/**
 * Destroy a diagnostic list returned by `lnv_layout_load_*` (NULL is a no-op).
 * @return None.
 * @ownership Releases `list`.
 * @thread any-thread
 * @stability stable
 */
LNV_API void lnv_layout_diag_list_destroy(LnvLayoutDiagList *list);

/* ==== Widgets of the Application (RFC-0043 §9) =============================================== */

/**
 * Describe the widget classes that are registered in `ui` now, for LnvLayoutLoadDesc.schema. Classes that are registered
 * later are not in it: create another one.
 * What no layout can name is left out, with a line in the log for each: names that are not letters, digits and '_'; words of the
 * layout language; `Repeat`, `Slot` and the like; properties called `id`, `class`, `when`, `style` or `dataContext`; events that do
 * not begin with `on` and a capital letter, and properties that do; attached properties that are not called `Class.name`. If a class
 * is left out, the classes based on it have its properties and events as their own, and rules in a style sheet of the layout that
 * are for that class cannot be written, so they do not reach the classes based on it. A property that holds a node is known, but can
 * only be set in C: using it in a layout is LNVL3002.
 * Properties called `model` or `uses` are in it, but a layout cannot set them on its root node or on that of a component, and one
 * called `transition` cannot be in a style; the log has a line for each of these, too.
 * A property with LNV_PROP_INHERITS can be on any widget in a layout, for those below it, as in C.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (more than 65535 properties or events with those of the built-in
 *         widgets), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns 1 reference to `*out_schema`, which does not refer to `ui`, only to its context.
 * @thread owner-thread of `ui`
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_schema_create(const LnvUi *ui, LnvLayoutSchema **out_schema);

/** @return None. @ownership Adds a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_layout_schema_retain(LnvLayoutSchema *schema);
/** @return None. @ownership Releases a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_layout_schema_release(LnvLayoutSchema *schema);

/**
 * Append the widgets that are not built in as JSON, for `layoutc --widgets` and `lnvl-ls --widgets`. The same classes give the same
 * bytes, in the order in which they were registered. Keep the file next to the layouts, and let a test of the application write it
 * again and compare, so that the two do not drift apart.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY; if it fails, `io_text` is as before.
 * @ownership `io_text` belongs to the caller.
 * @thread any-thread (`io_text` is unsynchronized)
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_schema_write_json(const LnvLayoutSchema *schema, LnvStrBuf *io_text);

/* ==== Document Loading (RFC-0015 §6.2) ======================================================= */

#define LNV_LAYOUT_LOAD_FAST_NO_TRIVIA 0x1u /* text only: skip trivia retention when CST not needed */
#define LNV_LAYOUT_LOAD_KEEP_CST       0x2u /* text only: keep lossless CST for tooling/formatting */

typedef struct LnvLayoutLoadDesc {
    uint32_t             size;
    const char          *source_name; /* diagnostic label, e.g. "res://ui/main.lnvl"; NULL = "<memory>" */
    const LnvFileSystem *fs;          /* load_text (uses) / load_uri only; IGNORED by load_binary */
    uint32_t             flags;       /* LNV_LAYOUT_LOAD_* */
    LnvLayoutSchema     *schema;      /* the widgets that the layout may use; retained by the document; NULL = built-in only.
                                       * A compiled style sheet or theme needs it, too, if a rule sets an Enum or Flags property of a
                                       * widget of the application: without it the name of the value is looked up in the built-in
                                       * property of that name, so the value is left out, or it is ANOTHER one. The log says once for
                                       * each document that this can be. Anything else in a compiled layout is asked for in the
                                       * LnvUi (check with LNV_DESC_HAS). @stability experimental */
} LnvLayoutLoadDesc;

LNV_INLINE LnvLayoutLoadDesc lnv_layout_load_desc_default(void)
{
    LnvLayoutLoadDesc d;
    d.size = (uint32_t)sizeof(LnvLayoutLoadDesc);
    d.source_name = NULL;
    d.fs = NULL;
    d.flags = 0u;
    d.schema = NULL;
    return d;
}

/**
 * Parse and semantically validate a `.lnvl` UTF-8 text buffer into an immutable `LnvLayoutDoc`.
 * If `desc->fs` is non-NULL, `uses` imports are resolved synchronously on the calling thread.
 * On syntax/semantic error, sets `*out_doc = NULL` and still populates `*out_diags` when non-NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PARSE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns 1 reference to `*out_doc` (release with `lnv_layout_doc_release`) and `*out_diags`.
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_load_text(LnvContext *ctx, const char *utf8, size_t len,
                                                      const LnvLayoutLoadDesc *desc,
                                                      LnvLayoutDoc **out_doc,
                                                      LnvLayoutDiagList **out_diags);

/**
 * Validate and load a compiled `.lnvlb` binary buffer into an immutable `LnvLayoutDoc`.
 * Verifies magic, format version, section bounds/overlaps, full-file CRC32C, UTF-8, and bytecode.
 * Ignores `desc->fs` because `.lnvlb` statically links all `uses` imports at compile time.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION (it has a state machine, and
 *         lnv_layout_enable_machines has not been called).
 * @ownership Caller owns 1 reference to `*out_doc` and `*out_diags`.
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_load_binary(LnvContext *ctx, const void *bytes, size_t len,
                                                        const LnvLayoutLoadDesc *desc,
                                                        LnvLayoutDoc **out_doc,
                                                        LnvLayoutDiagList **out_diags);

/**
 * Load a layout document from a `res://` URI through `desc->fs` (must be non-NULL).
 * Dispatches to `lnv_layout_load_binary` if the first 4 bytes are `"LNVL"`, else `lnv_layout_load_text`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PARSE, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns 1 reference to `*out_doc` and `*out_diags`.
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_load_uri(LnvContext *ctx, const char *res_uri,
                                                     const LnvLayoutLoadDesc *desc,
                                                     LnvLayoutDoc **out_doc,
                                                     LnvLayoutDiagList **out_diags);

/**
 * Increment the atomic reference count of `doc` (NULL is a no-op).
 * @return None.
 * @ownership Caller acquires an additional reference balanced by `lnv_layout_doc_release`.
 * @thread any-thread
 * @stability stable
 */
LNV_API void lnv_layout_doc_retain(LnvLayoutDoc *doc);

/**
 * Decrement the atomic reference count of `doc` and free it when the count reaches zero (NULL is a no-op).
 * @return None.
 * @ownership Releases one reference to `doc`.
 * @thread any-thread
 * @stability stable
 */
LNV_API void lnv_layout_doc_release(LnvLayoutDoc *doc);

/**
 * Return the top-level kind (`LNV_LAYOUT_DOC_*`) of `doc` (returns `LNV_LAYOUT_DOC_UI` if NULL).
 * @return LnvLayoutDocKind.
 * @ownership Pure read-only query.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvLayoutDocKind lnv_layout_doc_kind(const LnvLayoutDoc *doc);

/**
 * Build an immutable `LnvTheme *` from a `LNV_LAYOUT_DOC_THEME` or `LNV_LAYOUT_DOC_STYLE_SHEET` doc.
 * If `base_override` is non-NULL it overrides any `base = "..."` declared in the document.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns 1 reference to `*out_theme` (release with `lnv_theme_release`).
 * @thread any-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_doc_create_theme(LnvLayoutDoc *doc, LnvTheme *base_override,
                                                             LnvTheme **out_theme);

/* ==== Instantiation, Binding Evaluation & Hot Reload (RFC-0015 §6.3) ========================= */

typedef struct LnvLayoutResolveHooks {
    uint32_t size;
    void    *user;
    /* Optional: resolve `res://...` to a borrowed LnvRender2DImage (app owns image lifetime). */
    LnvResult (*resolve_image)(void *user, const char *res_uri, LnvRender2DImage *out_image);
    /* Optional: localize `key` into `out_utf8`. Returning LNV_ERR_NOT_FOUND falls back to `key`. */
    LnvResult (*resolve_tr)(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                            LnvStrBuf *out_utf8);
} LnvLayoutResolveHooks;

LNV_INLINE LnvLayoutResolveHooks lnv_layout_resolve_hooks_default(void)
{
    LnvLayoutResolveHooks h;
    h.size = (uint32_t)sizeof(LnvLayoutResolveHooks);
    h.user = NULL;
    h.resolve_image = NULL;
    h.resolve_tr = NULL;
    return h;
}

/* A `when` or `Repeat` for which there is no memory is tried again in each update until there is. That there was none is
 * told once; errors of what is in it are told each time that it is tried. */
typedef void (*LnvLayoutEvalErrorFn)(void *user, LnvNode node, LnvPropId prop,
                                     LnvResult error, const char *message);

typedef struct LnvLayoutInstantiateDesc {
    uint32_t                     size;
    LnvNode                      parent;        /* {0} = lnv_ui_root(ui); else existing container node */
    LnvModel                    *model;         /* borrowed; NULL = bindings keep fallback/default */
    const LnvLayoutResolveHooks *hooks;         /* copied struct; hooks->user borrowed */
    LnvLayoutEvalErrorFn         on_eval_error; /* optional runtime binding error notification */
    void                        *user;          /* borrowed for on_eval_error */
} LnvLayoutInstantiateDesc;

LNV_INLINE LnvLayoutInstantiateDesc lnv_layout_instantiate_desc_default(void)
{
    LnvLayoutInstantiateDesc d;
    d.size = (uint32_t)sizeof(LnvLayoutInstantiateDesc);
    d.parent.id = 0u;
    d.model = NULL;
    d.hooks = NULL;
    d.on_eval_error = NULL;
    d.user = NULL;
    return d;
}

typedef struct LnvLayoutPatchStats {
    uint32_t nodes_preserved;
    uint32_t nodes_created;
    uint32_t nodes_destroyed;
    uint32_t properties_updated;
} LnvLayoutPatchStats;

/**
 * Let layouts of `ui` have state machines, the field `machine` of a node (RFC-0058). Call it once, before the first layout with one
 * is loaded: without it, loading such a layout is an error that says so. A program that never calls it does not contain the code.
 * @return LNV_OK (also if they are enabled already), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Owned by `ui` until lnv_ui_destroy.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_enable_machines(LnvUi *ui);

/**
 * The same for a program that loads only compiled layouts (lnv_layout_load_binary), about 125 KB smaller: the machine in the text of a
 * layout stays an error.
 * @return As lnv_layout_enable_machines.
 * @ownership Owned by `ui` until lnv_ui_destroy.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_enable_machines_binary(LnvUi *ui);

/**
 * Instantiate a `LNV_LAYOUT_DOC_UI` document into `ui` under `desc->parent` (or `lnv_ui_root(ui)`).
 * On failure (including OOM, or if a callback invoked during instantiation destroys the instance),
 * atomically rolls back all created nodes and model subscriptions (returning `LNV_ERR_PRECONDITION`
 * on callback-triggered destruction). Calling during layout and draw or in a function that formats
 * an item fails with `LNV_ERR_PRECONDITION` without modifying `ui` or subscribing to `desc->model`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Retains `doc`; borrows `ui`, `desc->model`, `hooks->user`, and `desc->user`.
 *            Caller owns `*out_instance` and must destroy it before `lnv_ui_destroy(ui)`.
 * @thread owner-thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_layout_instantiate(LnvUi *ui, LnvLayoutDoc *doc,
                                                        const LnvLayoutInstantiateDesc *desc,
                                                        LnvLayoutInstance **out_instance);

/**
 * Destroy an instantiated layout, cancelling all model/UI subscriptions and destroying its created
 * UI subtree (NULL is a no-op). Must be called before `lnv_ui_destroy(ui)`.
 * If called re-entrantly from one of `inst`'s own callbacks (e.g. `resolve_tr`, `on_eval_error`,
 * or a `LnvModel` callback) or while a tree mutation on `inst` is in progress, destruction is
 * deferred until the outermost callback/mutation returns. During layout and draw, and in a function
 * that formats an item, it is deferred until the next `lnv_ui_update` (or `lnv_ui_destroy`); the
 * models have to be there until then. While destruction is pending,
 * `lnv_layout_instance_set_model` and `lnv_layout_apply_patch` return `LNV_ERR_PRECONDITION` and
 * `lnv_layout_instance_root` returns `{0}`.
 * @return None.
 * @ownership Releases `inst` and its retained `LnvLayoutDoc` reference(s).
 * @thread owner-thread
 * @stability stable
 */
LNV_API void lnv_layout_instance_destroy(LnvLayoutInstance *inst);

/**
 * Return the root `LnvNode` created for `inst` (or `{0}` if `inst` is NULL, being destroyed /
 * pending deferred destruction, or called on the wrong thread).
 * @return Borrowed `LnvNode` handle.
 * @ownership Borrowed handle owned by `ui`.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvNode lnv_layout_instance_root(const LnvLayoutInstance *inst);

/**
 * Replace the borrowed `LnvModel` on `inst` (passing NULL detaches model subscriptions and restores
 * bindings, including `TWO_WAY` bindings, to their `fallback` values when present) and re-evaluate
 * all bindings, `when`, and `Repeat` blocks across the entire tree.
 * If rebinding fails on one node, that binding falls back to its `fallback` value while traversal
 * continues for the rest of the tree, any pending sync queue is still drained, and the first error
 * is returned.
 * Calling re-entrantly from `inst`'s own callbacks, while a tree mutation is active, or while
 * deferred destruction is pending fails with `LNV_ERR_PRECONDITION`, and so does calling it
 * during layout and draw and in a function that formats an item.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `model` until replaced or `inst` is destroyed.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_layout_instance_set_model(LnvLayoutInstance *inst, LnvModel *model);

/**
 * Evaluates everything in `inst` that contains `tr` again, for example after the application has loaded another
 * language: properties with a fixed key, bindings, and the items of `Repeat` and `when`. Nothing else changes: nodes,
 * focus, scroll positions, selections and what the user has typed stay as they are.
 * A property whose evaluation fails keeps its text, and `on_eval_error` is called; the others go on.
 * @thread owner-thread
 * @ownership None.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_PRECONDITION (called
 *         from a callback of `inst`, or it is being destroyed).
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_instance_retranslate(LnvLayoutInstance *inst);

/**
 * Differentially hot-reload `inst` to `new_doc`, preserving matched `LnvNode` instances (focus,
 * scroll offset, TextField content/cursor/undo, active animations) while updating only changed
 * properties, bindings, and subtrees (RFC-0015 §6.3).
 * On partial failure (e.g. OOM), already-applied mutations are not rolled back, but `inst` returns
 * the error, leaves no half-initialized binding slots (`ui_bind_sub == 0`) or dangling
 * subscriptions, keeps node names consistent with their content, keeps subsequent
 * `lnv_layout_instance_retranslate` error-free, converges when retrying the same `new_doc`, and
 * retains all still-referenced `LnvLayoutDoc` instances to guarantee zero UAF if caller releases
 * `new_doc`.
 * Calling re-entrantly from `inst`'s own callbacks, while a tree mutation is active, or while
 * deferred destruction is pending fails with `LNV_ERR_PRECONDITION`, and so does calling it
 * during layout and draw and in a function that formats an item.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Retains `new_doc` and releases superseded documents upon full convergence.
 * @thread owner-thread
 * @stability stable
 */
LNV_API LnvResult lnv_layout_apply_patch(LnvLayoutInstance *inst, LnvLayoutDoc *new_doc,
                                         LnvLayoutPatchStats *out_stats);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_H */
