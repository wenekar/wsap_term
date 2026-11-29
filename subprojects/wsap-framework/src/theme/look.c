#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "theme/internal.h"
#include "util/app_identity.h"

#include <wui_tk/look.h>
#include <wui_tk/palette.h>

struct look {
    struct theme_catalog catalog;
    const struct app_identity *identity;
    struct appearance *committed;
    struct appearance *preview;
    wui_tk_look wui_look;
    void (*changed)(void *ud);
    void *ud;
    int previewed;
};

static const struct appearance *active(const struct look *look)
{
    return look->preview ? look->preview : look->committed;
}

static void publish(struct look *look)
{
    if (look->changed)
        look->changed(look->ud);
}

static bool is_css_path(const char *ref)
{
    size_t n = strlen(ref);
    return strchr(ref, '/') || (n > 4 && !strcasecmp(ref + n - 4, ".css"));
}

static struct appearance *build_startup(struct look *look, const char *ref)
{
    if (!ref || !ref[0])
        return NULL;
    if (is_css_path(ref))
        return appearance_load(look->identity, NULL, ref, NULL);
    struct theme_entry *e = theme_catalog_find(&look->catalog, ref);
    if (!e) {
        fprintf(stderr, "[%s] unknown theme '%s'\n",
                look->identity && look->identity->id[0] ? look->identity->id : "",
                ref);
        return NULL;
    }
    return appearance_ref(theme_entry_appearance(e, look->identity));
}

static void sync_wui_look_apply(struct look *look, const char *name)
{
    wui_tk_theme_preset preset = WUI_TK_THEME_DARK;
    if (name && wui_tk_theme_preset_parse(wui_tk_cstr(name), &preset)) {
        wui_tk_look_apply_preset(&look->wui_look, preset);
        return;
    }
    wui_tk_theme_polarity pol = WUI_TK_POLARITY_DARK;
    if (name && (strstr(name, "light") || strstr(name, "Light")))
        pol = WUI_TK_POLARITY_LIGHT;
    wui_tk_palette pal = wui_tk_palette_preset(
        pol == WUI_TK_POLARITY_LIGHT ? WUI_TK_THEME_LIGHT : WUI_TK_THEME_DARK);
    wui_tk_look_apply_custom(&look->wui_look, &pal, wui_tk_str_from(NULL, 0));
}

struct look *look_create(const struct app_identity *identity, const char *theme)
{
    struct look *look = calloc(1, sizeof(*look));
    if (!look)
        return NULL;
    look->identity = identity;
    look->catalog.identity = identity;
    wui_tk_look_init(&look->wui_look, WUI_TK_THEME_DARK, NULL);
    look->committed = build_startup(look, theme);
    if (!look->committed)
        look->committed = appearance_load(look->identity, NULL, NULL, NULL);
    if (!look->committed) {
        look_destroy(look);
        return NULL;
    }
    sync_wui_look_apply(look, look->committed->name);
    publish(look);
    return look;
}

void look_destroy(struct look *look)
{
    if (!look)
        return;
    appearance_unref(look->committed);
    appearance_unref(look->preview);
    theme_catalog_destroy(&look->catalog);
    wui_tk_look_destroy(&look->wui_look);
    free(look);
}

void look_set_listener(struct look *look, void (*changed)(void *ud), void *ud)
{
    look->changed = changed;
    look->ud = ud;
}

const struct css_sheet *look_sheet(const struct look *look)
{
    return &active(look)->chrome;
}

const char *look_theme_value(const struct look *look, const char *block,
                             const char *key)
{
    return theme_data_value(&active(look)->data, block, key);
}

int look_theme_count(struct look *look)
{
    if (!look->catalog.scanned)
        theme_catalog_scan(&look->catalog);
    return look->catalog.count;
}

const struct look_theme *look_theme_at(struct look *look, int idx)
{
    if (idx < 0 || idx >= look_theme_count(look))
        return NULL;
    return &look->catalog.items[idx].info;
}

int look_rescan(struct look *look)
{
    look_cancel(look);
    theme_catalog_scan(&look->catalog);
    return look->catalog.count;
}

bool look_preview(struct look *look, int idx)
{
    if (idx < 0 || idx >= look_theme_count(look))
        return false;
    if (look->previewed == idx + 1)
        return true;
    struct appearance *ap =
        theme_entry_appearance(&look->catalog.items[idx], look->identity);
    if (!ap)
        return false;
    appearance_unref(look->preview);
    look->preview = appearance_ref(ap);
    look->previewed = idx + 1;
    sync_wui_look_apply(look, look->catalog.items[idx].info.name);
    publish(look);
    return true;
}

int look_previewed(const struct look *look)
{
    return look->previewed - 1;
}

void look_commit(struct look *look)
{
    if (!look->preview)
        return;
    appearance_unref(look->committed);
    look->committed = look->preview;
    look->preview = NULL;
    look->previewed = 0;
    wui_tk_look_commit(&look->wui_look);
}

void look_cancel(struct look *look)
{
    if (!look->preview)
        return;
    appearance_unref(look->preview);
    look->preview = NULL;
    look->previewed = 0;
    wui_tk_look_cancel(&look->wui_look);
    sync_wui_look_apply(look, look->committed ? look->committed->name : NULL);
    publish(look);
}

const char *look_committed_name(const struct look *look)
{
    return look->committed->name ? look->committed->name : "";
}

bool look_is_committed(struct look *look, int idx)
{
    const char *name = look_committed_name(look);
    const struct look_theme *theme = look_theme_at(look, idx);
    return theme && name[0] && !strcmp(name, theme->name);
}

bool look_apply(struct look *look, const char *theme)
{
    struct appearance *next;
    if (!theme || !theme[0]) {
        next = appearance_load(look->identity, NULL, NULL, NULL);
    } else if (is_css_path(theme)) {
        next = appearance_load(look->identity, NULL, theme, NULL);
    } else {
        struct theme_entry *entry = theme_catalog_find(&look->catalog, theme);
        if (!entry) return false;
        next = appearance_load(look->identity, entry->info.name,
                               entry->info.css_path, &entry->data);
    }
    if (!next) return false;
    appearance_unref(look->preview);
    appearance_unref(look->committed);
    look->preview = NULL;
    look->previewed = 0;
    look->committed = next;
    for (int i = 0; i < look->catalog.count; i++) {
        appearance_unref(look->catalog.items[i].built);
        look->catalog.items[i].built = NULL;
    }
    sync_wui_look_apply(look, look->committed->name);
    publish(look);
    return true;
}
