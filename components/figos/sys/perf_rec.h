// OS performance recorder and hardware inventory (console `perf`).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FIG_PERF_REST = 0,
    FIG_PERF_LIST = 1,
    FIG_PERF_TRANS = 2,
    FIG_PERF_KINDS = 3,
} fig_perf_kind_t;

extern volatile bool fig__perf_on;

void fig__perf_init(void);
void fig__perf_loop_active(bool on);
void fig__perf_poll(void);
void fig__perf_input(bool btn_edge, bool touch_edge, int64_t touch_us);
void fig__perf_record(fig_perf_kind_t kind, bool drawn, const char *screen,
                      int64_t start_us, int64_t now_us, uint32_t step_us, uint32_t probe_us,
                      uint32_t draw_us, uint32_t pic_us, uint32_t dither_us,
                      uint32_t wait_us, uint32_t send_us, bool gap_exempt);
