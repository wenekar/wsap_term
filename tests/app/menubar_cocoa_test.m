/*
 * Tests of the macOS menu bar.
 *
 * The installed main menu shows the entries and the key bindings of the app,
 * and an entry runs its command through the event loop.
 */

#import <AppKit/AppKit.h>

#include <assert.h>
#include <stdio.h>

#include <yasl/yasl.h>

#include "app/app.h"
#include "app/menubar.h"
#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"

static int total_tabs(const struct app *a)
{
    int tabs = 0;
    for (int i = 0; i < a->host.count; i++)
        tabs += app_tabs_count(a->host.windows[i]);
    return tabs;
}

static NSMenu *submenu(NSString *title)
{
    return [NSApp.mainMenu itemWithTitle:title].submenu;
}

int main(void)
{
    @autoreleasepool {
        struct test_app app;
        test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
        assert(app_open_terminal(app.app, 0, NULL, (wui_tk_vec2i){0}));
        app_menubar_install(app.app);

        size_t count = 0;
        const struct app_menu *menus = app_menubar_menus(&count);
        assert(NSApp.mainMenu.numberOfItems == (NSInteger)count);
        assert(NSApp.windowsMenu == submenu(@"Window"));
        assert(NSApp.helpMenu == submenu(@"Help"));

        NSMenuItem *new_tab = [submenu(@"Shell") itemWithTitle:@"New Tab"];
        assert(new_tab && [new_tab.keyEquivalent isEqualToString:@"t"]);
        assert(new_tab.keyEquivalentModifierMask == NSEventModifierFlagCommand);
        assert([new_tab.target validateMenuItem:new_tab]);
        NSMenuItem *palette = [submenu(@"View") itemWithTitle:@"Command Palette…"];
        assert(palette.keyEquivalentModifierMask ==
               (NSEventModifierFlagCommand | NSEventModifierFlagShift));

        /* The tab opens in the window that has the keyboard, or in a new
         * window when the test process is not the active application. */
        assert(total_tabs(app.app) == 1);
        [NSApp sendAction:new_tab.action to:new_tab.target from:new_tab];
        uint64_t end = yasl_time_ns() + UINT64_C(10000000000);
        while (total_tabs(app.app) < 2) {
            assert(yasl_time_ns() < end);
            assert(yasl_loop_step(app.app->loop, 100) >= 0);
        }

        test_app_fini(&app);
        for (size_t i = 0; i < count; i++)
            assert(!submenu(@(menus[i].title)));
    }
    puts("PASS: macOS menu bar tests");
    return 0;
}
