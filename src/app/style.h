#ifndef APP_STYLE_H
#define APP_STYLE_H

#include <wui_tk/css.h>

/* Returns the sheet of assets/ui/app.css, layered over the UI core rules.
   The sheet lives for the process. */
const wui_tk_css_sheet *app_style_sheet(void);

#endif
