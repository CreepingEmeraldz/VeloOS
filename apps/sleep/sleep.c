// Sleep: last night's sleep summary from the watch's ux2sys 0x16 record (fig_health_sleep).
// Displays asleep duration, time-in-bed window, sleep efficiency, a Wear OS-style Hypnogram timeline graph,
// awakenings / longest deep stretch details, and Deep / Light / REM / Awake stage breakdown cards.
// Under HOST simulator builds when health hardware is absent, falls back to a clearly-labeled multi-cycle sample night.
#include "sleep.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/board.h"
#include "esp_heap_caps.h"
#include "fig_list.h"
#include "figos.h"

#define MAXROWS 14

enum { K_SUB, K_CARD, K_NOTE, K_GRAPH, K_STAGE };

static const uint32_t STAGE_RGB[4] = {
    0xFFA07Au,   // 0 Awake
    0x78D2FFu,   // 1 REM
    0x9BA5FFu,   // 2 Light
    0x7C5CFAu,   // 3 Deep
};

typedef struct {
    fig_list_t L;
    int kind[MAXROWS];
    char title[MAXROWS][48];
    char value[MAXROWS][64];
    int icon[MAXROWS];
    uint32_t dot_rgb[MAXROWS];
    char axis_l[12], axis_r[12];
    int n;
    fig_sleep_t sl;
    uint32_t stage_total_s;
    bool sample;
} sleep_ui_t;

static sleep_ui_t *S;

static void fmt_dur(char *out, size_t cap, uint32_t sec)
{
    uint32_t m = (sec + 30) / 60;
    uint32_t h = m / 60;
    m %= 60;
    if (h > 0) snprintf(out, cap, "%luh %02lum", (unsigned long)h, (unsigned long)m);
    else snprintf(out, cap, "%lum", (unsigned long)m);
}

static void fmt_hhmm(char *out, size_t cap, time_t t)
{
    struct tm tm_buf;
    struct tm *tm = localtime_r(&t, &tm_buf);
    if (!tm) { snprintf(out, cap, "--:--"); return; }
    snprintf(out, cap, "%02d:%02d", tm->tm_hour, tm->tm_min);
}

static void add_row(int kind, const char *title, const char *value, int icon, uint32_t dot_rgb)
{
    if (!S || S->n >= MAXROWS) return;
    int i = S->n++;
    S->kind[i] = kind;
    S->icon[i] = icon;
    S->dot_rgb[i] = dot_rgb;
    snprintf(S->title[i], sizeof S->title[i], "%s", title ? title : "");
    snprintf(S->value[i], sizeof S->value[i], "%s", value ? value : "");
}

static void draw_graph(const sleep_ui_t *u, const fig_xf_t *f, float a, float w, float h, float r)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);

    // 4 lanes: top row Awake (0), REM (1), Light (2), Deep (3).
    static const char *const LBL[4] = { "Aw", "RM", "Lt", "Dp" };
    const float gx = 64.0f;
    const float gw = w - gx - 20.0f;
    const float top = 18.0f;
    const float row_h = 28.0f;
    const float bar_h = 18.0f;
    const float bar_off = (row_h - bar_h) * 0.5f;

    for (int lane = 0; lane < 4; lane++) {
        float ly = top + lane * row_h;
        fig_text(&FIG_TYPE_LABEL_SMALL, LBL[lane], f, 18.0f, ly + 5.0f, th->onSurfaceVariant, a * 0.9f);
        fig_rrect(f, gx, ly + bar_off, gw, bar_h, 5.0f, fig_hex(0x20272Cu), a * 0.85f);
    }

    uint32_t total = u->stage_total_s;
    if (total > 0) {
        int nst = u->sl.n < FIG_SLEEP_STAGES ? u->sl.n : FIG_SLEEP_STAGES;
        uint32_t acc = 0;
        for (int i = 0; i < nst; i++) {
            uint32_t sec = u->sl.stage[i].seconds <= 86400u ? u->sl.stage[i].seconds : 0;
            if (!sec) continue;
            uint8_t lane = u->sl.stage[i].kind & 3;
            float x0 = gx + (float)acc / (float)total * gw;
            float x1 = gx + (float)(acc + sec) / (float)total * gw;
            float bw = x1 - x0;
            if (bw < 3.0f) bw = 3.0f;
            if (x0 + bw > gx + gw) bw = gx + gw - x0;
            if (bw > 0.0f) {
                float by = top + lane * row_h + bar_off;
                fig_rrect(f, x0, by, bw, bar_h, 4.0f, fig_hex(STAGE_RGB[lane]), a);
            }
            acc += sec;
        }
    }

    // Bottom time axis labels
    float ay = top + 4 * row_h + 10.0f;
    fig_text(&FIG_TYPE_LABEL_SMALL, u->axis_l, f, gx, ay, th->onSurfaceVariant, a);
    const fig_text_layer_t *rl = fig_text_layer(&FIG_TYPE_LABEL_SMALL, u->axis_r, 80, 1, FIG_TEXT_RIGHT);
    float rx = rl ? gx + gw - rl->box_w : gx + gw - 44.0f;
    fig_text(&FIG_TYPE_LABEL_SMALL, u->axis_r, f, rx, ay, th->onSurfaceVariant, a);
}

static void item_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)pressed;
    sleep_ui_t *u = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, u->sample ? "Sleep \xC2\xB7 Sample" : "Sleep", w / 2, 32); return; }
    if (u->kind[i] == K_SUB) { fig_list_subheader(f, a, u->title[i], 28, 32); return; }
    if (u->kind[i] == K_NOTE) {
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, u->title[i], w - 48, 4, FIG_TEXT_CENTER),
                  f, 24, 24, th->onSurfaceVariant, a);
        return;
    }
    if (u->kind[i] == K_GRAPH) {
        draw_graph(u, f, a, w, h, r);
        return;
    }
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    float tx = 28;
    if (u->kind[i] == K_STAGE) {
        fig_circle(f, 38, h / 2, 8, fig_hex(u->dot_rgb[i]), a);
        tx = 62;
    } else if (u->icon[i] >= 0) {
        fig_icon(f, u->icon[i], 44, h / 2, FIG_ICON_SIZE_M, th->primary, a);
        tx = 78;
    }
    fig_text(&FIG_TYPE_TITLE_MEDIUM, u->title[i], f, tx, 20, th->onSurface, a);
    fig_text(&FIG_TYPE_BODY_MEDIUM, u->value[i], f, tx, 58, th->onSurfaceVariant, a);
}

static void load_sleep(void)
{
    if (!S) return;
    memset(&S->sl, 0, sizeof S->sl);
    S->sample = false;
    int rc = fig_health_sleep(&SLEEP_APP, &S->sl);
#ifdef HOST
    if (rc == FIG_ERR_UNSUPPORTED || (rc == FIG_OK && !S->sl.valid)) {
        // Multi-cycle preview night (~7h 24m) on host simulator when no sleep record is injected.
        static const struct { uint8_t kind; uint16_t min; } SAMPLE[] = {
            { 2, 24 }, { 3, 42 }, { 2, 34 }, { 1, 20 }, { 0, 6 },
            { 2, 30 }, { 3, 38 }, { 2, 32 }, { 1, 28 }, { 2, 28 },
            { 0, 8 },  { 2, 36 }, { 1, 34 }, { 2, 24 },
        };
        const int ns = (int)(sizeof SAMPLE / sizeof SAMPLE[0]);
        uint32_t total = 0;
        for (int i = 0; i < ns && i < FIG_SLEEP_STAGES; i++) {
            S->sl.stage[i].kind = SAMPLE[i].kind;
            S->sl.stage[i].seconds = (uint32_t)SAMPLE[i].min * 60u;
            total += S->sl.stage[i].seconds;
        }
        S->sample = true;
        S->sl.valid = true;
        S->sl.n = ns < FIG_SLEEP_STAGES ? ns : FIG_SLEEP_STAGES;
        S->sl.end = (time_t)1700000000;
        S->sl.start = S->sl.end - (time_t)total;
    }
#else
    (void)rc;
#endif
}

static void rebuild(void)
{
    if (!S) return;
    S->n = 1;
    S->stage_total_s = 0;
    if (!S->sl.valid || S->sl.end <= S->sl.start) {
        add_row(K_NOTE, "No sleep data yet", NULL, -1, 0);
        add_row(K_NOTE, "Wear the watch overnight to record sleep stages.", NULL, -1, 0);
    } else {
        uint32_t bed_s = (uint32_t)(S->sl.end - S->sl.start);
        if (bed_s > 86400u) bed_s = 86400u;
        uint32_t by_kind[4] = { 0, 0, 0, 0 };
        uint32_t stage_sum = 0;
        uint32_t awakenings = 0;
        uint32_t cur_deep = 0, longest_deep = 0;
        bool in_awake = false;
        int nst = S->sl.n < FIG_SLEEP_STAGES ? S->sl.n : FIG_SLEEP_STAGES;
        for (int i = 0; i < nst; i++) {
            uint8_t k = S->sl.stage[i].kind & 3;
            uint32_t sec = S->sl.stage[i].seconds <= 86400u ? S->sl.stage[i].seconds : 0;
            if (!sec) continue;
            by_kind[k] += sec;
            stage_sum += sec;
            if (k == 0) {
                if (!in_awake) { awakenings++; in_awake = true; }
            } else {
                in_awake = false;
            }
            if (k == 3) {
                cur_deep += sec;
                if (cur_deep > longest_deep) longest_deep = cur_deep;
            } else {
                cur_deep = 0;
            }
        }
        S->stage_total_s = stage_sum;
        uint32_t denom = stage_sum > 0 ? stage_sum : (bed_s > 0 ? bed_s : 1);
        uint32_t asleep_s = stage_sum > 0 ? (by_kind[1] + by_kind[2] + by_kind[3]) : bed_s;
        uint32_t eff_pct = (uint32_t)((asleep_s * 100u + denom / 2) / denom);
        if (eff_pct > 100u) eff_pct = 100u;

        char dur[24], t0[12], t1[12], win[64];
        fmt_dur(dur, sizeof dur, asleep_s);
        fmt_hhmm(t0, sizeof t0, S->sl.start);
        fmt_hhmm(t1, sizeof t1, S->sl.end);
        snprintf(S->axis_l, sizeof S->axis_l, "%s", t0);
        snprintf(S->axis_r, sizeof S->axis_r, "%s", t1);
        snprintf(win, sizeof win, "%s\xE2\x80\x93%s \xC2\xB7 %lu%%", t0, t1, (unsigned long)eff_pct);
        add_row(K_CARD, dur, win, FIG_ICON_CLEAR_NIGHT, 0);

        if (stage_sum > 0) {
            add_row(K_SUB, "Timeline", NULL, -1, 0);
            add_row(K_GRAPH, "", "", -1, 0);
        }

        add_row(K_SUB, "Details", NULL, -1, 0);
        char bed_dur[24], det[64], deep_dur[24];
        fmt_dur(bed_dur, sizeof bed_dur, bed_s);
        snprintf(det, sizeof det, "%s \xC2\xB7 %lu awake", bed_dur, (unsigned long)awakenings);
        add_row(K_CARD, "Time in bed", det, FIG_ICON_SCHEDULE, 0);
        fmt_dur(deep_dur, sizeof deep_dur, longest_deep);
        add_row(K_CARD, "Longest deep", longest_deep > 0 ? deep_dur : "None", FIG_ICON_HEART, 0);

        add_row(K_SUB, "Stages", NULL, -1, 0);
        static const struct { const char *name; uint8_t kind; } ORDER[4] = {
            { "Deep",  3 },
            { "Light", 2 },
            { "REM",   1 },
            { "Awake", 0 },
        };
        for (int i = 0; i < 4; i++) {
            uint8_t k = ORDER[i].kind;
            uint32_t sec = by_kind[k];
            uint32_t pct = (uint32_t)((sec * 100u + denom / 2) / denom);
            char d[24], val[48];
            fmt_dur(d, sizeof d, sec);
            snprintf(val, sizeof val, "%s \xC2\xB7 %lu%%", d, (unsigned long)pct);
            add_row(K_STAGE, ORDER[i].name, val, -1, STAGE_RGB[k]);
        }
    }

    S->L.n = S->n;
    S->L.draw = item_draw;
    S->L.ctx = S;
    S->L.h[0] = FIG_LIST_HEADER_H;
    S->L.w[0] = FIG_LIST_HEADER_W;
    S->L.r0[0] = 0;
    for (int i = 1; i < S->n; i++) {
        S->L.w[i] = S->kind[i] == K_NOTE ? 340 : FIG_ROW_W;
        S->L.r0[i] = S->kind[i] == K_GRAPH ? 28 : (S->kind[i] == K_CARD || S->kind[i] == K_STAGE) ? FIG_RADIUS_L : 0;
        S->L.h[i] = S->kind[i] == K_SUB ? 72 : S->kind[i] == K_NOTE ? 112 : S->kind[i] == K_GRAPH ? 176 : 104;
    }
    fig_list_reset(&S->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void sleep_enter(void)
{
    if (!S) S = heap_caps_calloc(1, sizeof *S, MALLOC_CAP_SPIRAM);
    if (!S) return;
    load_sleep();
    rebuild();
}

static void sleep_step(float dt) { if (S) fig_list_step(&S->L, dt); }
static void sleep_draw(const fig_xf_t *f, float a) { if (S) fig_list_draw(&S->L, f, a); }
static bool sleep_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return S && fig_list_drag(&S->L, p, axis, dy);
}

static const fig_screen_t MAIN = {
    .name = "sleep",
    .app = &SLEEP_APP,
    .time = true,
    .enter = sleep_enter,
    .step = sleep_step,
    .draw = sleep_draw,
    .drag = sleep_drag,
};

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }

// ----- Wear OS Live Tile (0 B .bss, y=110..340) -----
static void fill_sample_sleep(fig_sleep_t *sl)
{
#ifdef HOST
    static const struct { uint8_t kind; uint16_t min; } SAMPLE[] = {
        { 2, 24 }, { 3, 42 }, { 2, 34 }, { 1, 20 }, { 0, 6 },
        { 2, 30 }, { 3, 38 }, { 2, 32 }, { 1, 28 }, { 2, 28 },
        { 0, 8 },  { 2, 36 }, { 1, 34 }, { 2, 24 },
    };
    const int ns = (int)(sizeof SAMPLE / sizeof SAMPLE[0]);
    uint32_t total = 0;
    memset(sl, 0, sizeof *sl);
    for (int i = 0; i < ns && i < FIG_SLEEP_STAGES; i++) {
        sl->stage[i].kind = SAMPLE[i].kind;
        sl->stage[i].seconds = (uint32_t)SAMPLE[i].min * 60u;
        total += sl->stage[i].seconds;
    }
    sl->valid = true;
    sl->n = ns < FIG_SLEEP_STAGES ? ns : FIG_SLEEP_STAGES;
    sl->end = (time_t)1700000000;
    sl->start = sl->end - (time_t)total;
#else
    (void)sl;
#endif
}

static void sleep_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_sleep_t sl;
    memset(&sl, 0, sizeof sl);
    if (!fig_has(FIG_HW_HEALTH) || !board_health(NULL, &sl) || !sl.valid) {
        fill_sample_sleep(&sl);
    }
    if (!sl.valid || sl.end <= sl.start) {
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "No sleep recorded yet", f, FIG_REF_C, 224.0f, th->onSurfaceVariant, a);
        return;
    }
    uint32_t by_kind[4] = { 0, 0, 0, 0 };
    uint32_t stage_sum = 0;
    int nst = sl.n < FIG_SLEEP_STAGES ? sl.n : FIG_SLEEP_STAGES;
    for (int i = 0; i < nst; i++) {
        uint8_t k = sl.stage[i].kind & 3;
        uint32_t sec = sl.stage[i].seconds <= 86400u ? sl.stage[i].seconds : 0;
        by_kind[k] += sec;
        stage_sum += sec;
    }
    uint32_t bed_s = (uint32_t)(sl.end - sl.start);
    if (bed_s > 86400u) bed_s = 86400u;
    uint32_t denom = stage_sum > 0 ? stage_sum : (bed_s > 0 ? bed_s : 1);
    uint32_t asleep_s = stage_sum > 0 ? (by_kind[1] + by_kind[2] + by_kind[3]) : bed_s;
    uint32_t eff = (uint32_t)((asleep_s * 100u + denom / 2) / denom);
    if (eff > 100u) eff = 100u;

    char dur[24], sub[40];
    fmt_dur(dur, sizeof dur, asleep_s);
    snprintf(sub, sizeof sub, "%lu%% efficiency", (unsigned long)eff);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, dur, f, FIG_REF_C, 158.0f, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, sub, f, FIG_REF_C, 208.0f, th->onSurfaceVariant, a);

    // Compact stage breakdown card (y=232..320)
    fig_rrect(f, 68.0f, 232.0f, 330.0f, 88.0f, 24.0f, th->surfaceContainer, a);
    const float bx = 88.0f, bw = 290.0f, by = 250.0f, bh = 18.0f;
    static const uint8_t ORDER[4] = { 3, 2, 1, 0 }; // Deep, Light, REM, Awake
    static const char *const TAG[4] = { "Dp", "Lt", "RM", "Aw" };
    float cx = bx;
    for (int i = 0; i < 4; i++) {
        uint8_t k = ORDER[i];
        if (!by_kind[k]) continue;
        float sw = bw * ((float)by_kind[k] / (float)denom);
        if (i == 3 || cx + sw > bx + bw) sw = (bx + bw) - cx;
        if (sw >= 2.0f) fig_rrect(f, cx, by, sw, bh, 6.0f, fig_hex(STAGE_RGB[k]), a);
        cx += sw;
    }
    for (int i = 0; i < 4; i++) {
        uint8_t k = ORDER[i];
        float lx = 96.0f + i * 74.0f;
        fig_circle(f, lx, 294.0f, 5.5f, fig_hex(STAGE_RGB[k]), a);
        fig_text(&FIG_TYPE_LABEL_SMALL, TAG[i], f, lx + 10.0f, 282.0f, th->onSurfaceVariant, a);
    }
}

static const char *sleep_tile_button(int *icon)
{
    if (icon) *icon = FIG_ICON_CLEAR_NIGHT;
    return "Details";
}

static const fig_tile_t SLEEP_TILE = {
    .title = "Sleep",
    .draw = sleep_tile_draw,
    .button = sleep_tile_button,
};

const fig_app_t SLEEP_APP = {
    .id = "sleep",
    .name = "Sleep",
    .icon = FIG_ICON_CLEAR_NIGHT,
    .seed = 0x8858F8,
    .on_open = on_open,
    .tile = &SLEEP_TILE,
};
