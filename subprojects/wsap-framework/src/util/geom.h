#ifndef WSAP_UTIL_GEOM_H
#define WSAP_UTIL_GEOM_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/geom.h>

struct vector2f {
    float x, y;
};

struct rect2f {
    struct vector2f pos;
    struct vector2f size;
};

struct vector2i {
    union {
        struct { int x, y; };
        int v[2];
    };
};

struct rect2i {
    union {
        struct { int x, y; };
        struct vector2i pos;
    };
    union {
        struct { int width, height; };
        struct vector2i size;
    };
};

struct insets2i {
    union {
        struct { int top, right, bottom, left; };
        struct { int t, r, b, l; };
        int v[4];
    };
};

static inline wui_tk_vec2i vector2i_to_wui(struct vector2i v)
{
    return wui_tk_vec2i_make(v.x, v.y);
}

static inline struct vector2i vector2i_from_wui(wui_tk_vec2i v)
{
    return (struct vector2i){ .x = v.x, .y = v.y };
}

static inline wui_tk_rect2i rect2i_to_wui(struct rect2i r)
{
    return wui_tk_rect2i_make(r.x, r.y, r.width, r.height);
}

static inline struct rect2i rect2i_from_wui(wui_tk_rect2i r)
{
    return (struct rect2i){
        .pos = { .x = r.x, .y = r.y },
        .size = { .x = r.width, .y = r.height },
    };
}

static inline wui_tk_insets2i insets2i_to_wui(struct insets2i i)
{
    return wui_tk_insets2i_make(i.top, i.right, i.bottom, i.left);
}

static inline int geom_min_i(int a, int b)
{
    return wui_tk_min_i32(a, b);
}

static inline int geom_max_i(int a, int b)
{
    return wui_tk_max_i32(a, b);
}

static inline int geom_clamp_i(int v, int lo, int hi)
{
    return wui_tk_clamp_i32(v, lo, hi);
}

/* Saturates 64-bit `v` to the `int` range. */
static inline int geom_sat_i(int64_t v)
{
    return wui_tk_sat_i32(v);
}

/* Divides `v` by two and rounds a half toward positive infinity. */
static inline int64_t geom_half_up(int64_t v)
{
    int64_t n = v + 1;
    return n >= 0 ? n / 2 : -((-n + 1) / 2);
}

/* Adds two vectors, saturating each component. */
static inline struct vector2i vector2i_add(struct vector2i a, struct vector2i b)
{
    return vector2i_from_wui(wui_tk_vec2i_add(vector2i_to_wui(a), vector2i_to_wui(b)));
}

/* Subtracts `b` from `a`, saturating each component. */
static inline struct vector2i vector2i_sub(struct vector2i a, struct vector2i b)
{
    return vector2i_from_wui(wui_tk_vec2i_sub(vector2i_to_wui(a), vector2i_to_wui(b)));
}

static inline struct vector2i vector2i_min(struct vector2i a, struct vector2i b)
{
    return vector2i_from_wui(wui_tk_vec2i_min(vector2i_to_wui(a), vector2i_to_wui(b)));
}

static inline struct vector2i vector2i_max(struct vector2i a, struct vector2i b)
{
    return vector2i_from_wui(wui_tk_vec2i_max(vector2i_to_wui(a), vector2i_to_wui(b)));
}

static inline struct vector2i vector2i_clamp(struct vector2i v,
                                             struct vector2i lo,
                                             struct vector2i hi)
{
    return vector2i_from_wui(wui_tk_vec2i_clamp(vector2i_to_wui(v), vector2i_to_wui(lo), vector2i_to_wui(hi)));
}

static inline struct vector2i vector2i_splat(int v)
{
    return vector2i_from_wui(wui_tk_vec2i_splat(v));
}

static inline bool vector2i_eq(struct vector2i a, struct vector2i b)
{
    return wui_tk_vec2i_eq(vector2i_to_wui(a), vector2i_to_wui(b));
}

static inline bool rect2i_eq(struct rect2i a, struct rect2i b)
{
    return wui_tk_rect2i_eq(rect2i_to_wui(a), rect2i_to_wui(b));
}

/* A rectangle with a zero or negative width or height is empty. */
static inline bool rect2i_is_empty(struct rect2i r)
{
    return wui_tk_rect2i_is_empty(rect2i_to_wui(r));
}

static inline struct vector2i rect2i_end(struct rect2i r)
{
    return vector2i_from_wui(wui_tk_rect2i_end(rect2i_to_wui(r)));
}

/* Tests the half-open bounds of `r`: a point on the right or bottom edge is
 * outside. */
static inline bool rect2i_contains(struct rect2i r, struct vector2i p)
{
    return wui_tk_rect2i_contains(rect2i_to_wui(r), vector2i_to_wui(p));
}

/* Returns the center point. An odd width or height rounds down. */
static inline struct vector2i rect2i_center(struct rect2i r)
{
    return vector2i_from_wui(wui_tk_rect2i_center(rect2i_to_wui(r)));
}

/* True when `a` and `b` overlap or share an edge or a corner. */
static inline bool rect2i_touches(struct rect2i a, struct rect2i b)
{
    return wui_tk_rect2i_touches(rect2i_to_wui(a), rect2i_to_wui(b));
}

/* Creates a rectangle from two corners and clamps a negative size to zero. */
static inline struct rect2i rect2i_from_corners(struct vector2i start,
                                                struct vector2i end)
{
    struct vector2i size = vector2i_sub(end, start);
    return (struct rect2i){
        .pos = start,
        .size = vector2i_max(size, (struct vector2i){ .x = 0, .y = 0 }),
    };
}

static inline struct rect2i rect2i_translate(struct rect2i r,
                                             struct vector2i delta)
{
    r.pos = vector2i_add(r.pos, delta);
    return r;
}

/* Returns the overlap of `a` and `b`; the result is empty when the two do not
 * intersect. */
static inline struct rect2i rect2i_intersect(struct rect2i a, struct rect2i b)
{
    return rect2i_from_corners(vector2i_max(a.pos, b.pos),
                               vector2i_min(rect2i_end(a), rect2i_end(b)));
}

/* Returns the bounding rectangle of `a` and `b`. An empty argument is ignored,
 * and an edge beyond the `int` range saturates. */
__attribute__((always_inline))
static inline struct rect2i rect2i_union(struct rect2i a, struct rect2i b)
{
    return rect2i_from_wui(wui_tk_rect2i_union(rect2i_to_wui(a), rect2i_to_wui(b)));
}

/* Clips `*r` to the rectangle from (0, 0) to `limit`. Returns whether the
 * result has area; a NULL or empty `r` returns false and is unchanged. */
static inline bool rect2i_clip(struct rect2i *r, struct vector2i limit)
{
    if (!r)
        return false;
    wui_tk_rect2i wr = rect2i_to_wui(*r);
    if (!wui_tk_rect2i_clip(&wr, vector2i_to_wui(limit)))
        return false;
    *r = rect2i_from_wui(wr);
    return true;
}

/* Insets `r` by `inset` units on all four sides and clamps a negative size to
 * zero. A negative `inset` grows the rectangle. */
static inline struct rect2i rect2i_inset(struct rect2i r, int inset)
{
    return rect2i_from_wui(wui_tk_rect2i_inset(rect2i_to_wui(r), inset));
}

static inline struct insets2i insets2i_splat(int v)
{
    return (struct insets2i){ .top = v, .right = v, .bottom = v, .left = v };
}

static inline struct insets2i insets2i_sym(int v, int h)
{
    return (struct insets2i){ .top = v, .right = h, .bottom = v, .left = h };
}

static inline bool insets2i_eq(struct insets2i a, struct insets2i b)
{
    return wui_tk_insets2i_eq(insets2i_to_wui(a), insets2i_to_wui(b));
}

/* Returns the left and top insets as a vector. */
static inline struct vector2i insets2i_lead(struct insets2i i)
{
    return vector2i_from_wui(wui_tk_insets2i_lead(insets2i_to_wui(i)));
}

/* Returns the total inset per axis: left + right and top + bottom. */
static inline struct vector2i insets2i_extent(struct insets2i i)
{
    return vector2i_from_wui(wui_tk_insets2i_extent(insets2i_to_wui(i)));
}

/* Shifts `r` by the left and top insets, reduces its size by the extents, and
 * clamps a negative size to zero. */
static inline struct rect2i rect2i_apply_insets(struct rect2i r, struct insets2i insets)
{
    return rect2i_from_wui(wui_tk_rect2i_apply_insets(rect2i_to_wui(r), insets2i_to_wui(insets)));
}

#endif
