#include "terminal/drop.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    char *path = terminal_quote_path("/tmp/a b's.txt");
    assert(path && strcmp(path, "'/tmp/a b'\\''s.txt'") == 0);
    free(path);
    assert(!terminal_quote_path("/tmp/line\nbreak"));

    const char *uris = "# files\r\nfile:///tmp/a%20b.txt\r\n"
                       "file://localhost/tmp/b%27s.txt\n"
                       "https://example.com/nope\nfile://remote/tmp/nope\n";
    path = terminal_quote_uri_list(uris, strlen(uris));
    assert(path && strcmp(path, "'/tmp/a b.txt' '/tmp/b'\\''s.txt'") == 0);
    free(path);

    const char *lines = "/tmp/a b\n\n/tmp/it's\n/tmp/tab\there\n/tmp/$(id);rm";
    path = terminal_quote_path_lines(lines, strlen(lines));
    assert(path && strcmp(path, "'/tmp/a b' '/tmp/it'\\''s' '/tmp/$(id);rm'") == 0);
    free(path);
    /* Paths of quotes only need the most space. */
    path = terminal_quote_path_lines("'\n'\n'", 5);
    assert(path && strcmp(path, "''\\''' ''\\''' ''\\'''") == 0);
    free(path);
    assert(!terminal_quote_path_lines("\n\n", 2));
    assert(!terminal_quote_path_lines("/tmp/a\0b", 8));
    return 0;
}
