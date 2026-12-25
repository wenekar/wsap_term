/* Feeds stdin to a terminal core and writes the core replies to stdout.
 * terminfo_core_test.py compares those replies against the terminfo entry. */
#include <wsap_vtcore/wsap_vtcore.h>

#include <stdio.h>

static void write_reply(void *ud, const char *bytes, size_t len)
{
    (void)ud;
    if (len > 0 && fwrite(bytes, 1, len, stdout) != len)
        return;
}

int main(void)
{
    struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .callbacks = { .reply = write_reply },
    });
    if (!t)
        return 1;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), stdin)) > 0;)
        wsap_vtcore_feed(t, buf, n, 0);
    wsap_vtcore_free(t);
    return 0;
}
