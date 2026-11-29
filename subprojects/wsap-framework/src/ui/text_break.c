#include "ui/text_break.h"
#include "paint/text_run.h"

#include <wui_tk/unicode.h>

struct grapheme_cb_ctx {
    ui_text_grapheme_fn fn;
    void *userdata;
};

static bool grapheme_cb_bridge(size_t start, size_t end, void *userdata)
{
    struct grapheme_cb_ctx *ctx = userdata;
    return ctx->fn(start, end, ctx->userdata);
}

struct word_cb_ctx {
    ui_text_word_fn fn;
    void *userdata;
};

static bool word_cb_bridge(size_t start, size_t end, bool is_word, void *userdata)
{
    struct word_cb_ctx *ctx = userdata;
    return ctx->fn(start, end, is_word, ctx->userdata);
}

void ui_text_each_grapheme(const char *text, size_t len,
                           ui_text_grapheme_fn fn, void *userdata)
{
    if (!text || !len || !fn)
        return;
    struct grapheme_cb_ctx ctx = { .fn = fn, .userdata = userdata };
    wui_tk_utf8_each_grapheme(wui_tk_str_from(text, len), grapheme_cb_bridge, &ctx);
}

void ui_text_each_word(const char *text, size_t len,
                       ui_text_word_fn fn, void *userdata)
{
    if (!text || !len || !fn)
        return;
    struct word_cb_ctx ctx = { .fn = fn, .userdata = userdata };
    wui_tk_utf8_each_word(wui_tk_str_from(text, len), word_cb_bridge, &ctx);
}

size_t ui_text_move(const char *text, size_t len, size_t pos,
                    enum ui_edit_unit unit, bool backward)
{
    if (!text || len == 0)
        return 0;
    if (pos > len)
        pos = len;
    if (unit == UI_EDIT_LINE)
        return backward ? 0 : len;
    wui_tk_str s = wui_tk_str_from(text, len);
    if (unit == UI_EDIT_CHARACTER)
        return backward ? wui_tk_utf8_prev_grapheme(s, pos)
                        : wui_tk_utf8_next_grapheme(s, pos);
    if (backward)
        return wui_tk_utf8_prev_word(s, pos);
    return unit == UI_EDIT_WORD_END ? wui_tk_utf8_next_word_end(s, pos)
                                    : wui_tk_utf8_next_word(s, pos);
}

void ui_text_unit_range(const char *text, size_t len, size_t pos,
                        enum ui_edit_unit unit, size_t *start, size_t *end)
{
    if (!start || !end)
        return;
    if (!text || len == 0) {
        *start = 0;
        *end = 0;
        return;
    }
    wui_tk_str s = wui_tk_str_from(text, len);
    if (unit == UI_EDIT_CHARACTER) {
        wui_tk_utf8_grapheme_range(s, pos, start, end);
        return;
    }
    if (unit == UI_EDIT_WORD || unit == UI_EDIT_WORD_END) {
        wui_tk_utf8_word_range(s, pos, start, end);
        return;
    }
    wui_tk_utf8_line_range(s, pos, start, end);
}

size_t ui_text_break_before(const char *text, size_t len, size_t start,
                            size_t limit)
{
    if (!text || start >= limit)
        return start;
    return wui_tk_utf8_break_before(wui_tk_str_from(text, len), start, limit);
}

size_t ui_text_cluster_next(const char *text, size_t len, size_t pos,
                            int *cells)
{
    if (pos >= len) {
        *cells = 0;
        return len;
    }

    unsigned char b0 = (unsigned char)text[pos];
    if (b0 >= 0x20 && b0 <= 0x7E &&
        (pos + 1 == len || (unsigned char)text[pos + 1] < 0x80)) {
        *cells = 1;
        return pos + 1;
    }

    size_t end = wui_tk_utf8_next_grapheme(wui_tk_str_from(text, len), pos);
    *cells = ui_text_run_cells(text + pos, end - pos);
    return end;
}

size_t ui_text_offset_at_x(const char *text, size_t len, int64_t x,
                           int advance)
{
    if (!text)
        return 0;
    size_t off = 0;
    int64_t left = 0;
    while (off < len) {
        int cells;
        size_t next = ui_text_cluster_next(text, len, off, &cells);
        int64_t width = (int64_t)cells * advance;
        if (x < left + (width + 1) / 2)
            break;
        left += width;
        off = next;
    }
    return off;
}

size_t ui_text_fit(const char *text, size_t len, int cap)
{
    if (!text || cap <= 0)
        return 0;
    size_t off = 0;
    int used = 0;
    while (off < len) {
        int cells;
        size_t next = ui_text_cluster_next(text, len, off, &cells);
        if (used + cells > cap)
            break;
        used += cells;
        off = next;
    }
    return off;
}

size_t ui_text_clamp_offset(const char *text, size_t len, size_t offset)
{
    if (!text || len == 0)
        return 0;
    return wui_tk_utf8_clamp_boundary(wui_tk_str_from(text, len), offset);
}
