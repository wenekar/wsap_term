/* Synchronized output (mode 2026): a frame snapshot never shows an open frame. */
#include "term_api.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char replies[256];
static void reply(void *ud, const char *data, size_t len)
{
    (void)ud;
    size_t have = strlen(replies);
    assert(have + len < sizeof(replies));
    memcpy(replies + have, data, len);
    replies[have + len] = 0;
}

static struct wsap_vtcore *term;
static struct wsap_vtcore_snapshot *frame;

static const char *row(int y)
{
    static char text[256];
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(frame);
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(frame, y);
    int n = 0;
    for (int x = 0; x < v->size.x; x++) text[n++] = cells[x].text ? (char)cells[x].text : ' ';
    while (n && text[n - 1] == ' ') n--;
    text[n] = 0;
    return text;
}

static void expect(const char *bytes, const char *row0, bool open)
{
    if (bytes) tt_write_bytes(term, bytes);
    assert(wsap_vtcore_snapshot_update_frame(frame, term));
    if (strcmp(row(0), row0) || (wsap_vtcore_sync_frame(term) != 0) != open) {
        fprintf(stderr, "after %s: row \"%s\", want \"%s\"; frame %llu\n", bytes ? bytes + 1 : "-",
                row(0), row0, (unsigned long long)wsap_vtcore_sync_frame(term));
        assert(!"wrong frame");
    }
}

int main(void)
{
    term = tt_new_opts(20, 4, &(struct wsap_vtcore_callbacks){.reply = reply});
    frame = wsap_vtcore_snapshot_new();
    assert(term && frame);

    /* The view stays as it was before the set. A repeated set preserves the frame. */
    expect("one", "one", false);
    expect("\033[?2026h\033[2J\033[Htwo", "one", true);
    uint64_t first = wsap_vtcore_sync_frame(term);
    expect("\033[?2026h\033[Hthree", "one", true);
    assert(wsap_vtcore_sync_frame(term) == first);
    expect("\033[?2026l", "three", false);
    /* Live updates continue to reflect the active screen. */
    tt_write_bytes(term, "\033[?2026h\033[2J\033[Hlive");
    assert(tt_view_cell(term, 0, 0)->text == 'l');
    expect("\033[?2026l", "live", false);

    /* A frame that ends inside a chunk displays, even when the next frame
     * starts in the same chunk. Each frame has a distinct counter value. */
    expect("\033[?2026h\033[2J\033[HA\033[?2026l\033[?2026h\033[2J\033[HB", "A", true);
    uint64_t second = wsap_vtcore_sync_frame(term);
    assert(second != first);
    expect("\033[?2026l\033[?2026h\033[2J", "B", true);
    assert(wsap_vtcore_sync_frame(term) != second);
    expect("\033[HC\033[?2026l", "C", false);

    /* Cursor, palette, and grapheme clusters belong to the captured frame. */
    tt_write_bytes(term, "\033[2J\033[He\xcc\x81 \xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x9a\x80\033]4;1;#123456\007\033[3;5H");
    tt_write_bytes(term, "\033[?2026h\033[2J\033[H\033]4;1;#654321\007\033[?25lx");
    assert(wsap_vtcore_snapshot_update_frame(frame, term));
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(frame);
    assert(v->cursor.visible && v->cursor.pos.x == 4 && v->cursor.pos.y == 2);
    assert((v->palette[1] & 0xffffff) == 0x123456);
    uint32_t cps[8];
    assert(wsap_vtcore_snapshot_cluster(frame, wsap_vtcore_snapshot_row(frame, 0)[0].text, cps, 8) == 2 && cps[1] == 0x301);
    assert(wsap_vtcore_snapshot_cluster(frame, wsap_vtcore_snapshot_row(frame, 0)[2].text, cps, 8) == 3 && cps[2] == 0x1f680);
    /* An unchanged held frame preserves its snapshot version. */
    uint64_t version = v->version;
    assert(wsap_vtcore_snapshot_update_frame(frame, term) && wsap_vtcore_snapshot_view(frame)->version == version);
    tt_write_bytes(term, "\033[?2026l\033[?25h");

    /* Every form of mode 2026 starts and ends a frame. */
    static const char *const begin[] = {"\033[?2026h", "\033[?25;2026h", "\033P=1s\033\\", "\033[?2026h\033[?2026s\033[?2026l\033[?2026r"};
    static const char *const end[] = {"\033[?2026l", "\033[?25;2026l", "\033P=2s\033\\", "\033[!p", "\033c"};
    for (size_t i = 0; i < sizeof(begin) / sizeof(*begin); i++) {
        for (size_t j = 0; j < sizeof(end) / sizeof(*end); j++) {
            char bytes[128];
            expect("\033[2J\033[Hbefore", "before", false);
            snprintf(bytes, sizeof(bytes), "%s\033[2J\033[Hafter", begin[i]);
            expect(bytes, "before", true);
            expect(end[j], j == 4 ? "" : "after", false);
        }
    }

    /* Host termination resets mode 2026 so DECRQM reports reset. */
    expect("\033[2J\033[Hbefore", "before", false);
    expect("\033[?2026h\033[2J\033[Hafter", "before", true);
    wsap_vtcore_sync_end(term);
    expect(NULL, "after", false);
    replies[0] = 0;
    tt_write_bytes(term, "\033[?2026$p");
    assert(!strcmp(replies, "\033[?2026;2$y"));

    /* A size-changing resize ends the frame; an identical size preserves it. */
    expect("\033[2J\033[Hbefore\033[?2026h\033[2J\033[Hafter", "before", true);
    assert(tt_resize(term, 20, 4));
    expect(NULL, "before", true);
    assert(tt_resize(term, 30, 4));
    expect(NULL, "after", false);
    assert(wsap_vtcore_snapshot_view(frame)->size.x == 30);

    /* A scrolled view preserves its rows until the frame ends. */
    expect("\033[2J\033[Hl1\r\nl2\r\nl3\r\nl4\r\nl5\r\nl6\r\nl7", "l4", false);
    wsap_vtcore_scroll(term, 1);
    expect(NULL, "l3", false);
    expect("\033[?2026h", "l3", true);
    wsap_vtcore_scroll(term, 1);
    expect(NULL, "l3", true);
    expect("\033[?2026l", "l2", false);

    /* An alternate screen switch inside an open frame stays hidden until end. */
    wsap_vtcore_scroll_to(term, 0);
    expect("\033[2J\033[Hmain", "main", false);
    expect("\033[?2026h\033[?1049h\033[2J\033[Halt", "main", true);
    expect("\033[?2026l", "alt", false);

    wsap_vtcore_sync_end(NULL);
    assert(!wsap_vtcore_sync_frame(NULL));
    wsap_vtcore_snapshot_free(frame);
    wsap_vtcore_free(term);
    puts("PASS");
    return 0;
}
