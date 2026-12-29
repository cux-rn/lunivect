/*
 * Lunivect Ext::Svg - how the parts of it work together (RFC-0056 §3.3).
 * SPDX-License-Identifier: MIT
 *
 * svg_doc.c     the file -> elements and their attributes, in arrays (SvgEl, SvgAttr); what <use> and gradients refer to by id
 * svg_css.c     <style> and style="..." -> each element has the one value of every property that wins
 * svg_value.c   numbers, lengths, colors, transforms; path data -> points and verbs
 * svg_draw.c    a walk through the elements, with an array for the way back -> SvgOp: what is drawn, in the units of the drawing
 * svg_group.c   clip-path, mask, opacity: decided when all that is in the group is known
 * svg_paint.c   gradients
 * svg_tidy.c    paths that cross themselves -> paths that a canvas can fill
 * svg_write.c   the operations -> LNVD
 * svg.c         the public functions
 *
 * The file may be anything. So everything that is taken from it is checked where it is read; nothing calls itself; everything that
 * can be repeated by reference (<use>) is counted (lnv_svg_step_).
 */
#ifndef LNV_EXT_SVG_INTERNAL_H
#define LNV_EXT_SVG_INTERNAL_H

#include "../../render2d/drawing_internal.h"   /* the format */
#include "svg_xml.h"

#include "lunivect/ext/svg.h"

#define SVG_MAX_USE_DEPTH 16u
#define SVG_MAX_HREFS 8u              /* gradients that take from gradients */
#define SVG_MAX_STYLE_BYTES 65536u
#define SVG_MAX_RULES 1024u
#define SVG_MAX_MATCHES 16000000u     /* SvgDoc::matches */
#define SVG_MAX_PATH_POINTS 65536u    /* LNV_CANVAS_MAX_PATH_POINTS */
#define SVG_WORK_OF_ONE 4096u         /* SvgDoc::work is at most so much for each of LnvSvgLimits::max_drawn: the most that a real
                                       * file of 11000 needed was a tenth of that, and the next one 1/300 */
#define SVG_NONE 0xFFFFFFFFu

/* ---- Names. The order is that of the tables in svg_doc.c, and there that of the bytes. ---- */

enum {
    SVG_A_CLASS, SVG_A_CLIP_PATH, SVG_A_CLIP_RULE, SVG_A_CLIP_UNITS, SVG_A_COLOR, SVG_A_CX, SVG_A_CY, SVG_A_D, SVG_A_DISPLAY,
    SVG_A_FILL, SVG_A_FILL_OPACITY, SVG_A_FILL_RULE, SVG_A_FILTER, SVG_A_FX, SVG_A_FY, SVG_A_GRADIENT_TRANSFORM, SVG_A_GRADIENT_UNITS,
    SVG_A_HEIGHT, SVG_A_HREF, SVG_A_ID, SVG_A_MARKER, SVG_A_MARKER_END, SVG_A_MARKER_MID, SVG_A_MARKER_START, SVG_A_MASK, SVG_A_MASK_TYPE,
    SVG_A_MASK_CONTENT_UNITS, SVG_A_MASK_UNITS, SVG_A_MIX_BLEND_MODE, SVG_A_OFFSET, SVG_A_OPACITY, SVG_A_OVERFLOW, SVG_A_PAINT_ORDER,
    SVG_A_POINTS, SVG_A_PRESERVE_ASPECT, SVG_A_R, SVG_A_REQUIRED_EXTENSIONS, SVG_A_REQUIRED_FEATURES, SVG_A_RX, SVG_A_RY, SVG_A_SPREAD,
    SVG_A_STOP_COLOR, SVG_A_STOP_OPACITY, SVG_A_STROKE, SVG_A_DASHES, SVG_A_DASH_OFFSET, SVG_A_CAP, SVG_A_JOIN, SVG_A_MITER,
    SVG_A_STROKE_OPACITY, SVG_A_STROKE_WIDTH, SVG_A_STYLE, SVG_A_SYSTEM_LANGUAGE, SVG_A_TRANSFORM, SVG_A_TRANSFORM_ORIGIN, SVG_A_VECTOR_EFFECT,
    SVG_A_VIEW_BOX, SVG_A_VISIBILITY, SVG_A_WIDTH, SVG_A_X, SVG_A_X1, SVG_A_X2, SVG_A_Y, SVG_A_Y1, SVG_A_Y2,
    SVG_A_NAMED,                       /* how many have a name in the table */
    SVG_A_XLINK_HREF = SVG_A_NAMED,
    SVG_A_COUNT
};

enum {
    SVG_E_OTHER,                       /* not drawn, and nothing is missing */
    SVG_E_ANIMATE, SVG_E_CIRCLE, SVG_E_CLIP_PATH, SVG_E_DEFS, SVG_E_ELLIPSE, SVG_E_GROUP, SVG_E_IMAGE, SVG_E_LINE, SVG_E_LINEAR, SVG_E_MASK,
    SVG_E_PATH, SVG_E_PATTERN, SVG_E_POLYGON, SVG_E_POLYLINE, SVG_E_RADIAL, SVG_E_RECT, SVG_E_SCRIPT, SVG_E_STOP, SVG_E_STYLE, SVG_E_SVG,
    SVG_E_SWITCH, SVG_E_SYMBOL, SVG_E_TEXT, SVG_E_USE
};

/* ---- What was in the file ---- */

typedef struct SvgAttr {
    uint32_t at;
    uint32_t id_len;                   /* SVG_A_* << 24 | bytes */
} SvgAttr;

#define SVG_EL_CONDITION 0x1u          /* <switch> does not take it */
#define SVG_EL_FULL 0x2u               /* <text>: there are letters in it */
#define SVG_EL_ACTIVE 0x4u             /* the walk is in what it refers to */

typedef struct SvgEl {
    uint32_t at;                       /* its `<` */
    uint32_t parent, child, next;      /* 0: none. Element 0 is nothing, element 1 is the outermost <svg>. */
    uint32_t last;                     /* child */
    uint32_t attr;                     /* the first */
    uint32_t cache;                    /* index + 1 of what was made of it: SvgPath, the stops of a gradient; SVG_NONE: nothing came of it */
    uint16_t noted;                    /* LNV_SVG_LEFT_* that were counted for it */
    uint8_t attrs, tag, flags;
} SvgEl;

/* ---- What is drawn ---- */

typedef struct SvgXf {
    double m[6];                       /* a b c d e f: x' = a x + c y + e, y' = b x + d y + f */
} SvgXf;

typedef struct SvgBox {
    float x0, y0, x1, y1;              /* x0 > x1: empty */
} SvgBox;

typedef struct SvgPath {
    uint32_t verb, verbs, point, points;
    SvgBox box;                        /* of the points on the curves, not of the control points */
    uint32_t tidy[2];                  /* for each fill rule: index + 1 of the path to fill instead of it (svg_tidy.c), or of itself */
    uint32_t out_verb, out_point; /* lnv_svg_write_: + 1 */
} SvgPath;

typedef struct SvgStroke {
    float width, miter, offset;
    uint32_t dash, dashes;             /* in SvgDoc::dashes */
    uint8_t cap, join;
    uint32_t out_dash;            /* lnv_svg_write_: + 1 */
} SvgStroke;

typedef struct SvgStop {
    float offset, alpha;
    uint8_t rgb[3];
    bool current;
} SvgStop;

typedef struct SvgGradient {
    uint32_t stop, stops;              /* in SvgDoc::stops */
    uint32_t spread;                   /* LNV_GRADIENT_* */
    float v[9];                        /* linear: x0 y0 x1 y1; radial: cx cy r a b c d e f */
} SvgGradient;

/* One command, or the place of one that a group has begun with and may not need (op = 0). */
typedef struct SvgOp {
    uint8_t op;                        /* LNV_LNVD_* */
    uint8_t rule;                      /* FILL_PATH, CLIP_PATH: LNV_FILL_*; MASK: 1 = by brightness */
    uint8_t paint;                     /* LNV_LNVD_PAINT_* */
    uint8_t rgb[3];
    float alpha;                       /* of the paint, or of the layer; 0..1 */
    uint32_t gradient;
    uint32_t xf;                       /* from the units of the element to those of the drawing: for commands with a paint */
    uint32_t path, stroke;             /* path: LAYER and MASK have the index of their POP here */
    float v[5];                        /* FILL_RECT: x y w h radius; FILL_ELLIPSE, CLIP_RECT: x y w h */
    SvgBox box;                        /* what it covers, in the units of the drawing */
} SvgOp;

/* ---- Everything ---- */

struct SvgDoc;
/* Called when everything is known and nothing is written: for the tool svgc */
typedef void (*SvgEdit)(struct SvgDoc *d, void *user);

typedef struct SvgDoc {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvSvgLimits limits;
    size_t max_memory, memory;         /* for what is made of the file, without what is drawn */
    char *text;                        /* the copy that SvgSlice is about */
    uint32_t size;
    const char *file;                  /* what lines and columns are counted in */
    LnvResult result;                  /* the first error: everything stops */
    uint32_t error_at;
    const char *error;
    LnvSvgReport report;
    uint32_t note_at;                  /* the first thing that is left out */
    uint32_t kind_at[16];

    LnvVec els, attrs;                 /* SvgEl, SvgAttr */
    LnvVec ids;                        /* uint32_t: elements that have an id, in the order of the ids */
    LnvVec rules, parts, decls;        /* svg_css.c */
    uint32_t style_bytes;
    uint32_t matches;                  /* parts of selectors looked at for elements, and declarations that were said to them */
    bool own_variables;                /* there is a `--name: value` somewhere */

    uint32_t steps;                    /* elements on the way */
    LnvVec points, verbs, dashes;      /* LnvVec2, LnvPathVerb, float */
    LnvVec paths, strokes, xfs, ops;   /* SvgPath, SvgStroke, SvgXf, SvgOp */
    LnvVec stops, gradients;           /* SvgStop, SvgGradient */
    uint32_t work;                     /* what else can be repeated: letters that are read, operations of groups in groups */
    uint32_t pairs;                    /* of lines, that were compared (svg_tidy.c) */
    uint32_t tangle;                   /* crossings and lines of the paths that were replaced */
    float width, height;
    SvgEdit edit;                      /* may be NULL */
    void *edit_user;
    SvgBox world;                      /* the drawing and a bit around it: nobody sees what is behind that */
} SvgDoc;

/* lnv_svg_compile, with a look at what is in the picture before it is written */
LnvResult lnv_svg_compile_(LnvContext *ctx, const LnvSvgDesc *desc, SvgEdit edit, void *user, uint8_t **out_data, size_t *out_size, LnvSvgReport *report);

/* All of these: after an error (SvgDoc::result) nothing is done, and false or NULL comes back. */
bool lnv_svg_fail_(SvgDoc *d, LnvResult result, const char *what, uint32_t at);
/* Something is left out. `el`: counted once for each kind (0: always); `about`: a piece of the file for the message. */
void lnv_svg_note_(SvgDoc *d, uint32_t el, uint32_t left, SvgSlice about);
SvgSlice lnv_svg_begin_(const SvgDoc *d, uint32_t el); /* `<rect`: where it is, and what */
/* `n` more elements at the end, zeroed. */
void *lnv_svg_add_(SvgDoc *d, LnvVec *v, size_t n);
/* The same for what is made of the file: counted. */
void *lnv_svg_keep_(SvgDoc *d, LnvVec *v, size_t n);
/* One more element on the way through the picture. */
bool lnv_svg_step_(SvgDoc *d, uint32_t el);
/* Whoever reads letters, or goes over something that is there, once for each time that it is used, says how much that is, before.
 * Without it a <use> in <use> of an attribute of 200 KB takes a quarter of a minute. */
bool lnv_svg_work_(SvgDoc *d, uint32_t more);

LNV_INLINE SvgEl *svg_el(const SvgDoc *d, uint32_t index) { return LNV_VEC_AT(&d->els, SvgEl, index); }
LNV_INLINE SvgSlice svg_slice(uint32_t at, uint32_t len)
{
    SvgSlice s;
    s.at = at;
    s.len = len;
    return s;
}

/* svg_doc.c */
typedef bool (*SvgBefore)(const void *user, uint32_t a, uint32_t b);
void lnv_svg_sort_(uint32_t *v, size_t n, SvgBefore before, const void *user);
void lnv_svg_doc_read_(SvgDoc *d);
/* SVG_A_*, SVG_A_COUNT if there is no such name. */
uint32_t lnv_svg_attr_name_(const char *s, uint32_t len);
uint32_t lnv_svg_element_name_(const char *s, uint32_t len);
bool lnv_svg_find_(const SvgDoc *d, uint32_t el, uint32_t attr, SvgSlice *out);
/* The element that `ref` ("#id") means; 0 and a note for `el` if there is none. */
uint32_t lnv_svg_target_(SvgDoc *d, uint32_t el, SvgSlice ref);

/* svg_css.c */
void lnv_svg_css_init_(SvgDoc *d);
void lnv_svg_css_sheet_(SvgDoc *d, SvgSlice text);
void lnv_svg_css_apply_(SvgDoc *d);   /* once, after the last sheet */

/* svg_value.c. The functions that read take a piece of text and move its beginning behind what they have read. */
SvgSlice lnv_svg_trim_(const SvgDoc *d, SvgSlice s);
bool lnv_svg_same_(const SvgDoc *d, SvgSlice s, const char *lower);                 /* in any case */
uint32_t lnv_svg_word_(const SvgDoc *d, SvgSlice s, const char *words, uint32_t none); /* which of "a b c "; `none` if it is another */
void lnv_svg_commas_(const SvgDoc *d, SvgSlice *s);                                 /* blanks, and one comma */
bool lnv_svg_number_(const SvgDoc *d, SvgSlice *s, double *out);
bool lnv_svg_length_(const SvgDoc *d, SvgSlice *s, double whole, double *out);      /* `whole`: what 100% is */
bool lnv_svg_share_(const SvgDoc *d, SvgSlice s, float *out);                       /* 0..1, or percent */
typedef struct SvgColor {
    uint8_t rgb[3];
    bool current;                      /* the color that the application gives */
    float alpha;
} SvgColor;
bool lnv_svg_color_(const SvgDoc *d, SvgSlice s, SvgColor *out);
bool lnv_svg_transform_(const SvgDoc *d, SvgSlice s, SvgXf *out);
SvgXf lnv_svg_xf_mul_(const SvgXf *outer, const SvgXf *inner);
SvgXf lnv_svg_xf_make_(double a, double b, double c, double dd, double e, double f);
LnvVec2 lnv_svg_xf_point_(const SvgXf *xf, double x, double y);
bool lnv_svg_xf_fits_(const SvgXf *xf);                                             /* numbers that LNVD takes */
SvgBox lnv_svg_xf_box_(const SvgXf *xf, SvgBox box);
void lnv_svg_box_add_(SvgBox *box, SvgBox more);
SvgBox lnv_svg_box_common_(SvgBox a, SvgBox b);                                     /* svg_box_none if there is nothing */
LNV_INLINE SvgBox svg_box_none(void)
{
    SvgBox b;
    b.x0 = b.y0 = LNV_LNVD_MAX_COORD;
    b.x1 = b.y1 = -LNV_LNVD_MAX_COORD;
    return b;
}

/* Paths are written at the end of SvgDoc::points: begin, any number of the others, end. */
typedef struct SvgPen {
    SvgPath path;
    double x, y;                       /* where it is */
    double sx, sy;                     /* where this outline began */
    bool open;                         /* a move is written for it */
    bool moved;                        /* and it has been anywhere else */
    bool bad;                          /* a number is too large, or there are too many points */
} SvgPen;
void lnv_svg_pen_begin_(SvgDoc *d, SvgPen *p);
void lnv_svg_pen_move_(SvgPen *p, double x, double y);
void lnv_svg_pen_line_(SvgDoc *d, SvgPen *p, double x, double y);
void lnv_svg_pen_quad_(SvgDoc *d, SvgPen *p, double cx, double cy, double x, double y);
void lnv_svg_pen_cubic_(SvgDoc *d, SvgPen *p, double ax, double ay, double bx, double by, double x, double y);
void lnv_svg_pen_arc_(SvgDoc *d, SvgPen *p, double rx, double ry, double degrees, bool large, bool sweep, double x, double y);
void lnv_svg_pen_close_(SvgDoc *d, SvgPen *p);
/* Index + 1 of the path; 0: nothing in it (or `bad`, and everything is taken back). */
uint32_t lnv_svg_pen_end_(SvgDoc *d, SvgPen *p);
/* The attribute `d`. False: it is wrong somewhere; what is before that is in the path. */
bool lnv_svg_path_data_(SvgDoc *d, SvgPen *p, SvgSlice s);

/* ---- The walk ---- */

enum { SVG_PAINT_NONE, SVG_PAINT_COLOR, SVG_PAINT_SERVER };

typedef struct SvgPaintStyle {
    uint8_t kind;                      /* SVG_PAINT_* */
    uint8_t fallback;                  /* of a SERVER that cannot be drawn: NONE or COLOR */
    SvgColor color;
    SvgSlice ref;                      /* "#id" */
} SvgPaintStyle;

/* What elements inherit */
typedef struct SvgStyle {
    SvgPaintStyle fill, stroke;
    SvgColor color;
    float fill_opacity, stroke_opacity, width, miter;
    double dash_offset;
    SvgSlice dashes, marker;           /* len 0: none */
    uint8_t cap, join, fill_rule, clip_rule;
    bool hidden, stroke_first;
    float view_w, view_h;              /* what 100% is */
} SvgStyle;

enum { SVG_GROUP_VIEW, SVG_GROUP_CLIP, SVG_GROUP_REGION, SVG_GROUP_MASK, SVG_GROUP_OPACITY };
#define SVG_MAX_GROUPS 12u             /* a view, 8 clips, a mask with its region, an opacity */

typedef struct SvgGroup {
    uint8_t kind;
    bool inside;                       /* the walk was in the mask: only its end is missing */
    uint32_t el;                       /* CLIP: <clipPath>, MASK: <mask> */
    float alpha;                       /* OPACITY */
} SvgGroup;

/* An element that the walk is in */
typedef struct SvgFrame {
    uint32_t next;                     /* the child that comes next; 0: none */
    bool single;                       /* only that one */
    bool white;                        /* in a <clipPath> that is drawn as a mask */
    bool used;                         /* it is a <use>: what comes next takes its size */
    uint8_t groups;
    uint32_t uses;                     /* <use> in <use> */
    uint32_t target;                   /* SVG_EL_ACTIVE ends with the frame; 0: none */
    uint32_t first;                    /* the place of the first group in SvgDoc::ops; the others follow */
    uint32_t places, layers;           /* what the commands inside take of LNVD's limits, without the transform of a shape */
    uint32_t max_places, max_layers;   /* what they may take */
    float use_w, use_h;                /* < 0: it says nothing */
    SvgStyle style;
    SvgXf own, xf;                     /* from its own units and from those of what is in it (x, y, viewBox) to those of the drawing */
    SvgGroup group[SVG_MAX_GROUPS];
} SvgFrame;

typedef struct SvgWalk {
    SvgDoc *d;
    uint32_t el;
    SvgSlice p[SVG_A_COUNT];           /* of `el`; at = SVG_NONE: not written */
    float view_w, view_h;              /* for gradients: what 100% is where they are used */
    LnvVec frames;
} SvgWalk;

LNV_INLINE SvgFrame *svg_top(const SvgWalk *w) { return LNV_VEC_AT(&w->frames, SvgFrame, w->frames.count - 1u); }
LNV_INLINE bool svg_has(const SvgWalk *w, uint32_t id) { return w->p[id].at != SVG_NONE; }
LNV_INLINE SvgOp *svg_op(const SvgDoc *d, uint32_t index) { return LNV_VEC_AT(&d->ops, SvgOp, index); }

/* What an element is, without its paint: in its own units */
typedef struct SvgShape {
    uint8_t op;                        /* FILL_PATH, FILL_RECT, FILL_ELLIPSE; 0: nothing */
    bool line;                         /* one straight line: nothing to fill, and it does not cross itself */
    bool corners;                      /* a stroke has joins */
    float v[5];                        /* as in SvgOp */
    uint32_t path;                     /* index + 1; 0: not made yet */
    SvgBox box;
} SvgShape;

/* svg_draw.c */
void lnv_svg_draw_(SvgDoc *d);
void lnv_svg_values_(SvgWalk *w, uint32_t el);                  /* SvgWalk::p */
void lnv_svg_unread_(SvgWalk *w, uint32_t id);                  /* note that the value of it is not understood */
double lnv_svg_len_(SvgWalk *w, uint32_t id, double whole, double normal);
bool lnv_svg_url_(const SvgDoc *d, SvgSlice *s, SvgSlice *ref); /* url(#a) at the beginning */
void lnv_svg_style_read_(SvgWalk *w, SvgStyle *st);
/* The style of `el` where it stands in the file, whoever refers to it. SvgWalk::p is that of `el` then. */
void lnv_svg_style_of_(SvgWalk *w, uint32_t el, SvgStyle *st);
SvgXf lnv_svg_element_xf_(SvgWalk *w, uint32_t id, const SvgXf *outer); /* outer * the attribute */
bool lnv_svg_shape_(SvgWalk *w, const SvgStyle *st, uint32_t tag, bool shared, SvgShape *out);
uint32_t lnv_svg_outline_(SvgDoc *d, SvgShape *s);              /* SvgShape::path */
uint32_t lnv_svg_xf_keep_(SvgDoc *d, const SvgXf *xf);
SvgFrame *lnv_svg_push_(SvgWalk *w);                            /* a copy of the top one, without its groups */

/* svg_group.c: clip-path, mask, opacity, the edges of a view */
/* What SvgWalk::p says about it: places for the commands. `view`: x y w h that it is cut to, or NULL. False: nothing of it is seen. */
bool lnv_svg_open_groups_(SvgWalk *w, SvgFrame *f, const double *view, float opacity);
void lnv_svg_leave_(SvgWalk *w);                                /* the top frame has no more children */

/* svg_paint.c: false: draw nothing */
bool lnv_svg_paint_server_(SvgWalk *w, const SvgStyle *st, const SvgPaintStyle *paint, const SvgShape *shape, SvgOp *op);

/* svg_tidy.c: index + 1 of a path that can be filled with the same rule; 0: it has no area */
uint32_t lnv_svg_tidy_(SvgDoc *d, uint32_t el, uint32_t path, uint32_t rule, const SvgXf *xf);

/* svg_write.c */
void lnv_svg_write_(SvgDoc *d, uint8_t **out_data, size_t *out_size);

#endif /* LNV_EXT_SVG_INTERNAL_H */
