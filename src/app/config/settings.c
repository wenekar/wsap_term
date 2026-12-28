#define _GNU_SOURCE
#include "app/config/settings.h"

#include "app/config/config.h"
#include "app/config/settings/choices.h"
#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>
#include <wui_tk/platform.h>
#include <wui_tk/str.h>
#include <wui_tk/ui.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The 1024-byte limit of a saved configuration line; a value fits in a buffer
 * of this size. */
#define SETTINGS_VALUE_CAP 1024

enum category { ALL, APPEARANCE, TEXT, CURSOR, TERMINAL, WINDOW, CATEGORY_COUNT };
enum action_id { SAVE = 1, CANCEL, RESET, OPEN_CONFIG, CATEGORY_BASE = 100 };

static const char *const categories[] = {
    "All settings", "Appearance", "Text", "Cursor", "Terminal", "Window",
};
static const char *const category_ids[] = {
    "category-all", "category-appearance", "category-text", "category-cursor",
    "category-terminal", "category-window",
};

struct field_info {
    const char *key, *label, *help;
    enum category category;
    enum settings_choice_source source;
};

static const struct field_info INFO[] = {
    { "theme", "Theme", "Choose a theme or enter a CSS path.", APPEARANCE,
      SETTINGS_CHOICE_THEME },
    { "font", "Font family", "Installed fonts or a custom pattern.", TEXT,
      SETTINGS_CHOICE_FONT },
    { "font-size", "Font size", "Points. Updates all open terminals.", TEXT, SETTINGS_CHOICE_SPEC },
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
    { "hinting", "Pixel positioning",
      "Auto uses native pixel alignment. None keeps fractional positions.", TEXT,
      SETTINGS_CHOICE_HINTING },
#else
    { "hinting", "Font hinting", "Outline hinting.", TEXT, SETTINGS_CHOICE_HINTING },
#endif
    { "antialias", "Antialiasing", "Smooth glyph edges.", TEXT, SETTINGS_CHOICE_SPEC },
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
    { "font-smoothing", "Font smoothing",
      "Use native font smoothing when antialiasing is on.", TEXT, SETTINGS_CHOICE_SPEC },
#endif
    { "foreground", "Foreground", "Text color. Use the Default theme.", APPEARANCE,
      SETTINGS_CHOICE_SPEC },
    { "background", "Background", "Background color. Use the Default theme.", APPEARANCE,
      SETTINGS_CHOICE_SPEC },
    { "high-contrast", "High contrast", "Use the high-contrast palette and controls.",
      APPEARANCE, SETTINGS_CHOICE_SPEC },
    { "visual-bell", "Visual bell", "Flash the screen when the terminal bell rings.",
      TERMINAL, SETTINGS_CHOICE_SPEC },
    { "cursor-style", "Cursor shape", "Updates the default cursor in open tabs.", CURSOR,
      SETTINGS_CHOICE_SPEC },
    { "cursor-blink", "Cursor blink", "Blink the default cursor in open tabs.", CURSOR,
      SETTINGS_CHOICE_SPEC },
    { "scrollback", "History lines", "Lines kept by new tabs. 0 disables history.", TERMINAL,
      SETTINGS_CHOICE_SPEC },
    { "command", "Shell command", "Program for new tabs. Empty uses $SHELL.", TERMINAL,
      SETTINGS_CHOICE_SPEC },
    { "locale", "Locale",
      "Locale for new tabs (e.g. en_US.UTF-8). Empty uses system default.",
      TERMINAL, SETTINGS_CHOICE_LOCALE },
    { "vsync", "Vertical sync", "Frame pacing for new windows.", WINDOW, SETTINGS_CHOICE_SPEC },
    { "fullscreen", "Start fullscreen", "Applies to new terminal windows.", WINDOW,
      SETTINGS_CHOICE_SPEC },
    { "width", "Window width", "Pixels for new windows. 0 uses cell size.", WINDOW,
      SETTINGS_CHOICE_SPEC },
    { "height", "Window height", "Pixels for new windows. 0 uses cell size.", WINDOW,
      SETTINGS_CHOICE_SPEC },
    { "menu-hover-delay", "Submenu delay", "Milliseconds before a submenu opens.", WINDOW,
      SETTINGS_CHOICE_SPEC },
    { "renderer", "Renderer backend", "Renderer backend (auto, vulkan, cpu).", WINDOW,
      SETTINGS_CHOICE_SPEC },
    { "lightweight", "Lightweight mode", "Use CPU/SHM renderer and compact caches.", WINDOW,
      SETTINGS_CHOICE_SPEC },
};

struct settings_row {
    wui_tk_opts_option option;
    wui_tk_box *row;
    wui_tk_label *error;
    wui_tk_input *input;
    wui_tk_dropdown *dropdown;
    enum category category;
    enum settings_choice_source choice_source;
    char label[64], help_text[128], row_id[80];
    char title_key[96], help_key[96], error_key[96];
    char input_key[96], dropdown_key[96];
    char baseline[SETTINGS_VALUE_CAP];
    wui_tk_node_desc node, row_children[2], description_children[3];
    wui_tk_node_desc editor_children[2];
    struct settings_choices choices;
    bool combo, choice, valid, dirty;
};

struct settings_form {
    struct settings_host host;
    wui_tk_yasl_window *window;
    struct wui_tk_view *view;
    wui_tk_input *search;
    wui_tk_scrollview *scroll;
    wui_tk_label *status, *empty, *section[CATEGORY_COUNT];
    wui_tk_button *nav[CATEGORY_COUNT], *save;
    struct settings_row *rows;
    wui_tk_node_desc *field_nodes;
    size_t field_node_count, count;
    enum category category;
};

static const char *const section_keys[] = {
    NULL, "section-appearance", "section-text", "section-cursor",
    "section-terminal", "section-window",
};

static void identity(wui_tk_widget *widget, const char *classes, const char *id)
{
    wui_tk_widget_set_style_identity(widget, classes, id, NULL);
}

static bool build_choices(struct settings_row *row, wui_tk_font_session *fonts,
                          wui_tk_look *look, const char *antialias);

static const char *row_value(const struct settings_row *row)
{
    return row->choice ? wui_tk_dropdown_value(row->dropdown)
                       : wui_tk_input_text(row->input);
}

static bool theme_valid(struct settings_form *form, const char *value)
{
    if (!value[0]) return true;
    wui_tk_look *look = form->host.look;
    wui_tk_str v = wui_tk_cstr(value);
    size_t count = wui_tk_look_theme_count(look);
    for (size_t i = 0; i < count; i++) {
        wui_tk_look_theme theme = {0};
        if (wui_tk_look_theme_at(look, i, &theme) &&
            (wui_tk_str_eq(theme.name, v) ||
             wui_tk_str_eq_ignore_case(theme.label, v)))
            return true;
    }
    size_t len = strlen(value);
    return (strchr(value, '/') || (len > 4 && !strcasecmp(value + len - 4, ".css"))) &&
        access(value, R_OK) == 0;
}

static void validate(struct settings_form *form, struct settings_row *row)
{
    const char *value = row_value(row);
    row->dirty = strcmp(value, row->baseline) != 0;
    if (!row->dirty) {
        row->valid = true;
    } else {
        row->valid = wui_tk_options_validate(&app_config_spec, row->option.key, value);
        if (!strcmp(row->option.key, "theme"))
            row->valid = row->valid && theme_valid(form, value);
        size_t len = strlen(value);
        if (strpbrk(value, "\r\n") ||
            len + strlen(row->option.key) + 4 >= SETTINGS_VALUE_CAP ||
            (len && (value[0] == ' ' || value[len - 1] == ' ')))
            row->valid = false;
    }
    char error[128] = "Enter a valid value. Empty resets the default.";
    if (row->option.kind == WUI_TK_OPT_KIND_NUMBER)
        snprintf(error, sizeof(error), "Use %d to %d. Empty resets the default.",
                  row->option.min, row->option.max);
    else if (row->option.kind == WUI_TK_OPT_KIND_COLOR)
        snprintf(error, sizeof(error), "Use #rrggbb, #rgb, or rgb:rr/gg/bb.");
    else if (!strcmp(row->option.key, "theme"))
        snprintf(error, sizeof(error), "Choose a listed theme or a readable CSS file.");
    wui_tk_label_set_text(row->error, error);
    wui_tk_widget_set_hidden(wui_tk_label_widget(row->error), row->valid);
    wui_tk_widget *editor = row->choice
        ? wui_tk_dropdown_widget(row->dropdown) : wui_tk_input_widget(row->input);
    if (editor) {
        wui_tk_widget_set_accessible_invalid(editor, !row->valid);
        wui_tk_widget_set_accessible_description(
            editor, row->valid ? row->help_text : error);
    }
}

static void update_status(struct settings_form *form)
{
    size_t changed = 0, invalid = 0;
    for (size_t i = 0; i < form->count; i++) {
        changed += form->rows[i].dirty;
        invalid += !form->rows[i].valid;
    }
    char status[128];
    if (invalid)
        snprintf(status, sizeof(status), "Fix %zu invalid value%s.", invalid, invalid == 1 ? "" : "s");
    else if (changed)
        snprintf(status, sizeof(status), "%zu unsaved change%s.", changed, changed == 1 ? "" : "s");
    else
        snprintf(status, sizeof(status), "No unsaved changes.");
    wui_tk_label_set_text(form->status, status);
    wui_tk_widget_set_disabled(wui_tk_button_widget(form->save), !changed || invalid);
}

static void filter_rows(struct settings_form *form)
{
    const char *query = wui_tk_input_text(form->search);
    size_t visible = 0;
    bool sections[CATEGORY_COUNT] = {0};
    for (size_t i = 0; i < form->count; i++) {
        struct settings_row *row = &form->rows[i];
        bool match = (form->category == ALL || form->category == row->category) &&
            (strcasestr(row->label, query) || strcasestr(row->option.key, query) ||
             strcasestr(row->help_text, query) || strcasestr(categories[row->category], query) ||
             strcasestr(row_value(row), query));
        wui_tk_widget_set_hidden(wui_tk_box_widget(row->row), !match);
        sections[row->category] |= match;
        visible += match;
    }
    for (int i = 1; i < CATEGORY_COUNT; i++)
        wui_tk_widget_set_hidden(wui_tk_label_widget(form->section[i]), !sections[i]);
    wui_tk_widget_set_hidden(wui_tk_label_widget(form->empty), visible != 0);
    for (int i = 0; i < CATEGORY_COUNT; i++)
        identity(wui_tk_button_widget(form->nav[i]), form->category == (enum category)i
                    ? "settings-button settings-nav active" : "settings-button settings-nav",
                    category_ids[i]);
}

static bool set_choice_value(struct settings_row *row, const char *value)
{
    wui_tk_status status = wui_tk_dropdown_set_value(row->dropdown, value);
    if (status == WUI_TK_ERR_NOT_FOUND && row->combo)
        status = wui_tk_dropdown_set_value(row->dropdown, NULL);
    return status == WUI_TK_OK;
}

static bool set_row_value(struct settings_row *row, const char *value)
{
    if (!row->choice && wui_tk_input_set_text(row->input, value) != WUI_TK_OK)
        return false;
    if ((row->choice || row->combo) &&
        !set_choice_value(row, value))
        return false;
    return true;
}

static struct settings_row *find_row(struct settings_form *form, const char *key)
{
    for (size_t i = 0; i < form->count; i++)
        if (!strcmp(form->rows[i].option.key, key))
            return &form->rows[i];
    return NULL;
}

static bool sync_hinting_choices(struct settings_form *form)
{
    struct settings_row *hinting = find_row(form, "hinting");
    struct settings_row *antialias = find_row(form, "antialias");
    if (!hinting || !antialias || !hinting->choice)
        return true;
    char value[SETTINGS_VALUE_CAP];
    snprintf(value, sizeof(value), "%s", row_value(hinting));
    wui_tk_font_session *fonts = form->window
        ? wui_tk_yasl_host_fonts(wui_tk_yasl_window_host(form->window))
        : NULL;
    if (!build_choices(hinting, fonts, form->host.look, row_value(antialias)))
        return false;
    bool ok = set_row_value(hinting, value);
    if (row_value(hinting)[0] == '\0')
        ok = set_row_value(hinting, "auto") && ok;
    validate(form, hinting);
    return ok;
}

static bool load_row(struct settings_form *form, struct settings_row *row,
                     const char *value, bool baseline, bool show)
{
    bool ok = !show || set_row_value(row, value);
    /* `value` fits the baseline buffer: both callers format into
     * SETTINGS_VALUE_CAP bytes. */
    if (baseline)
        snprintf(row->baseline, sizeof(row->baseline), "%s", value);
    validate(form, row);
    return ok;
}

static bool format_row(const struct settings_row *row, const struct app_config *config,
                       char *value, size_t size)
{
    return wui_tk_options_format(&app_config_spec, config, row->option.key, value, size);
}

static bool finish_load(struct settings_form *form)
{
    bool ok = sync_hinting_choices(form);
    update_status(form);
    filter_rows(form);
    return ok;
}

static bool load_values(struct settings_form *form, const struct app_config *config,
                         bool baseline)
{
    bool ok = true;
    for (size_t i = 0; i < form->count; i++) {
        struct settings_row *row = &form->rows[i];
        char value[SETTINGS_VALUE_CAP];
        if (!format_row(row, config, value, sizeof(value)))
            ok = false;
        else if (!load_row(form, row, value, baseline, true))
            ok = false;
    }
    return finish_load(form) && ok;
}

static bool config_moved(const struct settings_form *form, const struct app_config *config)
{
    for (size_t i = 0; i < form->count; i++) {
        const struct settings_row *row = &form->rows[i];
        char value[SETTINGS_VALUE_CAP];
        if (format_row(row, config, value, sizeof(value)) && strcmp(value, row->baseline))
            return true;
    }
    return false;
}

static void settings_restyle(wui_tk_yasl_window *w)
{
    struct settings_form *form = wui_tk_yasl_ui_content(w);
    const struct app_config *config = form->host.config;
    if (!config_moved(form, config))
        return;
    bool ok = true;
    for (size_t i = 0; i < form->count; i++) {
        struct settings_row *row = &form->rows[i];
        char value[SETTINGS_VALUE_CAP];
        if (!format_row(row, config, value, sizeof(value)) || !strcmp(value, row->baseline))
            continue;
        bool edited = strcmp(row_value(row), row->baseline) != 0;
        if (!load_row(form, row, value, true, !edited))
            ok = false;
    }
    finish_load(form);
    if (!ok)
        wui_tk_label_set_text(form->status, "Cannot refresh settings.");
}

static void save_form(struct settings_form *form)
{
    const struct settings_host *host = &form->host;
    struct app_config draft = {0};
    const char **keys = calloc(form->count, sizeof(*keys));
    size_t count = 0;
    if (!keys || !wui_tk_options_copy(&app_config_spec, &draft, host->config)) {
        free(keys);
        wui_tk_label_set_text(form->status, "Cannot save. Memory is full.");
        return;
    }
    bool valid = true;
    for (size_t i = 0; i < form->count; i++) {
        struct settings_row *row = &form->rows[i];
        validate(form, row);
        if (!row->valid) valid = false;
        if (row->dirty) {
            keys[count++] = row->option.key;
            valid &= wui_tk_options_set(&app_config_spec, &draft, row->option.key, row_value(row));
        }
    }
    bool has_file = host->config_path != NULL;
    if (!valid) {
        update_status(form);
    } else if (has_file && !host->save(host->ud, &draft, keys, count)) {
        char error[256];
        snprintf(error, sizeof(error), "Save failed: %s", strerror(errno));
        wui_tk_label_set_text(form->status, error);
    } else {
        bool applied = host->apply(host->ud, &draft);
        bool loaded = load_values(form, &draft, true);
        wui_tk_label_set_text(form->status, !applied ? "Save failed." :
                              !loaded ? "Cannot refresh settings." :
                              has_file ? "Saved." : "Applied. No config file.");
    }
    wui_tk_options_destroy(&app_config_spec, &draft);
    free(keys);
}

static void open_config(struct settings_form *form)
{
    char absolute[PATH_MAX], url[PATH_MAX * 3 + 8];
    if (!form->host.config_path || !realpath(form->host.config_path, absolute)) {
        wui_tk_label_set_text(form->status, "The config file does not exist. Save a change first.");
        return;
    }
    char *out = url;
    memcpy(out, "file://", 7);
    out += 7;
    for (const unsigned char *p = (unsigned char *)absolute; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || strchr("/-._~", *p))
            *out++ = (char)*p;
        else {
            snprintf(out, 4, "%%%02X", *p);
            out += 3;
        }
    }
    *out = 0;
    wui_tk_platform_open_url(url);
}

static bool form_action(wui_tk_widget *source, const wui_tk_action *action,
                         void *userdata)
{
    struct settings_form *form = userdata;
    if (action->kind == WUI_TK_ACTION_CHANGE) {
        if (source == wui_tk_input_widget(form->search)) {
            form->category = ALL;
            filter_rows(form);
            wui_tk_scrollview_scroll_to(form->scroll, 0);
            return true;
        }
        for (size_t i = 0; i < form->count; i++) {
            struct settings_row *row = &form->rows[i];
            if ((row->choice || row->combo) && source == wui_tk_dropdown_widget(row->dropdown)) {
                if (row->combo && wui_tk_input_set_text(
                        row->input, wui_tk_dropdown_value(row->dropdown)) != WUI_TK_OK) {
                    wui_tk_dropdown_set_value(row->dropdown, wui_tk_input_text(row->input));
                    wui_tk_label_set_text(form->status, "Cannot update the value.");
                    return true;
                }
            } else if (!row->choice && source == wui_tk_input_widget(row->input)) {
                if (row->combo &&
                    !set_choice_value(row, row_value(row))) {
                    wui_tk_label_set_text(form->status, "Cannot update the value.");
                    return true;
                }
            } else continue;
            validate(form, row);
            if (!strcmp(row->option.key, "antialias") &&
                !sync_hinting_choices(form))
                wui_tk_label_set_text(form->status, "Cannot rebuild the hinting choices.");
            update_status(form);
            return true;
        }
        return false;
    }
    if (action->kind != WUI_TK_ACTION_ACTIVATE)
        return false;
    switch (action->id) {
    case SAVE: save_form(form); break;
    case CANCEL: wui_tk_yasl_window_close(form->window); break;
    case RESET: {
        struct app_config defaults = {0};
        app_config_defaults(&defaults);
        if (!load_values(form, &defaults, false))
            wui_tk_label_set_text(form->status, "Cannot load defaults.");
        wui_tk_options_destroy(&app_config_spec, &defaults);
        break;
    }
    case OPEN_CONFIG: open_config(form); break;
    default:
        if (action->id < CATEGORY_BASE || action->id >= CATEGORY_BASE + CATEGORY_COUNT)
            return false;
        form->category = action->id - CATEGORY_BASE;
        filter_rows(form);
        wui_tk_scrollview_scroll_to(form->scroll, 0);
        break;
    }
    return true;
}

static bool handle_root_event(struct settings_form *form,
                              const wui_tk_ui_event *event)
{
    if (event->kind != WUI_TK_EVENT_KEY ||
        event->data.key.action == WUI_TK_UI_KEY_RELEASE)
        return false;
    if (event->data.key.key == WUI_TK_UI_KEY_ESCAPE) {
        wui_tk_yasl_window_close(form->window);
        return true;
    }
    if (event->data.key.key == WUI_TK_UI_KEY_CHAR &&
        event->data.key.mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) {
        if (event->data.key.text == 'f') {
            wui_tk_widget_focus(wui_tk_input_widget(form->search));
            wui_tk_input_select_all(form->search);
            return true;
        }
        if (event->data.key.text == 's') {
            if (!wui_tk_widget_is_disabled(wui_tk_button_widget(form->save)))
                save_form(form);
            return true;
        }
    }
    return false;
}

static bool root_event(wui_tk_widget *widget, const wui_tk_ui_event *event,
                       void *userdata)
{
    struct settings_form *form = userdata;
    (void)widget;
    if (event->kind == WUI_TK_EVENT_SHORTCUT &&
        event->data.shortcut.action == WUI_TK_COMMAND_CLOSE_TAB) {
        wui_tk_yasl_window_close(form->window);
        return true;
    }
    return handle_root_event(form, event);
}

static bool build_choices(struct settings_row *row, wui_tk_font_session *fonts,
                          wui_tk_look *look, const char *antialias)
{
    struct settings_choices choices = {0};
    if (!settings_choices_build(&choices, row->choice_source, row->option.key,
                                fonts, look, antialias))
        return false;
    bool ok = wui_tk_dropdown_set_items(row->dropdown, choices.items, choices.count) == WUI_TK_OK;
    settings_choices_destroy(&choices);
    return ok;
}

/* The node helpers fill one descriptor each. Every node takes an empty tag
 * name, except a label, which takes the tag of its caller. A label wraps
 * words, aligns left, and takes a bind only when the caller sets one. A box
 * stretches its children. */
struct label_spec {
    const char *key, *class_name, *id_name, *tag_name, *text, *link;
    wui_tk_label **bind;
    bool selectable;
};

struct button_spec {
    const char *key, *class_name, *id_name, *text;
    wui_tk_button **bind;
    int action_id;
};

struct input_spec {
    const char *key, *class_name, *id_name, *placeholder, *accessible_name;
    wui_tk_input **bind;
};

struct dropdown_spec {
    const char *key, *class_name, *id_name, *accessible_name;
    wui_tk_dropdown **bind;
    const wui_tk_dropdown_item *items;
    size_t count;
};

static wui_tk_node_desc label_node(struct label_spec spec)
{
    return (wui_tk_node_desc){
        .kind = WUI_TK_NODE_LABEL,
        .key = wui_tk_cstr(spec.key),
        .class_name = wui_tk_cstr(spec.class_name),
        .id_name = wui_tk_cstr(spec.id_name),
        .tag_name = wui_tk_cstr(spec.tag_name),
        .bind.label = spec.bind,
        .props.label = {
            .text = wui_tk_cstr(spec.text),
            .link = wui_tk_cstr(spec.link),
            .wrap = WUI_TK_LABEL_WRAP_WORD,
            .align = WUI_TK_LABEL_LEFT,
            .selectable = spec.selectable,
        },
    };
}

static wui_tk_node_desc button_node(struct button_spec spec)
{
    return (wui_tk_node_desc){
        .kind = WUI_TK_NODE_BUTTON,
        .key = wui_tk_cstr(spec.key),
        .class_name = wui_tk_cstr(spec.class_name),
        .id_name = wui_tk_cstr(spec.id_name),
        .tag_name = WUI_TK_LIT(""),
        .bind.button = spec.bind,
        .action_id = spec.action_id,
        .props.button = { .text = wui_tk_cstr(spec.text) },
    };
}

static wui_tk_node_desc input_node(struct input_spec spec)
{
    return (wui_tk_node_desc){
        .kind = WUI_TK_NODE_INPUT,
        .key = wui_tk_cstr(spec.key),
        .class_name = wui_tk_cstr(spec.class_name),
        .id_name = wui_tk_cstr(spec.id_name),
        .tag_name = WUI_TK_LIT(""),
        .bind.input = spec.bind,
        .props.input = {
            .placeholder = wui_tk_cstr(spec.placeholder),
            .accessible_name = wui_tk_cstr(spec.accessible_name),
        },
    };
}

static wui_tk_node_desc dropdown_node(struct dropdown_spec spec)
{
    return (wui_tk_node_desc){
        .kind = WUI_TK_NODE_DROPDOWN,
        .key = wui_tk_cstr(spec.key),
        .class_name = wui_tk_cstr(spec.class_name),
        .id_name = wui_tk_cstr(spec.id_name),
        .tag_name = WUI_TK_LIT(""),
        .bind.dropdown = spec.bind,
        .props.dropdown = {
            .items = spec.items,
            .item_count = spec.count,
            .accessible_name = wui_tk_cstr(spec.accessible_name),
        },
    };
}

static wui_tk_node_desc box_node(wui_tk_node_kind kind, const char *key,
                                 const char *class_name, const char *id_name,
                                 wui_tk_box **bind,
                                 const wui_tk_node_desc *children,
                                 size_t child_count)
{
    return (wui_tk_node_desc){
        .kind = kind,
        .key = wui_tk_cstr(key),
        .class_name = wui_tk_cstr(class_name),
        .id_name = wui_tk_cstr(id_name),
        .tag_name = WUI_TK_LIT(""),
        .bind.box = bind,
        .children = children,
        .child_count = child_count,
    };
}

static bool init_row(struct settings_row *row, size_t index,
                     wui_tk_font_session *fonts, wui_tk_look *look)
{
    if (!wui_tk_options_at(&app_config_spec, index, &row->option)) return false;
    const char *key = row->option.key;
    snprintf(row->label, sizeof(row->label), "%s", key);
    row->category = APPEARANCE;
    row->help_text[0] = '\0';
    for (size_t i = 0; i < sizeof(INFO) / sizeof(INFO[0]); i++)
        if (!strcmp(key, INFO[i].key)) {
            row->category = INFO[i].category;
            row->choice_source = INFO[i].source;
            snprintf(row->label, sizeof(row->label), "%s", INFO[i].label);
            snprintf(row->help_text, sizeof(row->help_text), "%s", INFO[i].help);
            break;
        }
    if (!strncmp(key, "color", 5)) {
        snprintf(row->label, sizeof(row->label), "ANSI color %s", key + 5);
        snprintf(row->help_text, sizeof(row->help_text),
                 "ANSI palette color. Use the Default theme.");
    }
    row->choice = row->option.kind == WUI_TK_OPT_KIND_CHOICE;
    row->combo = row->choice_source == SETTINGS_CHOICE_FONT ||
        row->choice_source == SETTINGS_CHOICE_LOCALE ||
        row->choice_source == SETTINGS_CHOICE_THEME;
    snprintf(row->row_id, sizeof(row->row_id), "row-%s", key);
    snprintf(row->title_key, sizeof(row->title_key), "title-%s", key);
    snprintf(row->help_key, sizeof(row->help_key), "help-%s", key);
    snprintf(row->error_key, sizeof(row->error_key), "error-%s", key);
    snprintf(row->input_key, sizeof(row->input_key), "input-%s", key);
    snprintf(row->dropdown_key, sizeof(row->dropdown_key), "dropdown-%s", key);
    if ((row->choice || row->combo) &&
        !settings_choices_build(&row->choices, row->choice_source, key, fonts, look, ""))
        return false;

    row->description_children[0] = label_node((struct label_spec){
        .key = row->title_key, .text = row->label });
    row->description_children[1] = label_node((struct label_spec){
        .key = row->help_key, .class_name = "settings-help", .tag_name = "",
        .text = row->help_text, .selectable = true });
    row->description_children[2] = label_node((struct label_spec){
        .key = row->error_key, .class_name = "settings-error", .tag_name = "",
        .bind = &row->error, .text = "" });
    row->row_children[0] = box_node(WUI_TK_NODE_COLUMN, NULL, "settings-description",
        NULL, NULL, row->description_children, 3);
    size_t editor_count = 0;
    if (!row->choice)
        row->editor_children[editor_count++] = input_node((struct input_spec){
            .key = row->input_key, .class_name = "text-input", .id_name = key,
            .bind = &row->input, .placeholder = "Default",
            .accessible_name = row->label });
    if (row->choice || row->combo)
        row->editor_children[editor_count++] = dropdown_node((struct dropdown_spec){
            .key = row->dropdown_key, .class_name = "dropdown",
            .id_name = row->choice ? key : NULL, .bind = &row->dropdown,
            .items = row->choices.items, .count = row->choices.count,
            .accessible_name = row->label });
    row->row_children[1] = box_node(WUI_TK_NODE_COLUMN, NULL, "settings-editor",
        NULL, NULL, row->editor_children, editor_count);
    row->node = box_node(WUI_TK_NODE_ROW, row->row_id, "settings-row", row->row_id,
        &row->row, row->row_children, 2);
    return true;
}

static void form_destroy(struct settings_form *form)
{
    wui_tk_view_destroy(form->view);
    for (size_t i = 0; i < form->count; i++)
        settings_choices_destroy(&form->rows[i].choices);
    free(form->field_nodes);
    free(form->rows);
    free(form);
}

static bool add_field_descriptions(struct settings_form *form)
{
    size_t count = CATEGORY_COUNT - 1 + form->count + 1;
    form->field_nodes = calloc(count, sizeof(*form->field_nodes));
    if (!form->field_nodes)
        return false;
    size_t at = 0;
    for (int category = 1; category < CATEGORY_COUNT; category++) {
        form->field_nodes[at++] = label_node((struct label_spec){
            .key = section_keys[category], .class_name = "settings-section",
            .tag_name = "", .bind = &form->section[category],
            .text = categories[category] });
        for (int combo = 1; combo >= 0; combo--)
            for (size_t i = 0; i < form->count; i++)
                if (form->rows[i].category == (enum category)category && form->rows[i].combo == combo)
                    form->field_nodes[at++] = form->rows[i].node;
    }
    form->field_nodes[at++] = label_node((struct label_spec){
        .key = "settings-empty", .bind = &form->empty,
        .text = "No matching settings. Try another search." });
    if (at != count)
        return false;
    form->field_node_count = at;
    return true;
}

static bool mount_form(struct settings_form *form)
{
    wui_tk_node_desc header_nodes[] = {
        label_node((struct label_spec){
            .key = "title", .class_name = "settings-title", .tag_name = "",
            .text = "Settings" }),
        button_node((struct button_spec){
            .key = "config-link", .class_name = "settings-button settings-link",
            .id_name = "config-link",
            .text = "Config file", .action_id = OPEN_CONFIG }),
        label_node((struct label_spec){
            .key = "font-link", .class_name = "settings-button settings-link",
            .id_name = "font-link", .tag_name = "",
            .text = "Font help",
            .link = "https://www.freedesktop.org/wiki/Software/fontconfig/" }),
        label_node((struct label_spec){
            .key = "color-link", .class_name = "settings-button settings-link",
            .id_name = "color-link", .tag_name = "",
            .text = "Color help",
            .link = "https://en.wikipedia.org/wiki/ANSI_escape_code#Colors" }),
    };
    wui_tk_node_desc nav_nodes[CATEGORY_COUNT];
    for (int i = 0; i < CATEGORY_COUNT; i++)
        nav_nodes[i] = button_node((struct button_spec){
            .key = category_ids[i], .class_name = "settings-button settings-nav",
            .id_name = category_ids[i], .bind = &form->nav[i],
            .text = categories[i], .action_id = CATEGORY_BASE + i });
    wui_tk_node_desc sidebar = box_node(WUI_TK_NODE_COLUMN, "sidebar",
        "settings-sidebar", NULL, NULL, nav_nodes, CATEGORY_COUNT);
    wui_tk_node_desc scroll_child = box_node(WUI_TK_NODE_COLUMN, "fields",
        "settings-fields", NULL, NULL, form->field_nodes, form->field_node_count);
    wui_tk_node_desc scroll = {
        .kind = WUI_TK_NODE_SCROLLVIEW,
        .key = WUI_TK_LIT("scroll"),
        .class_name = WUI_TK_LIT("settings-scroll"),
        .tag_name = WUI_TK_LIT(""),
        .bind.scrollview = &form->scroll,
        .children = &scroll_child,
        .child_count = 1,
        .props.scrollview = { .scrollbar = true },
    };
    wui_tk_node_desc body_nodes[] = { sidebar, scroll };
    wui_tk_node_desc footer_nodes[] = {
        label_node((struct label_spec){
            .key = "status", .class_name = "settings-status",
            .id_name = "settings-status", .tag_name = "", .bind = &form->status,
            .text = "", .selectable = true }),
        button_node((struct button_spec){
            .key = "reset", .class_name = "settings-button",
            .id_name = "settings-reset",
            .text = "Reset all", .action_id = RESET }),
        button_node((struct button_spec){
            .key = "cancel", .class_name = "settings-button",
            .id_name = "settings-cancel",
            .text = "Cancel", .action_id = CANCEL }),
        button_node((struct button_spec){
            .key = "save", .class_name = "settings-button settings-primary",
            .id_name = "settings-save", .bind = &form->save,
            .text = "Save", .action_id = SAVE }),
    };
    wui_tk_node_desc layout_nodes[] = {
        box_node(WUI_TK_NODE_ROW, "header", "settings-header", NULL, NULL,
            header_nodes, sizeof(header_nodes) / sizeof(header_nodes[0])),
        input_node((struct input_spec){
            .key = "search", .class_name = "text-input settings-search",
            .id_name = "settings-search", .bind = &form->search,
            .placeholder = "Search settings... (Ctrl+F)",
            .accessible_name = "Search settings" }),
        box_node(WUI_TK_NODE_ROW, "body", "settings-body", NULL, NULL,
            body_nodes, sizeof(body_nodes) / sizeof(body_nodes[0])),
        box_node(WUI_TK_NODE_ROW, "footer", "settings-footer", NULL, NULL,
            footer_nodes, sizeof(footer_nodes) / sizeof(footer_nodes[0])),
    };
    wui_tk_node_desc root_children[] = {
        box_node(WUI_TK_NODE_COLUMN, "layout", "settings-form", NULL, NULL,
            layout_nodes, sizeof(layout_nodes) / sizeof(layout_nodes[0])),
    };
    wui_tk_node_desc root = box_node(WUI_TK_NODE_STACK, "root", "settings-root",
        NULL, NULL, root_children,
        sizeof(root_children) / sizeof(root_children[0]));
    root.on_action = form_action;
    root.action_userdata = form;
    root.on_event = root_event;
    root.event_userdata = form;
    wui_tk_view_diagnostic diagnostic = {0};
    form->view = wui_tk_view_mount(&root, &diagnostic);
    if (!form->view) {
        wui_tk_str key = diagnostic.node ? diagnostic.node->key : WUI_TK_LIT("screen");
        wui_tk_str detail = !wui_tk_str_is_empty(diagnostic.detail)
            ? diagnostic.detail
            : wui_tk_cstr(wui_tk_view_error_message((wui_tk_view_error)diagnostic.error));
        fprintf(stderr, "settings: cannot build %.*s: %.*s\n",
                (int)key.len, key.data ? key.data : "",
                (int)detail.len, detail.data ? detail.data : "");
        return false;
    }

    for (size_t i = 0; i < form->count; i++) {
        struct settings_row *row = &form->rows[i];
        settings_choices_destroy(&row->choices);
        wui_tk_widget_set_hidden(wui_tk_label_widget(row->error), true);
    }
    return true;
}

static struct settings_form *form_create(const struct settings_host *host,
                                         wui_tk_font_session *fonts)
{
    struct settings_form *form = calloc(1, sizeof(*form));
    if (!form) return NULL;
    form->host = *host;
    form->count = wui_tk_options_count(&app_config_spec);
    form->rows = calloc(form->count, sizeof(*form->rows));
    if (!form->rows) { free(form); return NULL; }
    for (size_t i = 0; i < form->count; i++)
        if (!init_row(&form->rows[i], i, fonts, host->look)) {
            form_destroy(form);
            return NULL;
        }
    if (!add_field_descriptions(form) || !mount_form(form) ||
        !load_values(form, form->host.config, true)) {
        form_destroy(form);
        return NULL;
    }
    return form;
}

static void op_destroy(wui_tk_yasl_window *window)
{
    form_destroy(wui_tk_yasl_ui_content(window));
}

static bool settings_capture(wui_tk_widget *widget,
                             const wui_tk_ui_event *event, void *userdata)
{
    (void)widget;
    return handle_root_event(userdata, event);
}

static const int settings_kind;

static wui_tk_yasl_ui_spec settings_spec(struct settings_form *form)
{
    return (wui_tk_yasl_ui_spec){
        .name = "settings",
        .kind = &settings_kind,
        .root = wui_tk_view_root(form->view),
        .ui_font_size = WUI_TK_FONT_DEFAULT_SIZE_PT,
        .restyle = settings_restyle,
        .destroy = op_destroy,
        .content = form,
    };
}

bool settings_mount(wui_tk_yasl_window *w, const struct settings_host *host)
{
    wui_tk_font_session *fonts = wui_tk_yasl_host_fonts(wui_tk_yasl_window_host(w));
    struct settings_form *form = form_create(host, fonts);
    if (!form)
        return false;
    wui_tk_yasl_ui_spec spec_ui = settings_spec(form);
    if (!wui_tk_yasl_ui_mount(w, &spec_ui)) {
        form_destroy(form);
        return false;
    }
    form->window = w;
    wui_tk_widget_set_key_capture(wui_tk_view_root(form->view), settings_capture, form);
    wui_tk_surface_set_default_focus(wui_tk_yasl_ui_surface(w), wui_tk_view_root(form->view));
    return true;
}

wui_tk_yasl_window *settings_find(wui_tk_yasl_host *host)
{
    for (int i = 0; i < host->count; i++)
        if (wui_tk_yasl_ui_kind(host->windows[i]) == &settings_kind)
            return host->windows[i];
    return NULL;
}
