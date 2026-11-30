#include <stdio.h>

#include "app/style.h"
#include "app_css.h"
#include <wui_tk/css.h>
#include <wui_tk/str.h>
#include "app/identity.h"

static wui_tk_css_sheet app_sheet;
static bool app_sheet_ready;

const wui_tk_css_sheet *app_style_sheet(void)
{
    if (!app_sheet_ready) {
        wui_tk_css_init_default(&app_sheet);
        if (wui_tk_css_parse(&app_sheet, wui_tk_cstr(kAppCss)) != WUI_TK_OK)
            fprintf(stderr, "[%s] cannot parse the app stylesheet\n", app_name());
        app_sheet_ready = true;
    }
    return &app_sheet;
}
