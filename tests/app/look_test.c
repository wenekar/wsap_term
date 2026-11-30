#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/look.h>
#include <wui_tk/platform.h>
#include <wui_tk/str.h>

static char user_themes[4096];
static wui_tk_app_identity identity;

static void write_file(const char *dir, const char *name, const char *text)
{
    char path[8192];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    assert(f);
    int written = fputs(text, f);
    int closed = fclose(f);
    assert(written >= 0 && closed == 0);
}

static wui_tk_look open_look(const char *theme)
{
    wui_tk_look look = {0};
    assert(wui_tk_look_init_catalog(&look, (wui_tk_str){0}, NULL) == WUI_TK_OK);
    wui_tk_look_set_identity(&look, &identity);
#ifdef WSAP_DEV_THEMES_DIR
    wui_tk_look_set_dev_themes_dir(&look, wui_tk_cstr(WSAP_DEV_THEMES_DIR));
#endif
    if (theme && *theme) {
        wui_tk_str trimmed = wui_tk_str_trim(wui_tk_cstr(theme));
        if (!wui_tk_str_is_empty(trimmed))
            (void)wui_tk_look_apply_name(&look, trimmed);
    }
    return look;
}

static int theme_index(const wui_tk_look *a, const char *name)
{
    size_t count = wui_tk_look_theme_count(a);
    wui_tk_str target = wui_tk_cstr(name);
    for (size_t i = 0; i < count; i++) {
        wui_tk_look_theme t = {0};
        if (wui_tk_look_theme_at(a, i, &t) && wui_tk_str_eq(t.name, target))
            return (int)i;
    }
    return -1;
}

static bool theme_named(const wui_tk_look *a, const char *name,
                        wui_tk_look_theme *out)
{
    int idx = theme_index(a, name);
    return idx >= 0 && wui_tk_look_theme_at(a, (size_t)idx, out);
}

/* The app layers the theme sheet over its own sheet, which holds the UI core
   rules and the app rules. */
static wui_tk_css_sheet layered_sheet(const wui_tk_look *a)
{
    wui_tk_css_sheet sheet = {0};
    wui_tk_css_init_default(&sheet);
    assert(wui_tk_css_sheet_append(&sheet, wui_tk_look_sheet(a)) == WUI_TK_OK);
    return sheet;
}

static uint32_t tab_bar_bg(const wui_tk_look *a)
{
    wui_tk_css_sheet sheet = layered_sheet(a);
    wui_tk_css_style style = {0};
    wui_tk_css_style_resolve(&sheet, WUI_TK_LIT("tab-bar"), (wui_tk_str){0},
                             (wui_tk_str){0}, WUI_TK_CSS_PSEUDO_NONE, &style);
    wui_tk_css_sheet_destroy(&sheet);
    assert((style.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u);
    return wui_tk_color_to_argb32(style.bg_color);
}

static void test_theme_discover_and_labels(void)
{
    wui_tk_look a = open_look(NULL);
    size_t count = wui_tk_look_theme_count(&a);
    assert(count >= 12);

    wui_tk_look_theme t = {0};
    assert(theme_named(&a, "breeze-twilight", &t));
    assert(wui_tk_str_eq(t.label, WUI_TK_LIT("Breeze Twilight")));
    assert(t.polarity == WUI_TK_POLARITY_DARK);
    assert(wui_tk_str_find(t.css_path, WUI_TK_LIT("breeze-twilight.css"), NULL));
    assert(theme_named(&a, "macos26-dark", &t));
    assert(wui_tk_str_eq(t.label, WUI_TK_LIT("macOS 26 Dark")));
    assert(theme_named(&a, "pop-os-light", &t));
    assert(wui_tk_str_eq(t.label, WUI_TK_LIT("Pop!_OS Light")));
    assert(t.polarity == WUI_TK_POLARITY_LIGHT);

    assert(theme_named(&a, "my-custom-theme", &t));
    assert(wui_tk_str_eq(t.label, WUI_TK_LIT("My Custom Theme")));
    assert(t.polarity == WUI_TK_POLARITY_UNKNOWN);

    assert(theme_named(&a, "breeze-dark", &t));
    assert(wui_tk_str_starts_with(t.css_path, wui_tk_cstr(user_themes)));
    assert(t.polarity == WUI_TK_POLARITY_DARK);

    for (size_t i = 1; i < count; i++) {
        wui_tk_look_theme prev = {0}, cur = {0};
        assert(wui_tk_look_theme_at(&a, i - 1, &prev));
        assert(wui_tk_look_theme_at(&a, i, &cur));
        assert(strcasecmp(prev.label.data, cur.label.data) <= 0);
    }
    wui_tk_look_destroy(&a);
}

static wui_tk_look open_theme_file(const char *name)
{
    char *css_path = NULL;
    assert(asprintf(&css_path, "%s/%s.css", WSAP_DEV_THEMES_DIR, name) > 0);
    wui_tk_look themed = open_look(css_path);
    free(css_path);
    return themed;
}

static wui_tk_css_style resolve_class(const wui_tk_css_sheet *sheet,
                                      const char *class_name,
                                      unsigned pseudo_flags)
{
    wui_tk_css_style style = {0};
    wui_tk_css_style_resolve(sheet, wui_tk_cstr(class_name), (wui_tk_str){0},
                             (wui_tk_str){0}, pseudo_flags, &style);
    return style;
}

static void test_theme_apply(void)
{
    wui_tk_look a = open_look(NULL);

    int idx = theme_index(&a, "breeze-twilight");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    wui_tk_look_commit(&a);
    assert(wui_tk_str_eq(wui_tk_look_committed_name(&a),
                         WUI_TK_LIT("breeze-twilight")));
    assert(!strcmp(wui_tk_look_theme_value(&a, "ansi", "background"), "#232627"));
    assert(!strcmp(wui_tk_look_theme_value(&a, "ansi", "foreground"), "#FCFCFC"));
    assert(tab_bar_bg(&a) == 0xFFEFF0F1u);
    wui_tk_look_destroy(&a);

    static const char *const css_themes[] = {
        "adwaita-dark", "adwaita-light", "breeze-dark", "breeze-light",
        "breeze-twilight", "gtk3-dark", "gtk3-light", "macos26-dark",
        "macos26-light", "pop-os-dark", "pop-os-light",
    };
    for (size_t i = 0; i < sizeof(css_themes) / sizeof(css_themes[0]); i++) {
        wui_tk_look themed = open_theme_file(css_themes[i]);
        const wui_tk_css_sheet *theme = wui_tk_look_sheet(&themed);
        /* The theme sheet holds no app rule. */
        assert((resolve_class(theme, "command-palette", WUI_TK_CSS_PSEUDO_NONE)
                    .has_flags & WUI_TK_CSS_HAS_BG_COLOR) == 0u);

        wui_tk_css_sheet sheet = layered_sheet(&themed);

        wui_tk_css_style bar = resolve_class(&sheet, "tab-bar",
                                             WUI_TK_CSS_PSEUDO_NONE);
        assert((bar.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
               (bar.has_flags & WUI_TK_CSS_HAS_BORDER_COLOR) != 0u);

        wui_tk_css_style menu = resolve_class(&sheet, "context-menu",
                                              WUI_TK_CSS_PSEUDO_NONE);
        assert((menu.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
               (menu.has_flags & WUI_TK_CSS_HAS_BORDER_COLOR) != 0u &&
               (menu.has_flags & WUI_TK_CSS_HAS_SHADOW) != 0u);

        wui_tk_css_style thumb = resolve_class(&sheet, "scrollbar-thumb",
                                               WUI_TK_CSS_PSEUDO_NONE);
        assert((thumb.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
               thumb.border_radius.val > 0.0f);
        assert((resolve_class(&sheet, "scrollbar-thumb", WUI_TK_CSS_PSEUDO_HOVER)
                    .has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u);
        assert((resolve_class(&sheet, "scrollbar-thumb", WUI_TK_CSS_PSEUDO_ACTIVE)
                    .has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u);

        wui_tk_css_style input = resolve_class(&sheet, "text-input",
                                               WUI_TK_CSS_PSEUDO_NONE);
        assert((input.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
               (input.has_flags & WUI_TK_CSS_HAS_BORDER_COLOR) != 0u);
        assert((resolve_class(&sheet, "text-input-text", WUI_TK_CSS_PSEUDO_NONE)
                    .has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u);
        assert((resolve_class(&sheet, "text-input-selection", WUI_TK_CSS_PSEUDO_NONE)
                    .has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u);
        assert((resolve_class(&sheet, "text-input-caret", WUI_TK_CSS_PSEUDO_NONE)
                    .has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u);

        assert((resolve_class(&sheet, "label-link", WUI_TK_CSS_PSEUDO_NONE)
                    .has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u);

        wui_tk_css_sheet_destroy(&sheet);
        wui_tk_look_destroy(&themed);
    }
}

static void test_theme_config_names_theme(void)
{
    wui_tk_look a = open_look("Breeze Twilight");
    assert(wui_tk_str_eq(wui_tk_look_committed_name(&a),
                         WUI_TK_LIT("breeze-twilight")));
    assert(!strcmp(wui_tk_look_theme_value(&a, "ansi", "background"), "#232627"));
    wui_tk_look_destroy(&a);
}

static void test_theme_preview_cancel_and_rescan(void)
{
    wui_tk_look a = open_look(NULL);
    size_t n = wui_tk_look_theme_count(&a);
    assert(n > 1);
    const wui_tk_css_sheet *base = wui_tk_look_sheet(&a);
    assert(wui_tk_look_previewed(&a) == -1);

    assert(wui_tk_look_preview(&a, 0));
    assert(wui_tk_look_previewed(&a) == 0);
    assert(wui_tk_look_sheet(&a) != base);
    assert(wui_tk_look_preview(&a, 1));
    assert(wui_tk_look_preview(&a, 0));
    wui_tk_look_cancel(&a);
    assert(wui_tk_look_previewed(&a) == -1);
    assert(wui_tk_look_sheet(&a) == base);

    int idx = theme_index(&a, "breeze-twilight");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    wui_tk_look_commit(&a);
    assert(wui_tk_look_previewed(&a) == -1);
    assert(wui_tk_look_rescan(&a) == n);
    assert(wui_tk_str_eq(wui_tk_look_committed_name(&a),
                         WUI_TK_LIT("breeze-twilight")));
    assert(!strcmp(wui_tk_look_theme_value(&a, "ansi", "background"), "#232627"));
    wui_tk_look_destroy(&a);
}

static void test_theme_rescan_reloads_edited_files(void)
{
    wui_tk_look a = open_look(NULL);

    int idx = theme_index(&a, "my-custom-theme");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    const wui_tk_css_sheet *first = wui_tk_look_sheet(&a);
    assert(tab_bar_bg(&a) == 0xFF102030u);
    wui_tk_look_rescan(&a);
    idx = theme_index(&a, "my-custom-theme");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    assert(wui_tk_look_sheet(&a) == first);

    write_file(user_themes, "my-custom-theme.css",
               ".tab-bar { background: #405060; }\n/* longer now */\n");
    wui_tk_look_rescan(&a);
    idx = theme_index(&a, "my-custom-theme");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    assert(tab_bar_bg(&a) == 0xFF405060u);

    write_file(user_themes, "my-custom-theme.css",
               ".tab-bar { background: #708090; }\n/* longer now */\n");
    wui_tk_look_rescan(&a);
    idx = theme_index(&a, "my-custom-theme");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    assert(tab_bar_bg(&a) == 0xFF708090u);
    wui_tk_look_destroy(&a);
}

static void test_theme_data_blocks(void)
{
    wui_tk_look a = open_look("my-custom-theme");
    assert(!wui_tk_look_theme_value(&a, "ansi", "background"));

    int idx = theme_index(&a, "breeze-twilight");
    assert(idx >= 0 && wui_tk_look_preview(&a, (size_t)idx));
    assert(!strcmp(wui_tk_look_theme_value(&a, "ansi", "color4"), "#1D99F3"));
    assert(!wui_tk_look_theme_value(&a, "syntax", "keyword"));
    wui_tk_look_cancel(&a);
    assert(!wui_tk_look_theme_value(&a, "ansi", "background"));
    wui_tk_look_destroy(&a);

    /* A data block that the theme module does not know stays available to an
       application that knows it. */
    write_file(user_themes, "my-custom-theme.theme",
               "label = My Custom Theme\npolarity = light\n"
               "[syntax]\nkeyword = #112233\n");
    wui_tk_look blocks = open_look("my-custom-theme");
    wui_tk_look_theme t = {0};
    assert(theme_named(&blocks, "my-custom-theme", &t));
    assert(wui_tk_str_eq(t.label, WUI_TK_LIT("My Custom Theme")));
    assert(t.polarity == WUI_TK_POLARITY_LIGHT);
    assert(!strcmp(wui_tk_look_theme_value(&blocks, "syntax", "keyword"), "#112233"));
    wui_tk_look_destroy(&blocks);
}

static void setup_user_themes(char *root, size_t n)
{
    assert(getcwd(root, n));
    snprintf(root + strlen(root), n - strlen(root), "/theme-test-%d", (int)getpid());
    assert(mkdir(root, 0700) == 0);
    setenv("XDG_CONFIG_HOME", root, 1);
    assert(wui_tk_app_identity_init(&identity, "look-test"));
    snprintf(user_themes, sizeof(user_themes), "%s/look-test", root);
    assert(mkdir(user_themes, 0700) == 0);
    strcat(user_themes, "/themes");
    assert(mkdir(user_themes, 0700) == 0);
    write_file(user_themes, "my-custom-theme.css", ".tab-bar { background: #102030; }\n");
    write_file(user_themes, "breeze-dark.css", ".tab-bar { background: #010101; }\n");
}

static void test_theme_apply_by_name(void)
{
    wui_tk_look look = open_look(NULL);
    int custom = theme_index(&look, "my-custom-theme");
    assert(custom >= 0 && wui_tk_look_preview(&look, (size_t)custom));
    wui_tk_look_cancel(&look);
    assert(wui_tk_look_apply_name(&look, (wui_tk_str){0}) == WUI_TK_OK);
    assert(wui_tk_look_preview(&look, (size_t)custom));
    wui_tk_look_cancel(&look);
    assert(wui_tk_look_apply_name(&look, WUI_TK_LIT("breeze-dark")) == WUI_TK_OK);
    assert(wui_tk_str_eq(wui_tk_look_committed_name(&look),
                         WUI_TK_LIT("breeze-dark")));
    assert(wui_tk_look_apply_name(&look, WUI_TK_LIT("missing-theme")) != WUI_TK_OK);
    assert(wui_tk_str_eq(wui_tk_look_committed_name(&look),
                         WUI_TK_LIT("breeze-dark")));
    wui_tk_look_destroy(&look);
}

static void test_theme_root_overrides_and_defaults(void)
{
    wui_tk_look twilight = open_theme_file("breeze-twilight");
    wui_tk_css_sheet tw = layered_sheet(&twilight);
    wui_tk_css_style bar = resolve_class(&tw, "tab-bar", WUI_TK_CSS_PSEUDO_NONE);
    assert((bar.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
           wui_tk_color_to_argb32(bar.bg_color) == 0xFFEFF0F1u);
    wui_tk_css_style menu = resolve_class(&tw, "context-menu",
                                          WUI_TK_CSS_PSEUDO_NONE);
    assert((menu.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
           wui_tk_color_to_argb32(menu.bg_color) == 0xFF141618u);
    assert((menu.has_flags & WUI_TK_CSS_HAS_SHADOW) != 0u &&
           wui_tk_color_to_argb32(menu.shadow_color) == 0x33000000u);
    wui_tk_css_style item = resolve_class(&tw, "menu-item", WUI_TK_CSS_PSEUDO_NONE);
    assert((item.has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u &&
           wui_tk_color_to_argb32(item.text_color) == 0xFFFCFCFCu);
    wui_tk_css_sheet_destroy(&tw);
    wui_tk_look_destroy(&twilight);

    wui_tk_look mac = open_theme_file("macos26-dark");
    wui_tk_css_sheet mac_sheet = layered_sheet(&mac);
    wui_tk_css_style mac_dis =
        resolve_class(&mac_sheet, "menu-item", WUI_TK_CSS_PSEUDO_DISABLED);
    assert((mac_dis.has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u &&
           wui_tk_color_to_argb32(mac_dis.text_color) == 0xFF6E6E6Eu);
    wui_tk_css_style mac_short =
        resolve_class(&mac_sheet, "menu-shortcut", WUI_TK_CSS_PSEUDO_NONE);
    assert((mac_short.has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u &&
           wui_tk_color_to_argb32(mac_short.text_color) == 0xFF8C8C8Cu);
    wui_tk_css_sheet_destroy(&mac_sheet);
    wui_tk_look_destroy(&mac);

    wui_tk_look pop = open_theme_file("pop-os-light");
    wui_tk_css_sheet pop_sheet = layered_sheet(&pop);
    wui_tk_css_style pop_thumb =
        resolve_class(&pop_sheet, "scrollbar-thumb", WUI_TK_CSS_PSEUDO_NONE);
    assert((pop_thumb.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
           wui_tk_color_to_argb32(pop_thumb.bg_color) == 0xFFB8B2ACu);
    wui_tk_css_style pop_short =
        resolve_class(&pop_sheet, "menu-shortcut", WUI_TK_CSS_PSEUDO_NONE);
    assert((pop_short.has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u &&
           wui_tk_color_to_argb32(pop_short.text_color) == 0xFF4D4D4Du);
    wui_tk_css_sheet_destroy(&pop_sheet);
    wui_tk_look_destroy(&pop);

    /* The theme store holds no core rule. A caller layers the theme sheet
       over the core rules. */
    wui_tk_look plain = open_look(NULL);
    const wui_tk_css_sheet *theme = wui_tk_look_sheet(&plain);
    assert((resolve_class(theme, "context-menu", WUI_TK_CSS_PSEUDO_NONE)
                .has_flags & WUI_TK_CSS_HAS_BG_COLOR) == 0u);
    wui_tk_css_sheet def = layered_sheet(&plain);
    wui_tk_css_style def_menu = resolve_class(&def, "context-menu",
                                              WUI_TK_CSS_PSEUDO_NONE);
    assert((def_menu.has_flags & WUI_TK_CSS_HAS_BG_COLOR) != 0u &&
           wui_tk_color_to_argb32(def_menu.bg_color) == 0xFF1E1E2Eu);
    wui_tk_css_style def_link = resolve_class(&def, "label-link",
                                              WUI_TK_CSS_PSEUDO_NONE);
    assert((def_link.has_flags & WUI_TK_CSS_HAS_TEXT_COLOR) != 0u &&
           wui_tk_color_to_argb32(def_link.text_color) == 0xFF89B4FAu);
    wui_tk_css_sheet_destroy(&def);
    wui_tk_look_destroy(&plain);
}

int main(void)
{
    char root[4096];
    setup_user_themes(root, sizeof(root));

    test_theme_discover_and_labels();
    test_theme_apply();
    test_theme_config_names_theme();
    test_theme_preview_cancel_and_rescan();
    test_theme_rescan_reloads_edited_files();
    test_theme_data_blocks();
    test_theme_apply_by_name();
    test_theme_root_overrides_and_defaults();

    char cmd[4200];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    assert(system(cmd) == 0);
    puts("PASS: theme tests");
    return 0;
}
