#ifndef APP_THUMBNAIL_H
#define APP_THUMBNAIL_H

#include <stdbool.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

struct app;
struct wsap_vtcore;

bool app_thumbnail_capture(void *ud, void **state, wui_tk_font_instance *font,
                           struct wsap_vtcore *term, int width, wui_tk_image_ref *image);
void app_thumbnail_release(void *state);

#endif
