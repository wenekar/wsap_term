#ifndef TEST_APP_FIXTURE_H
#define TEST_APP_FIXTURE_H

#include <assert.h>
#include <stdio.h>

#include <wui_tk/geom.h>

#include "app/app.h"

struct test_app {
    struct app *app;
};

static inline void test_app_init(struct test_app *t, const char *command,
                                 wui_tk_vec2i size)
{
    char width[16], height[16];
    snprintf(width, sizeof(width), "%d", size.x);
    snprintf(height, sizeof(height), "%d", size.y);
    char *argv[12] = {
        "wsap_term", "--config", "NONE",
        "--width", width, "--height", height,
    };
    int argc = 7;
    if (command) {
        argv[argc++] = "--command";
        argv[argc++] = (char *)command;
    }
    int status = 0;
    t->app = app_create(argc, argv, &status);
    assert(t->app);
}

static inline void test_app_fini(struct test_app *t)
{
    app_destroy(t->app);
}

#endif
