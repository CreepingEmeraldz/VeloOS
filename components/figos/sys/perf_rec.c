// Frame-loop performance recorder and hardware parts report (`perf` console command, PSRAM buffer only).
#include "perf_rec.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "console.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "fig_hw.h"
#include "fig_os.h"
#include "fig_store_int.h"
#include "fig_version.h"
#include "fig_wasm.h"
#include "figos.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gfx.h"
#include "store.h"

#define WORST_N 16
#define WORK_BINS 128
#define LINE_CAP 128
#define PERF_LINES 40
#define SCREENS 8                // whose lists' speed is told apart

typedef struct {
    uint32_t frames;
    uint32_t max_us;
    uint64_t work_sum_us;
    uint32_t hist[5];          // inter-frame gaps: <=17, <=33, <=50, <=67, >67 ms
    uint32_t work_bins[WORK_BINS]; // 0..126 ms in 1 ms bins, 127: >=127 ms
    uint64_t step_us, probe_us, draw_us, pic_us, dither_us, wait_us, send_us;
    int64_t last_us;
} kind_stat_t;

typedef struct {
    int64_t when_us;
    char screen[16];
    uint8_t kind;
    uint16_t tot_ms;
    uint16_t step_ms, probe_ms, draw_ms, pic_ms, dither_ms, wait_ms, send_ms;
} worst_t;

extern uint32_t gfx_sprites_late, gfx_sprites_missed;
typedef struct {
    bool recording, was_still; // was_still: the round before drew nothing, and the loop slept till something came
    int64_t start_us, stop_us, prev_loop_us;
    uint32_t total_frames, stalls, max_stall_ms, min_free_kb;
    int64_t btn_pend_us, touch_pend_us;
    uint16_t btn_last_ms, btn_max_ms, touch_last_ms, touch_max_ms;
    kind_stat_t k[FIG_PERF_KINDS];
    worst_t worst[WORST_N];
    int nlines;
    bool mv_ok;                // the board says what its display showed (board_motion_stats)
    uint32_t mv[2][4];         // transitions, moving lists: frames, ms, longest gap, motions
    gfx_live_cost_t cost;      // a moving list's pictures and clears
    uint32_t late0, missed0, late, missed;   // rows drawn on the way, and for want of memory: at the start, since
    struct { char name[16]; uint32_t frames, late, late_at, max_ms; uint64_t work_us, gap_us; int64_t last_us; } scr[SCREENS];   // moving lists, by screen
    char lines[PERF_LINES][LINE_CAP];
    char resp[LINE_CAP];
} perf_state_t;

volatile bool fig__perf_on;
static perf_state_t *P;
static volatile bool loop_active, req_pending, parts_all;
static volatile int req_op, req_arg;

enum { REQ_START = 1, REQ_STOP, REQ_RESET, REQ_PERF_LINE, REQ_PARTS_LINE, REQ_PARTS_ALL };

__attribute__((weak)) void board_hw_parts(board_hw_parts_t *out)
{
    memset(out, 0, sizeof *out);
#ifdef HOST
    out->soc = "Host";
    out->cpu = "Sim";
#else
    out->soc = "ESP32-S3";
    out->cpu = "LX7";
#endif
    out->cpu_mhz = 240;
    out->de_state = (gfx_hw_img565 || gfx_hw_cov) ? "on" : "none";
    out->de_formats = gfx_hw_img565 ? "RGB888+BGR565" : "none";
    out->gpu = "none";
    out->te_ms = 17;
    out->fw_ver = fig_os_commit();
}

__attribute__((weak)) bool board_motion_stats(bool clear, uint32_t out[2][4]) { (void)clear; (void)out; return false; }

static bool ensure(void)
{
    if (P) return true;
    P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM);
    if (!P) P = calloc(1, sizeof *P);
    return P != NULL;
}

static uint32_t cur_free_kb(void)
{
    board_mem_stats_t m = { 0 };
    board_mem_stats(&m);
    if (m.free_kb) return m.free_kb;
    return (uint32_t)(heap_caps_get_free_size(0) / 1024);
}

static void state_reset(void)
{
    if (!P) return;
    fig__perf_on = false;
    memset(P, 0, sizeof *P);
}

static void state_start(int64_t now_us)
{
    if (!ensure()) return;
    memset(P, 0, sizeof *P);
    P->recording = true;
    P->start_us = P->prev_loop_us = now_us;
    P->min_free_kb = cur_free_kb();
    uint32_t gone[2][4];
    P->mv_ok = board_motion_stats(true, gone);
    gfx_live_cost = (gfx_live_cost_t){ 0 };
    P->late0 = gfx_sprites_late; P->missed0 = gfx_sprites_missed;
    fig__perf_on = true;
}

void fig__perf_loop_active(bool on) { loop_active = on; }

void fig__perf_input(bool btn_edge, bool touch_edge, int64_t touch_us)
{
    if (!fig__perf_on || !P) return;
    int64_t now = esp_timer_get_time();
    if (btn_edge && !P->btn_pend_us) P->btn_pend_us = now;
    if (touch_edge && !P->touch_pend_us) P->touch_pend_us = touch_us > 0 && touch_us <= now ? touch_us : now;
}

static uint32_t us_p95(const kind_stat_t *s)
{
    if (!s->frames) return 0;
    uint32_t want = (uint32_t)((uint64_t)s->frames * 95 + 99) / 100, c = 0;
    for (int i = 0; i < WORK_BINS; i++) {
        c += s->work_bins[i];
        if (c >= want) return (uint32_t)i;
    }
    return WORK_BINS - 1;
}

static uint16_t to_ms(uint32_t us)
{
    uint32_t ms = (us + 500) / 1000;
    return ms > 65535u ? 65535u : (uint16_t)ms;
}

void fig__perf_record(fig_perf_kind_t kind, bool drawn, const char *screen,
                      int64_t start_us, int64_t now_us, uint32_t step_us, uint32_t probe_us,
                      uint32_t draw_us, uint32_t pic_us, uint32_t dither_us,
                      uint32_t wait_us, uint32_t send_us, bool gap_exempt)
{
    if (!fig__perf_on || !P || (unsigned)kind >= FIG_PERF_KINDS) return;
    if (P->prev_loop_us && !gap_exempt) {
        int64_t lg = now_us - (P->was_still ? start_us : P->prev_loop_us);
        if (lg > 100000) {
            uint32_t lms = (uint32_t)(lg / 1000);
            P->stalls++;
            if (lms > P->max_stall_ms) P->max_stall_ms = lms;
        }
    }
    P->prev_loop_us = now_us;
    P->was_still = !drawn && kind == FIG_PERF_REST;

    if (!drawn && kind != FIG_PERF_TRANS) return;

    P->total_frames++;
    if ((P->total_frames & 15u) == 1u) {
        uint32_t fk = cur_free_kb();
        if (fk && (!P->min_free_kb || fk < P->min_free_kb)) P->min_free_kb = fk;
    }
    if (P->btn_pend_us) {
        int64_t d = (now_us - P->btn_pend_us) / 1000;
        uint16_t ms = d < 0 ? 0 : d > 65535 ? 65535 : (uint16_t)d;
        P->btn_last_ms = ms;
        if (ms > P->btn_max_ms) P->btn_max_ms = ms;
        P->btn_pend_us = 0;
    }
    if (P->touch_pend_us) {
        int64_t d = (now_us - P->touch_pend_us) / 1000;
        uint16_t ms = d < 0 ? 0 : d > 65535 ? 65535 : (uint16_t)d;
        P->touch_last_ms = ms;
        if (ms > P->touch_max_ms) P->touch_max_ms = ms;
        P->touch_pend_us = 0;
    }

    if (kind == FIG_PERF_LIST) {
        int at = 0;
        const char *const nm = screen && screen[0] ? screen : "-";
        while (at < SCREENS && P->scr[at].name[0] && strncmp(P->scr[at].name, nm, sizeof P->scr[at].name - 1)) at++;
        if (at < SCREENS) {
            __typeof__(P->scr[0]) *c = &P->scr[at];
            if (!c->name[0]) { snprintf(c->name, sizeof c->name, "%s", nm); for (char *q = c->name; *q; q++) if (*q == ' ') *q = '-'; }
            const int64_t gap = now_us - c->last_us;
            if (c->last_us && gap < 300000) {        // (longer: another scroll of it)
                c->frames++; c->gap_us += (uint64_t)gap; c->work_us += step_us + probe_us + draw_us + pic_us + dither_us + wait_us + send_us;
                if (gap / 1000 > c->max_ms) c->max_ms = (uint32_t)(gap / 1000);
                c->late += gfx_sprites_late - c->late_at;
            }
            c->last_us = now_us; c->late_at = gfx_sprites_late;
        }
    }
    kind_stat_t *s = &P->k[kind];
    if (s->last_us && !gap_exempt) {
        int64_t gap = (now_us - s->last_us) / 1000;
        if (gap >= 0 && gap < 1000) {
            int b = gap <= 17 ? 0 : gap <= 33 ? 1 : gap <= 50 ? 2 : gap <= 67 ? 3 : 4;
            s->hist[b]++;
        }
    }
    s->last_us = now_us;

    uint32_t work_us = step_us + probe_us + draw_us + pic_us + dither_us + wait_us;
    s->frames++;
    s->work_sum_us += work_us;
    if (work_us > s->max_us) s->max_us = work_us;
    int wbin = (int)((work_us + 500) / 1000);
    if (wbin >= WORK_BINS) wbin = WORK_BINS - 1;
    s->work_bins[wbin]++;

    s->step_us += step_us;
    s->probe_us += probe_us;
    s->draw_us += draw_us;
    s->pic_us += pic_us;
    s->dither_us += dither_us;
    s->wait_us += wait_us;
    s->send_us += send_us;

    uint16_t tot_ms = to_ms(work_us + send_us);
    int min_i = 0;
    for (int i = 1; i < WORST_N; i++) {
        if (P->worst[i].tot_ms < P->worst[min_i].tot_ms) min_i = i;
    }
    if (tot_ms > P->worst[min_i].tot_ms || P->worst[min_i].when_us == 0) {
        worst_t *w = &P->worst[min_i];
        w->when_us = now_us;
        snprintf(w->screen, sizeof w->screen, "%s", screen && screen[0] ? screen : "-");
        w->kind = (uint8_t)kind;
        w->tot_ms = tot_ms;
        w->step_ms = to_ms(step_us);
        w->probe_ms = to_ms(probe_us);
        w->draw_ms = to_ms(draw_us);
        w->pic_ms = to_ms(pic_us);
        w->dither_ms = to_ms(dither_us);
        w->wait_ms = to_ms(wait_us);
        w->send_ms = to_ms(send_us);
    }
}

static void take(perf_state_t *p)
{
    if (p->mv_ok) board_motion_stats(false, p->mv);
    p->cost = gfx_live_cost;
    p->late = gfx_sprites_late - p->late0; p->missed = gfx_sprites_missed - p->missed0;
}

static void build_perf_lines(int64_t now_us)
{
    if (!P) return;
    static const char *const KN[FIG_PERF_KINDS] = { "rest", "list", "trans" };
    static const char KC[FIG_PERF_KINDS] = { 'r', 'l', 't' };
    worst_t sorted[WORST_N];
    int nw = 0;
    for (int i = 0; i < WORST_N; i++) {
        if (P->worst[i].when_us) sorted[nw++] = P->worst[i];
    }
    for (int i = 0; i < nw; i++) {
        for (int j = i + 1; j < nw; j++) {
            if (sorted[j].tot_ms > sorted[i].tot_ms) {
                worst_t tmp = sorted[i]; sorted[i] = sorted[j]; sorted[j] = tmp;
            }
        }
    }
    if (P->recording) take(P);
    int nscr = 0;
    while (nscr < SCREENS && P->scr[nscr].name[0]) nscr++;
    int total = 1 + 2 * FIG_PERF_KINDS + (P->mv_ok ? 4 + GFX_PARTS : 0) + nscr + nw;
    if (total > PERF_LINES) total = PERF_LINES;
    P->nlines = total;

    int64_t end_us = P->recording ? now_us : P->stop_us;
    uint32_t dur_ms = P->start_us && end_us > P->start_us ? (uint32_t)((end_us - P->start_us) / 1000) : 0;
    snprintf(P->lines[0], LINE_CAP,
             "@OK perf 0/%d on=%d ms=%lu frm=%lu stl=%lu smax=%lu mem=%lu btn=%u/%u tch=%u/%u",
             total, P->recording ? 1 : 0, (unsigned long)dur_ms, (unsigned long)P->total_frames,
             (unsigned long)P->stalls, (unsigned long)P->max_stall_ms, (unsigned long)P->min_free_kb,
             P->btn_last_ms, P->btn_max_ms, P->touch_last_ms, P->touch_max_ms);

    int idx = 1;
    for (int k = 0; k < FIG_PERF_KINDS; k++) {
        const kind_stat_t *s = &P->k[k];
        uint32_t avg = s->frames ? (uint32_t)((s->work_sum_us / s->frames + 500) / 1000) : 0;
        uint32_t p95 = us_p95(s);
        uint32_t mx = (s->max_us + 500) / 1000;
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP,
                 "@OK perf %d/%d k=%s n=%lu avg=%lu p95=%lu max=%lu h=%lu,%lu,%lu,%lu,%lu",
                 li, total, KN[k], (unsigned long)s->frames, (unsigned long)avg,
                 (unsigned long)p95, (unsigned long)mx,
                 (unsigned long)s->hist[0], (unsigned long)s->hist[1], (unsigned long)s->hist[2],
                 (unsigned long)s->hist[3], (unsigned long)s->hist[4]);
    }
    for (int k = 0; k < FIG_PERF_KINDS; k++) {
        const kind_stat_t *s = &P->k[k];
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP,
                 "@OK perf %d/%d p=%s stp=%lu prb=%lu drw=%lu pic=%lu dit=%lu wit=%lu snd=%lu",
                 li, total, KN[k],
                 (unsigned long)((s->step_us + 500) / 1000), (unsigned long)((s->probe_us + 500) / 1000),
                 (unsigned long)((s->draw_us + 500) / 1000), (unsigned long)((s->pic_us + 500) / 1000),
                 (unsigned long)((s->dither_us + 500) / 1000), (unsigned long)((s->wait_us + 500) / 1000),
                 (unsigned long)((s->send_us + 500) / 1000));
    }
    // what the display showed: the rate a transition is seen at (the kinds above are figOS's loop, idle meanwhile)
    for (int k = 0; k < 2 && P->mv_ok; k++) {
        const uint32_t *m = P->mv[k], gaps = m[0] > m[3] ? m[0] - m[3] : 0;
        const uint32_t fps10 = m[1] ? (uint32_t)(((uint64_t)gaps * 10000 + m[1] / 2) / m[1]) : 0;
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP, "@OK perf %d/%d m=%s n=%lu run=%lu ms=%lu gap=%lu fps=%lu.%lu",
                 li, total, k ? "list" : "trans", (unsigned long)m[0], (unsigned long)m[3], (unsigned long)m[1],
                 (unsigned long)m[2], (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10));
    }
    // (as two more of those, which the phone's app prints as they are: the pictures' motions are the rows drawn on the way, their gap
    // the ones that found no memory)
    if (P->mv_ok) {
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP, "@OK perf %d/%d m=pics(motions:late,gap:nomem) n=%lu run=%lu ms=%lu gap=%lu fps=0", li, total,
                 (unsigned long)P->cost.pics, (unsigned long)P->late, (unsigned long)(P->cost.pics_us / 1000), (unsigned long)P->missed);
        li = idx++;
        snprintf(P->lines[li], LINE_CAP, "@OK perf %d/%d m=clears n=%lu run=0 ms=%lu gap=0 fps=0", li, total,
                 (unsigned long)P->cost.clears, (unsigned long)(P->cost.clears_us / 1000));
        static const char *const PN[GFX_PARTS] = { "looks", "screen(whole)", "bars", "over", "end", "wait", "late", "packed", "ahead", "shapes", "keep", "top", "letgo" };   // (gfx.h GFX_PART_*)
        for (int k = 0; k < GFX_PARTS; k++) {
            li = idx++;
            snprintf(P->lines[li], LINE_CAP, "@OK perf %d/%d m=%s n=%lu run=%lu ms=%lu gap=0 fps=0", li, total, PN[k],
                     (unsigned long)P->cost.part[k].n, (unsigned long)(k == GFX_PART_WAIT ? board_hw_timeouts() : k == GFX_PART_PACKED ? P->cost.released : 0),   // (run: waits the engine missed since boot; times the display let go of pictures)
                     (unsigned long)(P->cost.part[k].us / 1000));
        }
    }
    // each screen whose list moved: its frames, its rows drawn on the way, the work, the longest gap, its rate
    for (int i = 0; i < nscr; i++) {
        __typeof__(P->scr[0]) const *c = &P->scr[i];
        const uint32_t fps10 = c->gap_us ? (uint32_t)((uint64_t)c->frames * 10000000 / c->gap_us) : 0;
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP, "@OK perf %d/%d m=list:%s n=%lu run=%lu ms=%lu gap=%lu fps=%lu.%lu", li, total, c->name, (unsigned long)c->frames, (unsigned long)c->late,
                 (unsigned long)(c->work_us / 1000), (unsigned long)c->max_ms, (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10));
    }
    for (int i = 0; i < nw && idx < total; i++) {
        const worst_t *w = &sorted[i];
        uint32_t ago_ms = end_us > w->when_us ? (uint32_t)((end_us - w->when_us) / 1000) : 0;
        int li = idx++;
        snprintf(P->lines[li], LINE_CAP,
                 "@OK perf %d/%d w=%lu %.12s k=%c tot=%u s=%u p=%u d=%u i=%u t=%u x=%u n=%u",
                 li, total, (unsigned long)ago_ms, w->screen, KC[w->kind % 3],
                 w->tot_ms, w->step_ms, w->probe_ms, w->draw_ms,
                 w->pic_ms, w->dither_ms, w->wait_ms, w->send_ms);
    }
}

static void format_parts_line(int line_i, char *out, int cap)
{
    board_hw_parts_t hw = { 0 };
    board_hw_parts(&hw);
    if (line_i == 0) {
        snprintf(out, cap, "@OK perf parts 0/5 soc=%s cpu=%s_%dMHz fw=%s bld=0x%lx",
                 hw.soc ? hw.soc : "?", hw.cpu ? hw.cpu : "?", hw.cpu_mhz,
                 hw.fw_ver ? hw.fw_ver : FIG_OS_VERSION, (unsigned long)hw.build_code);
    } else if (line_i == 1) {
        snprintf(out, cap, "@OK perf parts 1/5 pan=%dx%d_%dms de=%s(%s) gpu=%s",
                 FIG_W, FIG_H, hw.te_ms ? hw.te_ms : 17,
                 hw.de_state ? hw.de_state : "off", hw.de_formats ? hw.de_formats : "-",
                 hw.gpu ? hw.gpu : "none");
    } else if (line_i == 2) {
        board_mem_stats_t mem = { 0 };
        board_mem_stats(&mem);
        int su = 0, sf = 0, sk = 0;
        struct fstore *fs = fig__store();
        if (fs) fstore_stats(fs, &su, &sf, &sk, NULL, NULL);
        board_nand_info_t nd = { 0 };
        board_nand_scan(&nd);
        snprintf(out, cap, "@OK perf parts 2/5 mem=%lu/%luKB stk=%lu/%luKB st=%d/%d(%dk) nd=%lu/%luKB",
                 (unsigned long)mem.free_kb, (unsigned long)mem.total_kb,
                 (unsigned long)hw.stock_free_kb, (unsigned long)hw.stock_min_kb,
                 su, su + sf, sk, (unsigned long)nd.free_kb, (unsigned long)nd.total_kb);
    } else if (line_i == 3) {
        bool usb = false, chg = false;
        int bat = board_battery(&usb, &chg);
        uint32_t m = 0;
        static const struct { uint32_t bit; const char *name; } S[] = {
            { FIG_HW_TOUCH, "tch" }, { FIG_HW_TOP_BUTTON, "top" }, { FIG_HW_BOTTOM_BUTTON, "bot" },
            { FIG_HW_KNOB, "knb" }, { FIG_HW_IMU, "imu" }, { FIG_HW_SPEAKER, "spk" },
            { FIG_HW_MIC, "mic" }, { FIG_HW_BATTERY, "bat" }, { FIG_HW_HEART, "hr" },
            { FIG_HW_GPS, "gps" }, { FIG_HW_HEALTH, "hlth" }, { FIG_HW_PHONE, "ble" },
            { FIG_HW_VIBRATE, "vib" },
        };
        char sn[56] = "";
        int pos = 0;
        for (int i = 0; i < (int)(sizeof S / sizeof S[0]); i++) {
            if (fig_has(S[i].bit)) {
                m |= S[i].bit;
                pos += snprintf(sn + pos, sizeof sn - pos, "%s%s", pos ? "," : "", S[i].name);
            }
        }
        snprintf(out, cap, "@OK perf parts 3/5 bat=%d%%_%s has=0x%lx %s",
                 bat, chg ? "chg" : usb ? "usb" : "bat", (unsigned long)m, sn[0] ? sn : "-");
    } else {
        extern int fig__apps_list(const char **ids, bool *wasm, int cap);
        const char *ids[48];
        bool wm[48];
        int n = fig__apps_list(ids, wm, 48);
        int bi = 0, ins = 0, pos = 0;
        char wlist[68] = "";
        for (int i = 0; i < n; i++) {
            if (wm[i]) {
                ins++;
                if (pos < (int)sizeof wlist - 2)
                    pos += snprintf(wlist + pos, sizeof wlist - pos, "%s%s", pos ? "," : "", ids[i] ? ids[i] : "?");
            } else {
                bi++;
            }
        }
        snprintf(out, cap, "@OK perf parts 4/5 apps=%d+%d %s", bi, ins, wlist[0] ? wlist : "-");
    }
    out[cap - 1] = 0;
}

static void apply_req(void)
{
    int64_t now_us = esp_timer_get_time();
    if (!ensure()) {
        if (P) snprintf(P->resp, LINE_CAP, "@ERR perf: no memory");
        req_pending = false;
        return;
    }
    switch (req_op) {
    case REQ_START:
        state_start(now_us);
        snprintf(P->resp, LINE_CAP, "@OK perf 0/0 started");
        break;
    case REQ_STOP:
        if (P->recording) {
            take(P);
            P->stop_us = now_us; P->recording = false;
        }
        fig__perf_on = false;
        build_perf_lines(now_us);
        snprintf(P->resp, LINE_CAP, "@OK perf 0/%d stopped frm=%lu", P->nlines, (unsigned long)P->total_frames);
        break;
    case REQ_RESET:
        state_reset();
        snprintf(P->resp, LINE_CAP, "@OK perf 0/0 reset");
        break;
    case REQ_PERF_LINE: {
        int line = req_arg;
        if (line == 0 || P->nlines == 0) build_perf_lines(now_us);
        if (line < 0 || line >= P->nlines) snprintf(P->resp, LINE_CAP, "@ERR perf range");
        else snprintf(P->resp, LINE_CAP, "%s", P->lines[line]);
        break;
    }
    case REQ_PARTS_LINE:
        if (req_arg < 0 || req_arg >= 5) snprintf(P->resp, LINE_CAP, "@ERR perf parts range");
        else format_parts_line(req_arg, P->resp, LINE_CAP);
        break;
    case REQ_PARTS_ALL:
        for (int i = 0; i < 5; i++) {
            format_parts_line(i, P->lines[i], LINE_CAP);
        }
        P->nlines = 5;
        snprintf(P->resp, LINE_CAP, "%s", P->lines[0]);
        break;
    }
    req_pending = false;
}

/// Line i of the last report (NULL: there is none): sys-test.
const char *fig__perf_line(int i) { return P && i >= 0 && i < P->nlines ? P->lines[i] : NULL; }

void fig__perf_poll(void)
{
    if (req_pending) apply_req();
}

static void cmd_perf(const char *a, const char *rest)
{
    if (!ensure()) { printf("@ERR perf: no memory\n"); return; }
    parts_all = false;
    while (a && *a == ' ') a++;
    while (rest && *rest == ' ') rest++;
    if (a && !strcmp(a, "start")) req_op = REQ_START;
    else if (a && !strcmp(a, "stop")) req_op = REQ_STOP;
    else if (a && !strcmp(a, "reset")) req_op = REQ_RESET;
    else if (a && (!strcmp(a, "parts") || !strncmp(a, "parts ", 6))) {
        const char *sub = (rest && rest[0]) ? rest : (!strncmp(a, "parts ", 6) ? a + 6 : "");
        while (*sub == ' ') sub++;
        if (sub[0]) { req_op = REQ_PARTS_LINE; req_arg = atoi(sub); }
        else { req_op = REQ_PARTS_ALL; parts_all = true; }
    } else {
        req_op = REQ_PERF_LINE;
        req_arg = a && a[0] ? atoi(a) : 0;
    }

    extern bool fig__on_loop(void);
    // (no task at all: the CMF Watch Pro 2 handles a line between its tasks, all of them on one thread, so nothing else is in here)
    if (!loop_active || fig__on_loop() || !xTaskGetCurrentTaskHandle()) {
        req_pending = true;
        apply_req();
    } else {
        req_pending = true;
        for (int i = 0; i < 40 && req_pending; i++) vTaskDelay(pdMS_TO_TICKS(5));
        if (req_pending) {
            // loop is stopped or paused for a long time; answer without blocking the console
            apply_req();
        }
    }

    if (parts_all && P->resp[0] == '@') {
        for (int i = 0; i < 5; i++) printf("%s\n", P->lines[i]);
    } else {
        printf("%s\n", P->resp);
    }
}

void fig__perf_init(void)
{
    fig_console_add("perf", cmd_perf);
}
