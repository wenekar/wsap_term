#import <AppKit/AppKit.h>

#include <stdlib.h>

#include "app/app.h"
#include "app/menubar.h"
#include <yasl/yasl.h>

/* This file uses manual reference counting, as the window layer does. */

static NSWindow *native_window(const wui_tk_yasl_window *w)
{
    struct yasl_surface *surface = wui_tk_yasl_window_surface(w);
    struct yasl_native native = {0};
    if (!surface || yasl_surface_get_native(surface, &native) < 0)
        return nil;
    return (NSWindow *)native.ns_window;
}

/* Returns the app window that has the keyboard, or NULL when a system panel
 * or no window has it. */
static wui_tk_yasl_window *key_window(const struct app *a)
{
    NSWindow *key = NSApp.keyWindow;
    for (int i = 0; key && i < a->host.count; i++)
        if (native_window(a->host.windows[i]) == key)
            return a->host.windows[i];
    return NULL;
}

struct menu_request {
    struct app *app;
    int command;
};

static void run_request(void *userdata)
{
    struct menu_request request = *(struct menu_request *)userdata;
    free(userdata);
    @autoreleasepool {
        app_menubar_run(request.app, key_window(request.app), request.command);
    }
}

@interface WsapMenuBar : NSObject <NSMenuDelegate, NSMenuItemValidation> {
@public
    struct app *app;
}
@end

@implementation WsapMenuBar

- (void)runItem:(NSMenuItem *)sender
{
    const struct app_menu_item *item = [sender.representedObject pointerValue];
    NSEvent *event = NSApp.currentEvent;
    const NSEventModifierFlags chord_mods = NSEventModifierFlagCommand |
        NSEventModifierFlagControl | NSEventModifierFlagOption;
    /* The window decides about a chord of the keymap. It gives some of them
     * to the shell, such as Copy without a selection, and it needs the press
     * of a key that it reports the release of. A key without these modifiers
     * chose an entry of the open menu. */
    if (!item->chord && event.type == NSEventTypeKeyDown &&
        (event.modifierFlags & chord_mods) && key_window(app)) {
        [NSApp.keyWindow sendEvent:event];
        return;
    }
    if (item->selector && !key_window(app) &&
        [NSApp sendAction:NSSelectorFromString(@(item->selector)) to:nil from:sender])
        return;
    /* A command can open or close a window, and AppKit still dispatches the
     * event here. */
    struct menu_request *request = malloc(sizeof(*request));
    if (!request)
        return;
    *request = (struct menu_request){ .app = app, .command = item->command };
    if (yasl_loop_post(app->loop, run_request, request) != 0)
        free(request);
}

- (BOOL)validateMenuItem:(NSMenuItem *)sender
{
    const struct app_menu_item *item = [sender.representedObject pointerValue];
    wui_tk_yasl_window *window = key_window(app);
    if (app_menubar_enabled(window, item->command))
        return YES;
    return !window && item->selector &&
        [NSApp targetForAction:NSSelectorFromString(@(item->selector))] != nil;
}

/* AppKit calls this before it shows a menu and before it looks for a key
 * equivalent, so a reload of the key bindings needs no other update. */
- (void)menuNeedsUpdate:(NSMenu *)menu
{
    const wui_tk_yasl_window *window = key_window(app);
    const wui_tk_keymap *keymap = window
        ? wui_tk_yasl_window_keymap(window) : &app->host.keymap;
    for (NSMenuItem *entry in menu.itemArray) {
        /* AppKit adds entries of its own, such as the window list. */
        if (![entry.representedObject isKindOfClass:[NSValue class]])
            continue;
        const struct app_menu_item *item = [entry.representedObject pointerValue];
        struct app_menu_chord chord = {0};
        NSString *key = @"";
        NSEventModifierFlags mods = 0;
        if (app_menubar_chord(keymap, item, &chord)) {
            key = [[[NSString alloc] initWithBytes:&chord.character
                                            length:sizeof(chord.character)
                                          encoding:NSUTF32LittleEndianStringEncoding]
                autorelease];
            if (chord.mods & WUI_TK_INPUT_MOD_SUPER) mods |= NSEventModifierFlagCommand;
            if (chord.mods & WUI_TK_INPUT_MOD_SHIFT) mods |= NSEventModifierFlagShift;
            if (chord.mods & WUI_TK_INPUT_MOD_CTRL) mods |= NSEventModifierFlagControl;
            if (chord.mods & WUI_TK_INPUT_MOD_ALT) mods |= NSEventModifierFlagOption;
        }
        entry.keyEquivalent = key ? key : @"";
        entry.keyEquivalentModifierMask = mods;
    }
}

@end

/* The menu entries do not retain their target. */
static WsapMenuBar *menu_bar;

static NSString *menu_label(const char *label)
{
    NSString *name = NSRunningApplication.currentApplication.localizedName;
    return [@(label) stringByReplacingOccurrencesOfString:@"%s"
                                               withString:name ? name : @""];
}

static NSMenuItem *add_item(NSMenu *menu, const struct app_menu_item *item)
{
    if (!item->label) {
        NSMenuItem *separator = [NSMenuItem separatorItem];
        [menu addItem:separator];
        return separator;
    }
    SEL action = item->command ? @selector(runItem:)
        : item->selector ? NSSelectorFromString(@(item->selector)) : NULL;
    NSMenuItem *entry = [menu addItemWithTitle:menu_label(item->label)
                                        action:action keyEquivalent:@""];
    entry.target = item->command ? menu_bar : nil;
    entry.representedObject = [NSValue valueWithPointer:item];
    /* The keymap compares the characters of the active keyboard layout, so
     * AppKit must not move a shortcut to another key. */
    entry.allowsAutomaticKeyEquivalentLocalization = NO;
    if (item->services) {
        NSMenu *services = [[[NSMenu alloc] initWithTitle:entry.title] autorelease];
        entry.submenu = services;
        NSApp.servicesMenu = services;
    }
    return entry;
}

void app_menubar_install(struct app *a)
{
    @autoreleasepool {
        if (!menu_bar)
            menu_bar = [[WsapMenuBar alloc] init];
        menu_bar->app = a;
        NSMenu *bar = [[[NSMenu alloc] initWithTitle:@""] autorelease];
        size_t count = 0;
        const struct app_menu *menus = app_menubar_menus(&count);
        for (size_t i = 0; i < count; i++) {
            NSString *title = menu_label(menus[i].title);
            NSMenu *menu = [[[NSMenu alloc] initWithTitle:title] autorelease];
            for (size_t j = 0; j < menus[i].count; j++)
                add_item(menu, &menus[i].items[j]);
            menu.delegate = menu_bar;
            [menu_bar menuNeedsUpdate:menu];
            NSMenuItem *entry = [bar addItemWithTitle:title action:NULL
                                        keyEquivalent:@""];
            entry.submenu = menu;
            if (menus[i].role == APP_MENU_ROLE_WINDOWS)
                NSApp.windowsMenu = menu;
            else if (menus[i].role == APP_MENU_ROLE_HELP)
                NSApp.helpMenu = menu;
        }
        NSApp.mainMenu = bar;
    }
}

void app_menubar_remove(void)
{
    if (!menu_bar)
        return;
    @autoreleasepool {
        /* macOS 26 still reports a main menu after an assignment of nil. */
        NSApp.mainMenu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
        [menu_bar release];
        menu_bar = nil;
    }
}

void app_menubar_raise(wui_tk_yasl_window *window)
{
    @autoreleasepool {
        [native_window(window) makeKeyAndOrderFront:nil];
    }
}
