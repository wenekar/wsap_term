#ifndef APP_STATS_H
#define APP_STATS_H

#include <stdbool.h>

#include "yasl/yasl.h"
#include <wui_tk/host_yasl.h>

struct yasl_loop;

struct app_stats {
    struct yasl_loop *loop;
    const wui_tk_yasl_host *host;
    uint64_t timer_id;
    unsigned interval_ms;
};

bool app_stats_start(struct app_stats *s, struct yasl_loop *loop,
                     const wui_tk_yasl_host *host, unsigned interval_ms);
void app_stats_stop(struct app_stats *s);
void app_stats_report_final(const struct app_stats *s, wui_tk_yasl_window *last);

#endif
