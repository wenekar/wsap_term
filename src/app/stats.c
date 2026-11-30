#define _GNU_SOURCE

#include <stdio.h>
#include "app/stats.h"
#include "yasl/yasl.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/types.h>

static uint64_t tick(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    struct app_stats *s = ud;
    wui_tk_yasl_window *w = s->host->primary;
    if (!w || !wui_tk_yasl_window_surface(w))
        return 0;
    wui_tk_yasl_frame_stats_print(wui_tk_yasl_window_stats(w));
    return interval_ns;
}

bool app_stats_start(struct app_stats *s, struct yasl_loop *loop,
                     const wui_tk_yasl_host *host, unsigned interval_ms)
{
    *s = (struct app_stats){
        .loop = loop, .host = host, .interval_ms = interval_ms,
    };
    if (!interval_ms)
        return true;
    s->timer_id = yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(interval_ms), tick, s);
    return s->timer_id != 0;
}

void app_stats_stop(struct app_stats *s)
{
    if (s->loop && s->timer_id) {
        yasl_loop_del_timer(s->loop, s->timer_id);
        s->timer_id = 0;
    }
}

void app_stats_report_final(const struct app_stats *s, wui_tk_yasl_window *last)
{
    if (!s->interval_ms || !last || !wui_tk_yasl_window_surface(last))
        return;
    wui_tk_vec2i size = wui_tk_yasl_window_size(last);
    printf("[final] %dx%d\n", size.x, size.y);
    wui_tk_yasl_frame_stats_print(wui_tk_yasl_window_stats(last));
}
