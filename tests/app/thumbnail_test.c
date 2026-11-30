#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "app/app.h"
#include "app/thumbnail.h"
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include "helpers/app_fixture.h"
#include "term_api.h"
#include <wui_tk/scene.h>

static void thumbnail_tracks_content(void)
{
    struct test_app fixture = {0};
    test_app_init(&fixture, NULL, (wui_tk_vec2i){ .x = 800, .y = 600 });
    struct wsap_vtcore *term = tt_new(40, 10);
    assert(term);
    tt_write(term, "hello", 5);

    void *state = NULL;
    wui_tk_image_ref image = {0};
    assert(app_thumbnail_capture(fixture.app, &state, wui_tk_font_instance_default(),
                                 term, 100, &image));
    assert(image.size.x == 100 && image.size.y > 0);
    uint64_t gen = image.gen;
    size_t bytes = (size_t)image.size.x * image.size.y * sizeof(*image.pixels);
    uint32_t *before = malloc(bytes);
    assert(before);
    memcpy(before, image.pixels, bytes);
    assert(app_thumbnail_capture(fixture.app, &state, wui_tk_font_instance_default(),
                                 term, 100, &image));
    assert(image.gen == gen);

    tt_write(term, "\r\nworld", 7);
    assert(app_thumbnail_capture(fixture.app, &state, wui_tk_font_instance_default(),
                                 term, 100, &image));
    assert(image.gen != gen);
    assert((size_t)image.size.x * image.size.y * sizeof(*image.pixels) == bytes);
    assert(memcmp(before, image.pixels, bytes) != 0);
    free(before);

    gen = image.gen;
    const wui_tk_font_instance_desc bigger = {
        .size = {
            .pt = wui_tk_font_instance_size_pt(wui_tk_font_instance_default()) + 2,
            .scale_120 = wui_tk_font_instance_scale_120(wui_tk_font_instance_default()),
        },
    };
    wui_tk_font_instance *other = wui_tk_font_instance_acquire(&bigger);
    assert(other);
    assert(app_thumbnail_capture(fixture.app, &state, other, term, 100, &image));
    assert(image.gen != gen);
    wui_tk_font_instance_unref(other);

    app_thumbnail_release(state);
    wsap_vtcore_free(term);
    test_app_fini(&fixture);
}

int main(void)
{
    thumbnail_tracks_content();
    return 0;
}
