#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "helpers/test_util.h"
#include "pty/shell.h"

int main(void)
{
    char parent[PATH_MAX];
    test_make_temp_dir(parent, sizeof(parent), "pty-shell-test");
    char child[PATH_MAX + 16];
    int cn = snprintf(child, sizeof(child), "%s/nested", parent);
    assert(cn > 0 && (size_t)cn < sizeof(child));
    assert(mkdir(child, 0700) == 0);
    assert(chdir(child) == 0);
    char real_child[PATH_MAX];
    assert(getcwd(real_child, sizeof(real_child)));

    char out[PATH_MAX];
    assert(pty_read_pid_cwd_buf(getpid(), out, sizeof(out)));
    assert(!strcmp(out, real_child));

    size_t parent_len = strlen(real_child) - strlen("/nested");
    assert(!pty_read_pid_cwd_buf(getpid(), out, parent_len + 1));
    assert(!pty_read_pid_cwd_buf(getpid(), out, strlen(real_child)));
    assert(pty_read_pid_cwd_buf(getpid(), out, strlen(real_child) + 1));
    assert(!strcmp(out, real_child));

    assert(chdir("/") == 0);
    assert(rmdir(child) == 0);
    assert(rmdir(parent) == 0);
    return 0;
}
