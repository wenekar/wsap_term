#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "session/session.h"
#include "pty/shell.h"

int main(void)
{
    struct session s = { .term = wsap_vtcore_new(NULL) };
    assert(s.term);
    char out[4096];
    int failures = 0;

    const char cwd[] = "\033]7;file:///tmp\033\\";
    wsap_vtcore_feed(s.term, cwd, sizeof(cwd) - 1, 0);
    assert(session_cwd(&s, out, sizeof(out)));
    assert(!strcmp(out, "/tmp"));
    assert(!session_cwd(&s, out, strlen("/tmp")));
    assert(session_cwd(&s, out, strlen("/tmp") + 1));
    assert(!strcmp(out, "/tmp"));

    const char foreign[] = "\033]7;file://otherhost.invalid/etc\033\\";
    wsap_vtcore_feed(s.term, foreign, sizeof(foreign) - 1, 0);
    if (!session_cwd(&s, out, sizeof(out)) || strcmp(out, "/tmp") != 0) {
        fprintf(stderr,
                "FAIL boundary-11: foreign-host OSC 7 changed session_cwd to \"%s\" (expected \"/tmp\")\n",
                out);
        failures++;
    }

    s.pty.pid = getpid();
    const char file[] = "\033]7;file:///dev/null\033\\";
    wsap_vtcore_feed(s.term, file, sizeof(file) - 1, 0);
    char expected[sizeof(out)];
    assert(pty_read_pid_cwd_buf(getpid(), expected, sizeof(expected)));
    assert(session_cwd(&s, out, sizeof(out)));
    assert(!strcmp(out, expected));

    wsap_vtcore_free(s.term);
    return failures ? 1 : 0;
}
