#define _GNU_SOURCE
#include "font/backend.h"
#include "font/backends/freetype/internal.h"
#include "font/glyph/intern.h"
#include "util/hash.h"

#include <fontconfig/fontconfig.h>
#include <hb-ft.h>
#include FT_MODULE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef FT_LAST_RESORT_FAMILY
#define FT_LAST_RESORT_FAMILY "JetBrainsMono Nerd Font,JetBrainsMono,JetBrains Mono"
#endif

struct font_handle {
    int pixel_size;
    bool monospace;
};

char **font_list_families(size_t *count)
{
    *count = 0;
    if (!fc_pin())
        return NULL;
    fc_query_lock();
    FcPattern *pattern = FcPatternCreate();
    FcObjectSet *objects = FcObjectSetBuild(FC_FAMILY, NULL);
    FcFontSet *fonts = pattern && objects ? FcFontList(NULL, pattern, objects) : NULL;
    char **names = fonts ? calloc((size_t)fonts->nfont + 1, sizeof(*names)) : NULL;
    bool ok = names != NULL;
    for (int i = 0; ok && i < fonts->nfont; i++) {
        FcChar8 *family = NULL;
        if (FcPatternGetString(fonts->fonts[i], FC_FAMILY, 0, &family) != FcResultMatch)
            continue;
        bool duplicate = false;
        for (size_t j = 0; j < *count; j++)
            duplicate |= !strcmp(names[j], (char *)family);
        if (duplicate) continue;
        names[*count] = strdup((char *)family);
        if (!names[*count]) ok = false;
        else (*count)++;
    }
    if (fonts) FcFontSetDestroy(fonts);
    if (objects) FcObjectSetDestroy(objects);
    if (pattern) FcPatternDestroy(pattern);
    fc_query_unlock();
    fc_unpin();
    if (!ok) {
        for (size_t i = 0; i < *count; i++) free(names[i]);
        free(names);
        names = NULL;
        *count = 0;
    }
    return names;
}

static __thread unsigned synced_epoch = 0;

static const char *env_first(const char *a, const char *b)
{
    const char *v = getenv(a);
    return v ? v : getenv(b);
}

static bool ft_fit_coverable(const uint32_t *cps, int len, uint16_t flags,
                             bool emoji, uint8_t phase, struct glyph *g)
{
    if (!run_coverable(cps, len))
        return false;
    struct font_face_query q = FONT_FACE_QUERY(cps[0], emoji);
    struct shaped_run run;
    int i;
    while ((i = font_next_face_covering(&q, cps, len)) >= 0)
        if (font_shape(i, cps, len, flags, 0, &run) != FONT_SHAPE_UNAVAILABLE &&
            font_fit_single(&run, phase, g))
            return true;
    return false;
}

static bool ft_new_library(void)
{
    if (FT_Init_FreeType(&ft_lib) != 0)
        return false;
    FT_Bool no_darken = 1;
    FT_Property_Set(ft_lib, "cff", "no-stem-darkening", &no_darken);
    FT_Property_Set(ft_lib, "type1", "no-stem-darkening", &no_darken);
    FT_Property_Set(ft_lib, "t1cid", "no-stem-darkening", &no_darken);
    FT_Property_Set(ft_lib, "autofit", "no-stem-darkening", &no_darken);
    font_hinting_init_library(ft_lib);
    return true;
}

static bool ft_init(void)
{
    if (ft_lib)
        return true;
    if (!ft_new_library())
        return false;
    if (!fc_pin()) {
        FT_Done_FreeType(ft_lib);
        ft_lib = NULL;
        return false;
    }
    if (font_hinting_has_auto_axis())
        ft_apply_hinting();

    ft_reload_family(font_get_family());
    fc_unpin();
    return true;
}

/* Owned copy of the active family list. */
static char *active_family;

/* True when the last face open asked for a cell font. The embedded playing
 * card face serves cell glyphs only, so a proportional font set leaves it
 * out of the fallback list. */
static bool cell_mode = true;

bool ft_cell_mode(void)
{
    return cell_mode;
}

/* Returns `list` when it names a family list, or the configured family list
 * when `list` is NULL or empty. The result is borrowed. */
static const char *family_or_default(const char *list)
{
    return list && list[0] ? list : font_get_family();
}

/*
 * The backend holds one family set for the process, so replacing it affects
 * every thread. Other threads reload their face tables at their next backend
 * call, when they see the incremented ft_sync_epoch.
 */
bool ft_family_ensure(const char *family_list)
{
    const char *want = family_or_default(family_list);
    if (active_family && !strcmp(active_family, want))
        return true;
    ft_reload_family(want);
    return active_family && !strcmp(active_family, want);
}

void ft_reload_family(const char *family_list)
{
    if (!ft_lib)
        return;
    const char *want = family_or_default(family_list);
    char *next = strdup(want);
    if (!next)
        return;
    free(active_family);
    active_family = next;
    bool pinned = fc_pin();
    shape_thread_reset();
    fallback_destroy();
    release_all_faces();
    fallback_coverage_reset();
    load_named_face(want);
    if (!num_faces) load_named_face(FT_LAST_RESORT_FAMILY);
    if (!num_faces) load_named_face("monospace");
    if (num_faces) {
        int px = font_size_px((struct font_size){0});
        size_face(faces[0].styles[0], px);
        faces[0].applied_px = px;
        struct font_metrics m = ft_measure_cell(faces[0].styles[0], px, true);
        font_thread_metrics_set(&m);
    }

    const char *unicode_env = env_first("WSAP_ALL_UNICODE", "WSAP_ALL_UNICODE_FONT");
    load_named_face(unicode_env);
    defer_named_face("Noto Color Emoji");
    face_snapshot_configured();
    build_cfg_usable();
    synced_epoch = atomic_fetch_add_explicit(&ft_sync_epoch, 1,
                                             memory_order_release) + 1;
    if (pinned)
        fc_unpin();
}

static void ft_destroy(void)
{
    if (!ft_lib && !shape_buffer_live() && !num_faces && !fallback_ready() && !fc_ready)
        return;
    shape_thread_reset();
    face_stamp = 0;
    fallback_destroy();
    fallback_coverage_reset();
    release_all_faces();
    faces_release_table();
    face_cfg_specs_destroy();

    if (ft_lib) {
        FT_Done_FreeType(ft_lib);
        ft_lib = NULL;
    }
    fc_fini();
    synced_epoch = 0;
    atomic_fetch_add_explicit(&ft_sync_epoch, 1, memory_order_release);
}

static bool ft_thread_attach(void)
{
    unsigned e = atomic_load_explicit(&ft_sync_epoch, memory_order_acquire);
    if (ft_lib && synced_epoch == e)
        return true;
    release_all_faces();
    shape_thread_reset();
    fallback_thread_reset();
    if (ft_lib)
        FT_Done_FreeType(ft_lib);
    ft_lib = NULL;
    if (!ft_new_library())
        return false;
    face_reload_configured();
    if (!num_faces) {
        faces_release_table();
        FT_Done_FreeType(ft_lib);
        ft_lib = NULL;
        synced_epoch = 0;
        return false;
    }
    synced_epoch = e;
    return true;
}

static void ft_thread_detach(void)
{
    release_all_faces();
    faces_release_table();
    shape_thread_reset();
    face_stamp = 0;
    fallback_thread_reset();
    if (ft_lib) {
        FT_Done_FreeType(ft_lib);
        ft_lib = NULL;
    }
    synced_epoch = 0;
}

static bool ft_thread_ready(void)
{
    unsigned e = atomic_load_explicit(&ft_sync_epoch, memory_order_acquire);
    if (ft_lib && synced_epoch == e)
        return true;
    return ft_thread_attach();
}

static font_handle_t *ft_face_open(const struct font_desc *desc)
{
    if (!desc || !ft_thread_ready())
        return NULL;
    if (!ft_family_ensure(desc->family_list))
        return NULL;
    struct font_handle *face = calloc(1, sizeof(*face));
    if (!face)
        return NULL;
    face->pixel_size = font_size_px(desc->size);
    face->monospace = !desc->proportional;
    cell_mode = !desc->proportional;
    return face;
}

static void ft_face_close(font_handle_t *face)
{
    free(face);
}

static bool ft_face_metrics(font_handle_t *face, struct font_metrics *out)
{
    if (!face || !out)
        return false;
    if (!ft_thread_ready())
        return false;
    if (!num_faces)
        return false;
    ensure_primary_face(0);
    if (!faces[0].styles[0])
        return false;

    ft_size_faces(face->pixel_size);
    struct font_metrics m = ft_measure_cell(faces[0].styles[0], face->pixel_size,
                                            face->monospace);
    m.pixel_size = face->pixel_size;
    font_thread_metrics_set(&m);
    *out = m;
    return true;
}

static bool ft_rasterize_glyph(font_handle_t *face, uint32_t codepoint, uint16_t style,
                               uint8_t phase, const struct font_metrics *m,
                               struct glyph *out)
{
    if (!ft_thread_ready())
        return false;
    ft_cell_aligned = !face || face->monospace;
    face_activate(m);

    uint32_t cps[UNICODE_GRAPHEME_MAX_LEN];
    int len = glyph_intern_expand(codepoint, cps, UNICODE_GRAPHEME_MAX_LEN);
    if (len > 1) {
        bool emoji = font_prefers_emoji(cps[0], style) ||
                     font_prefers_emoji(cps[len - 1], style);
        if (ft_fit_coverable(cps, len, style, emoji, phase, out))
            return true;
    }

    return ft_fit_coverable(&codepoint, 1, style,
                            font_prefers_emoji(codepoint, style), phase, out);
}

static bool core_unchanged(const struct shaped_run *run, const struct font_window *w)
{
    FT_Face ft = faces[run->slot].styles[run->variant];
    int seen = 0;
    for (int k = 0; k < run->count; k++) {
        const struct shaped_glyph *g = &run->glyphs[k];
        int c = g->cluster - w->core;
        if (c < 0 || c >= w->core_len)
            continue;
        if (g->x_off || g->y_off || !ft ||
            g->gid != FT_Get_Char_Index(ft, w->cps[g->cluster]))
            return false;
        seen++;
    }
    return seen == w->core_len;
}

static void keep_core(struct shaped_run *run, const struct font_window *w)
{
    int n = 0;
    for (int k = 0; k < run->count; k++) {
        struct shaped_glyph g = run->glyphs[k];
        int c = g.cluster - w->core;
        if (c < 0 || c >= w->core_len)
            continue;
        g.cluster = (uint16_t)c;
        run->glyphs[n++] = g;
    }
    run->count = n;
}

static enum font_run_result ft_shape_run(font_handle_t *face, const struct font_window *w,
                                         const struct font_metrics *m, struct glyph *cells)
{
    (void)face;
    if (!ft_thread_ready())
        return FONT_RUN_UNAVAILABLE;
    face_activate(m);
    const uint32_t *cps = w->cps;
    int len = w->len;
    uint16_t style = w->style;

    int dead_at;
    uint64_t cfg_and =
        ft_scan_run(cps, len, style & FONT_STYLE_VARIANT_MASK,
                    NULL, &dead_at);
    if (dead_at >= 0)
        return FONT_RUN_UNAVAILABLE;

    struct font_face_query q = FONT_FACE_QUERY(cps[0], false);
    q.cfg_mask = cfg_and;
    if (!cfg_and && !fallback_run_covered(cps, len))
        return FONT_RUN_UNAVAILABLE;

    bool retry_suffix = false;
    struct shaped_run run;
    int i;
    while ((i = font_next_face_for_run(&q, cps, len, style)) >= 0) {
        if (faces[i].is_emoji)
            continue;
        if (q.vfail)
            retry_suffix = true;
        enum font_shape_result r = font_shape(i, cps, len, style, w->script, &run);
        if (r == FONT_SHAPE_UNAVAILABLE) {
            retry_suffix = true;
            continue;
        }
        if (r == FONT_SHAPE_NO_SUBST || core_unchanged(&run, w))
            return retry_suffix ? FONT_RUN_UNAVAILABLE : FONT_RUN_UNCHANGED;
        keep_core(&run, w);
        if (run.count && font_fit_cells(&run, w->core_len, cells))
            return FONT_RUN_SHAPED;
        retry_suffix = true;
    }
    return FONT_RUN_UNAVAILABLE;
}

/* Runs the coverage scan on an attached thread. When the thread cannot
 * attach, returns zero coverage and marks the first code point of a non-empty
 * run dead. */
static uint64_t ft_backend_scan_run(const uint32_t *cps, int len, uint16_t style,
                                    uint64_t *hash, int *dead_at)
{
    if (ft_thread_ready())
        return ft_scan_run(cps, len, style, hash, dead_at);
    uint64_t h = hash64_step(HASH64_BASIS, style);
    for (int k = 0; cps && k < len; k++)
        h = hash64_step(h, cps[k]);
    if (hash)
        *hash = h;
    if (dead_at)
        *dead_at = len > 0 ? 0 : -1;
    return 0;
}

static hb_face_t *ft_layout_face(font_handle_t *face, uint16_t style)
{
    (void)face;
    if (!ft_thread_ready() || !num_faces)
        return NULL;
    ensure_primary_face(0);
    enum font_variant want = font_variant_of(style);
    if (want)
        ensure_styled_face(0, want);
    FT_Face ft = faces[0].styles[want] ? faces[0].styles[want] : faces[0].styles[0];
    return ft ? hb_ft_face_create_referenced(ft) : NULL;
}

const struct font_backend font_backend_freetype = {
    .name = "freetype",
    .init = ft_init,
    .destroy = ft_destroy,
    .thread_attach = ft_thread_attach,
    .thread_detach = ft_thread_detach,
    .open = ft_face_open,
    .close = ft_face_close,
    .measure = ft_face_metrics,
    .rasterize_glyph = ft_rasterize_glyph,
    .scan_run = ft_backend_scan_run,
    .shape_run = ft_shape_run,
    .layout_face = ft_layout_face,
};
