// Sleep: last night's sleep summary from the watch's ux2sys 0x16 record (fig_health_sleep).
// Displays total duration, start/end window, and Deep / Light / REM / Awake breakdown in Wear OS dark cards,
// with a clean "No sleep data yet" fallback when no night is recorded.
// Under HOST simulator builds when health hardware is absent, falls back to a clearly-labeled sample night.
#include "sleep.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "fig_list.h"
#include "figos.h"

#define MAXROWS 10

enum { K_SUB, K_CARD, K_NOTE };

typedef struct {
    fig_list_t L;
    int kind[MAXROWS];
    char title[MAXROWS][48];
    char value[MAXROWS][64];
    int icon[MAXROWS];
    int n;
    fig_sleep_t sl;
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

static void add_row(int kind, const char *title, const char *value, int icon)
{
    if (!S || S->n >= MAXROWS) return;
    int i = S->n++;
    S->kind[i] = kind;
    S->icon[i] = icon;
    snprintf(S->title[i], sizeof S->title[i], "%s", title ? title : "");
    snprintf(S->value[i], sizeof S->value[i], "%s", value ? value : "");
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
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    float tx = 28;
    if (u->icon[i] >= 0) {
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
        // Preview sample on host simulator when no sleep record is injected.
        S->sample = true;
        S->sl.valid = true;
        S->sl.start = (time_t)(1700000000 - 26640);
        S->sl.end = (time_t)1700000000;
        S->sl.n = 4;
        S->sl.stage[0].kind = 0; S->sl.stage[0].seconds = 1080;    // 18m awake
        S->sl.stage[1].kind = 1; S->sl.stage[1].seconds = 5400;    // 1h 30m REM
        S->sl.stage[2].kind = 2; S->sl.stage[2].seconds = 14040;   // 3h 54m light
        S->sl.stage[3].kind = 3; S->sl.stage[3].seconds = 6120;    // 1h 42m deep
    }
#else
    (void)rc;
#endif
}

static void rebuild(void)
{
    if (!S) return;
    S->n = 1;
    if (!S->sl.valid || S->sl.end <= S->sl.start) {
        add_row(K_NOTE, "No sleep data yet", NULL, -1);
        add_row(K_NOTE, "Wear the watch overnight to record sleep stages.", NULL, -1);
    } else {
        uint32_t total_s = (uint32_t)(S->sl.end - S->sl.start);
        uint32_t by_kind[4] = { 0, 0, 0, 0 };
        uint32_t stage_sum = 0;
        int nst = S->sl.n < FIG_SLEEP_STAGES ? S->sl.n : FIG_SLEEP_STAGES;
        for (int i = 0; i < nst; i++) {
            uint8_t k = S->sl.stage[i].kind & 3;
            uint32_t sec = S->sl.stage[i].seconds <= 86400u ? S->sl.stage[i].seconds : 0;
            by_kind[k] += sec;
            stage_sum += sec;
        }
        uint32_t denom = stage_sum > 0 ? stage_sum : (total_s > 0 ? total_s : 1);

        char dur[24], t0[12], t1[12], win[48];
        fmt_dur(dur, sizeof dur, total_s);
        fmt_hhmm(t0, sizeof t0, S->sl.start);
        fmt_hhmm(t1, sizeof t1, S->sl.end);
        snprintf(win, sizeof win, "%s \xE2\x80\x93 %s", t0, t1);
        add_row(K_CARD, dur, win, FIG_ICON_CLEAR_NIGHT);

        add_row(K_SUB, "Stages", NULL, -1);
        static const struct { const char *name; uint8_t kind; } ORDER[4] = {
            { "Deep",  3 },
            { "Light", 2 },
            { "REM",   1 },
            { "Awake", 0 },
        };
        for (int i = 0; i < 4; i++) {
            uint32_t sec = by_kind[ORDER[i].kind];
            uint32_t pct = (uint32_t)((sec * 100u + denom / 2) / denom);
            char d[24], val[48];
            fmt_dur(d, sizeof d, sec);
            snprintf(val, sizeof val, "%s \xC2\xB7 %lu%%", d, (unsigned long)pct);
            add_row(K_CARD, ORDER[i].name, val, -1);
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
        S->L.r0[i] = S->kind[i] == K_CARD ? FIG_RADIUS_L : 0;
        S->L.h[i] = S->kind[i] == K_SUB ? 80 : S->kind[i] == K_NOTE ? 112 : 108;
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

const fig_app_t SLEEP_APP = {
    .id = "sleep",
    .name = "Sleep",
    .icon = FIG_ICON_CLEAR_NIGHT,
    .seed = 0x8858F8,
    .on_open = on_open,
};
