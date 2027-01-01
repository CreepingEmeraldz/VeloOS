// Calendar: the month, and under it what the phone's calendar has, day by day (core/companion.h, R1E). A swipe across the
// month turns to the next or the last one; a tap on a day starts the list there. The last answer is kept on the watch, so
// it opens at once and without the phone; it is asked for again when the app opens and, with the screen on, every half hour
// (for the tile and the face's next event).
#include "calendar.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"

#define C FIG_REF_C
#define DAYS 35                          // asked of the phone
#define KEPT 32                          // what one key of the store holds (3,968 bytes)
#define ASK_S 1800.0
#define GRID_TOP 96.0f                   // in its row: the name of the month, then the days' letters, then the weeks
#define CELL_W 52.0f
#define CELL_H 46.0f

enum { R_MONTH, R_DAY, R_EVENT, R_NOTE };
typedef struct { int8_t kind, ev; int32_t day; } row_t;
typedef struct {
    fig_list_t L;
    row_t row[FIG_LIST_MAX];
    uint32_t v;
    int off;                             // the month shown, from this one
    int32_t sel, today;                  // days since 1970, local
    int minute, open;                    // the page's event
    float slide;                         // the month's, px, while a finger turns it
    bool turning;
    float downX, downY;
    fig_xf_t mf;                         // where the month was drawn last (a tap finds its day through it)
} ui_t;
static ui_t *U;
static struct { int32_t n; cp_event_t e[CP_EVENTS_MAX]; } *K;       // what the phone said last
static uint32_t ver = 1, seen;
static double askAt;
static int next = -1;                    // the next event with a time (or the one that is on)
static int nextMin = -1;
static const fig_screen_t MAIN, PAGE;

static const char *const MONTH[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
static const char *const DAY[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };

// ----- dates: a day is its number since 1970-01-01 (a Thursday), as the watch's own clock has it -----

static int32_t days_of(int y, int m, int d)              // m 1…12 (H. Hinnant's days_from_civil)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static int weekday(int32_t d) { return (int)((d + 4) % 7); }        // 0 Sunday
static int32_t day_at(uint32_t t, struct tm *out)
{
    time_t x = t;
    struct tm m;
    localtime_r(&x, &m);
    if (out) *out = m;
    return days_of(m.tm_year + 1900, m.tm_mon + 1, m.tm_mday);
}
static bool now_known(uint32_t *t) { time_t x = time(NULL); *t = (uint32_t)x; return x >= FIG_CLOCK_MIN; }
static int month_days(int y, int m) { return (int)((m == 12 ? days_of(y + 1, 1, 1) : days_of(y, m + 1, 1)) - days_of(y, m, 1)); }
/// The month off months from today's.
static void month_of(int off, int *y, int *m)
{
    uint32_t t;
    struct tm x;
    now_known(&t);
    day_at(t, &x);
    int k = (x.tm_year + 1900) * 12 + x.tm_mon + off;
    *y = k / 12; *m = k % 12 + 1;
}
static int weeks(int off) { int y, m; month_of(off, &y, &m); return (weekday(days_of(y, m, 1)) + month_days(y, m) + 6) / 7; }
/// An event's days, first to last (one that ends at midnight ends the day before).
static void span(const cp_event_t *e, int32_t *a, int32_t *b) { *a = day_at(e->start, NULL); *b = day_at(e->end > e->start ? e->end - 1 : e->start, NULL); }

// ----- words -----

static void clock_words(uint32_t t, char *o, size_t n) { struct tm m; day_at(t, &m); fig__clock_hm(&m, o, n, true); }
static void when_words(const cp_event_t *e, int32_t day, char *o, size_t n)
{
    int32_t a, b;
    char s[16], z[16];
    span(e, &a, &b);
    clock_words(e->start, s, sizeof s); clock_words(e->end, z, sizeof z);
    if (e->all_day || (a < day && b > day)) snprintf(o, n, "All day");
    else if (a < day) snprintf(o, n, "Until %s", z);
    else if (b > day) snprintf(o, n, "From %s", s);
    else if (e->end <= e->start) snprintf(o, n, "%s", s);
    else snprintf(o, n, "%s \xE2\x80\x93 %s", s, z);
}
static void day_words(int32_t d, int32_t today, char *o, size_t n)
{
    time_t t = (time_t)d * 86400;
    struct tm m;
    gmtime_r(&t, &m);
    if (d == today) snprintf(o, n, "Today");
    else if (d == today + 1) snprintf(o, n, "Tomorrow");
    else snprintf(o, n, "%s, %d %.3s", DAY[weekday(d)], m.tm_mday, MONTH[m.tm_mon]);
}
static const char *title_of(const cp_event_t *e) { return e->title[0] ? e->title : "No title"; }
/// Its calendar's colour: one of the OS's eight schemes.
static fig_color_t hue(const cp_event_t *e)
{
    static const uint32_t SEED[8] = { 0x9BC2E5, 0xFACD35, 0x8AD7A7, 0xFFB0CF, 0xFA674F, 0xD97757, 0xF3AE07, 0xE52B3F };
    return fig_theme_for_seed(SEED[e->hue & 7])->primary;
}

// ----- the events -----

static void find_next(void)
{
    uint32_t t;
    int was = next;
    next = -1;
    if (K && now_known(&t))
        for (int i = 0; i < K->n; i++)
            if (!K->e[i].all_day && K->e[i].end > t && (next < 0 || K->e[i].start < K->e[next].start)) next = i;
    if (was != next || next >= 0) fig_comp_changed("calendar.next");
}
static void take(void)
{
    uint32_t v;
    int n;
    if (cp_events(NULL, &n, &v) != CP_DONE || v == seen || !K) return;
    seen = v;
    K->n = 0;
    for (int i = 0; i < n && K->n < CP_EVENTS_MAX; i++) if (cp_event(i, &K->e[K->n])) K->n++;
    ver++;
    find_next();
    int keep = K->n < KEPT ? K->n : KEPT;
    fig_store_txn_t *x = fig_store_begin(&CALENDAR_APP);
    if (!x) return;
    fig_store_txn_put(x, "ev", K->e, keep * (int)sizeof K->e[0]);
    fig_store_commit(x);                 // (not kept: the phone has them)
}
static void ask(void) { if (cp_on()) { cp_events_ask(DAYS); askAt = fig_now() + ASK_S; } }

// ----- the list -----

static void month_draw(const fig_xf_t *f, float a, float w, int off)
{
    const fig_theme_t *th = fig_theme();
    int y, m;
    char s[32];
    month_of(off, &y, &m);
    int yn, mn;
    month_of(0, &yn, &mn);
    if (y == yn) snprintf(s, sizeof s, "%s", MONTH[m - 1]); else snprintf(s, sizeof s, "%s %d", MONTH[m - 1], y);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, s, f, w / 2, 26, th->onSurface, a);
    const float x0 = w / 2 - 3 * CELL_W;
    for (int i = 0; i < 7; i++) { char l[2] = { DAY[i][0], 0 }; fig_text_mid(&FIG_TYPE_BODY_EXTRA_SMALL, l, f, x0 + CELL_W * i, 68, th->onSurfaceVariant, a); }
    const int32_t first = days_of(y, m, 1);
    const int lead = weekday(first), n = month_days(y, m);
    uint32_t dots = 0;
    for (int i = 0; K && i < K->n; i++) {
        int32_t p, q;
        span(&K->e[i], &p, &q);
        for (int32_t d = p < first ? first : p; d <= q && d < first + n; d++) dots |= 1u << (d - first);
    }
    for (int d = 0; d < n; d++) {
        const float x = x0 + CELL_W * (float)((lead + d) % 7), cy = GRID_TOP + CELL_H * ((float)((lead + d) / 7) + 0.5f);
        const bool today = first + d == U->today, sel = first + d == U->sel;
        fig_color_t ink = today ? th->onPrimary : sel ? th->onPrimaryContainer : first + d < U->today ? th->onSurfaceVariant : th->onSurface;
        if (today || sel) fig_circle(f, x, cy, 22, today ? th->primary : th->primaryContainer, a);
        if (sel && today) fig_gfx_arc(FIG_X(f, x), FIG_Y(f, cy), 22 * f->k, FIG_STROKE_HAIRLINE * f->k, 0, 2 * FIG_PI, th->onSurface, a);
        snprintf(s, sizeof s, "%d", d + 1);
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, s, f, x, cy - 3, ink, a);
        if (dots >> d & 1) fig_circle(f, x, cy + 15, 2.5f, today ? th->onPrimary : th->primary, a);
    }
}
static bool on_now(const cp_event_t *e) { uint32_t t; return !e->all_day && now_known(&t) && e->start <= t && t < e->end; }
static void event_draw(const fig_xf_t *f, float a, const cp_event_t *e, int32_t day, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    const bool now = on_now(e);
    const fig_color_t ink = now ? th->onPrimaryContainer : th->onSurface, soft = now ? ink : th->onSurfaceVariant;
    char s[96];
    fig_rrect(f, 0, 0, w, h, r, now ? th->primaryContainer : th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, ink, a * FIG_STATE_PRESSED);
    fig_rrect(f, 28, 26, 6, h - 52, 3, hue(e), a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, title_of(e), w - 80, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 50, h / 2 - 18 - l->box_h / 2, ink, a);
    when_words(e, day, s, sizeof s);
    if (e->place[0]) { size_t n = strlen(s); snprintf(s + n, sizeof s - n, " \xC2\xB7 %s", e->place); }
    l = fig_text_layer(&FIG_TYPE_BODY_SMALL, s, w - 80, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 50, h / 2 + 20 - l->box_h / 2, soft, a);
}
static const char *trouble(void)
{
    cp_err_t e = CP_OK;
    cp_state_t s = cp_events(&e, NULL, NULL);
    if (s == CP_FAILED && e == CP_ERR_PERMISSION) return "Allow Calendar in VeloOS on the phone";
    if (K && K->n) return "Nothing more planned";
    if (!cp_on() || (s == CP_FAILED && e == CP_ERR_OFFLINE)) return "Open VeloOS on the phone";
    if (s == CP_WORKING || s == CP_SENDING) return "Asking the phone";
    return s == CP_FAILED ? "The phone didn't answer" : "Nothing planned";
}
static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const row_t *R = &U->row[i];
    char s[48];
    if (R->kind == R_MONTH) {
        const float x = U->slide;
        U->mf = *f;
        if (fabsf(x) < 1) { month_draw(f, a, w, U->off); return; }
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, x, 0 });
        month_draw(&g, a * (1 - fabsf(x) / FIG_REF_W), w, U->off);
        g = fig_xf_in(f, (fig_xf_t){ 1, x + (x > 0 ? -FIG_REF_W : FIG_REF_W), 0 });
        month_draw(&g, a * fabsf(x) / FIG_REF_W, w, U->off + (x > 0 ? -1 : 1));
    } else if (R->kind == R_DAY) { day_words(R->day, U->today, s, sizeof s); fig_list_subheader(f, a, s, 28, h / 2); }
    else if (R->kind == R_NOTE) {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, trouble(), w - 60, 2, FIG_TEXT_CENTER);
        if (l) fig_layer(l, f, w / 2 - l->box_w / 2, h / 2 - l->box_h / 2, fig_theme()->onSurfaceVariant, a);
    } else if (R->ev < K->n) event_draw(f, a, &K->e[R->ev], R->day, w, h, r, pressed);
}
static void add(int kind, int32_t day, int ev)
{
    fig_list_t *L = &U->L;
    if (L->n >= FIG_LIST_MAX) return;
    int i = L->n++;
    U->row[i] = (row_t){ (int8_t)kind, (int8_t)ev, day };
    L->h[i] = (int16_t)(kind == R_MONTH ? GRID_TOP + (float)weeks(U->off) * CELL_H + 8 : kind == R_DAY ? 64 : 104);
    L->w[i] = FIG_ROW_W;
    L->r0[i] = kind == R_EVENT ? FIG_RADIUS_L : 0;
}
static void build(bool top)
{
    uint32_t t;
    struct tm m;
    now_known(&t);
    int32_t today = day_at(t, &m);
    if (today != U->today) { U->today = U->sel = today; U->off = 0; }
    U->v = ver; U->minute = m.tm_min;
    const int was = U->L.n, tall = U->L.h[0];
    U->L.n = 0; U->L.draw = row;
    add(R_MONTH, 0, 0);
    for (int32_t d = U->sel; K && d < today + DAYS; d++) {
        bool named = false;
        for (int i = 0; i < K->n; i++) {
            int32_t p, q;
            span(&K->e[i], &p, &q);
            if (d < p || d > q || (d == today && !K->e[i].all_day && K->e[i].end <= t)) continue;     // (over already)
            if (!named) add(R_DAY, d, 0);
            named = true;
            add(R_EVENT, d, i);
        }
    }
    if (U->L.n == 1) add(R_NOTE, 0, 0);
    if (top || U->L.n != was || U->L.h[0] != tall) fig_list_reset(&U->L, 44, FIG_LIST_PAD_BOTTOM, false);
}
static void enter(void)
{
    if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM);
    if (!U) return;
    U->today = 0;
    build(true);
    ask();
}
static void step(float dt)
{
    if (!U) return;
    uint32_t t;
    struct tm m;
    now_known(&t);
    day_at(t, &m);
    if (U->v != ver || m.tm_min != U->minute) build(false);
    if (!U->turning && U->slide != 0) { U->slide *= expf(-14 * dt); if (fabsf(U->slide) < 1) U->slide = 0; }
    fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->L, f, a); }
static void press(float x, float y, bool d)
{
    if (!U) return;
    if (d) { U->downX = x; U->downY = y; }
    fig_list_press(&U->L, x, y, d && fig_list_hit(&U->L, x, y) > 0);
}
static bool on_month(float x, float y) { return U && fig_list_hit(&U->L, x, y) == 0; }
static bool drag(int p, int axis, float dx, float dy, float v)
{
    if (!U) return false;
    if (p == FIG_DRAG_BEGIN) U->turning = axis == 0 && on_month(U->downX, U->downY);
    if (!U->turning) return fig_list_drag(&U->L, p, axis, dy);
    U->slide = dx;
    if (p != FIG_DRAG_END) return true;
    U->turning = false;
    if (fabsf(dx) > 90 || fabsf(v) > 500) {              // the next one: it goes on from where the finger left it
        const int to = dx > 0 ? -1 : 1;
        U->off += to;
        U->slide = dx + (float)to * FIG_REF_W;
        fig_sfx(FIG_SFX_CLICK);
        if (weeks(U->off) * (int)CELL_H + (int)GRID_TOP + 8 != U->L.h[0]) build(false);
    }
    return true;
}
static void tap(float x, float y)
{
    int i = U ? fig_list_hit(&U->L, x, y) : -1;
    if (i < 0) return;
    if (U->row[i].kind == R_EVENT) { fig_sfx(FIG_SFX_CLICK); U->open = i; fig_nav_push(&PAGE, FIG_ENTER_PUSH); return; }
    if (i) return;
    int yy, mm;
    const float ix = (x - FIG_X(&U->mf, 0)) / U->mf.k, iy = (y - FIG_Y(&U->mf, 0)) / U->mf.k;
    month_of(U->off, &yy, &mm);
    if (iy < GRID_TOP) { if (U->off) { fig_sfx(FIG_SFX_CLICK); U->off = 0; U->sel = U->today; build(false); } return; }     // the name: back to today
    int c = (int)floorf((ix - (FIG_ROW_W / 2 - 3.5f * CELL_W)) / CELL_W), r = (int)((iy - GRID_TOP) / CELL_H);
    int32_t first = days_of(yy, mm, 1);
    int d = r * 7 + c - weekday(first);
    if (c < 0 || c > 6 || d < 0 || d >= month_days(yy, mm)) return;
    fig_sfx(FIG_SFX_CLICK);
    U->sel = first + d;
    build(false);
}
static const fig_screen_t MAIN = { .name = "calendar", .app = &CALENDAR_APP, .time = true, .enter = enter, .step = step, .draw = draw, .press = press,
                                   .tap = tap, .drag = drag, .swipe_claim = on_month };

// ----- one event -----

static void p_draw(const fig_xf_t *f, float a)
{
    if (!U || !K || U->open >= U->L.n || U->row[U->open].ev >= K->n) return;
    const fig_theme_t *th = fig_theme();
    const row_t *R = &U->row[U->open];
    const cp_event_t *e = &K->e[R->ev];
    char s[64];
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_LARGE, title_of(e), 370, 3, FIG_TEXT_CENTER);
    const float hh = l ? l->box_h : 40;
    float y = C - (hh + 12 + 40 + 36 + (e->place[0] ? 44 : 0)) / 2;
    fig_rrect(f, C - 24, y - 28, 48, 6, 3, hue(e), a);
    if (l) fig_layer(l, f, C - l->box_w / 2, y, th->onSurface, a);
    y += hh + 32;
    when_words(e, R->day, s, sizeof s);
    fig__phone_line(&FIG_TYPE_LABEL_MEDIUM, s, f, C, y, 420, th->primary, a);
    y += 38;
    day_words(R->day, U->today, s, sizeof s);
    fig__phone_line(&FIG_TYPE_BODY_MEDIUM, s, f, C, y, 400, th->onSurfaceVariant, a);
    if (e->place[0]) fig__phone_line(&FIG_TYPE_BODY_MEDIUM, e->place, f, C, y + 40, 360, th->onSurfaceVariant, a);
}
static const fig_screen_t PAGE = { .name = "calendar-event", .app = &CALENDAR_APP, .time = true, .draw = p_draw };

// ----- the face and the tile: what comes next -----

static void in_words(const cp_event_t *e, char *o, size_t n)
{
    uint32_t t;
    now_known(&t);
    if (e->start <= t) { snprintf(o, n, "Now"); return; }
    long m = (long)(e->start - t + 59) / 60;
    if (m < 60) snprintf(o, n, "in %ld min", m);
    else {
        int32_t today = day_at(t, NULL), d = day_at(e->start, NULL);
        if (d == today) snprintf(o, n, "in %ld h %ld min", m / 60, m % 60); else day_words(d, today, o, n);
    }
}
static bool comp_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_SCHEDULE;
    snprintf(d->desc, sizeof d->desc, "Next event");
    if (next < 0 || !K || next >= K->n) { d->type = FIG_COMP_EMPTY; snprintf(d->text, sizeof d->text, "None"); d->tint = FIG_TINT_QUIET; return true; }
    char s[16];
    struct tm m;
    day_at(K->e[next].start, &m);
    fig__clock_hm(&m, s, sizeof s, false);
    snprintf(d->text, sizeof d->text, "%.11s", s);
    return true;
}
static const fig_comp_provider_t NEXT = { .id = "calendar.next", .name = "Next event", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = comp_get };
static const fig_comp_provider_t *const COMPS[] = { &NEXT, NULL };
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (next < 0 || !K || next >= K->n) {
        fig_text_mid(&FIG_TYPE_TITLE_LARGE, "Nothing next", f, C, 206, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_BODY_LARGE, (K && K->n) || seen ? "Your calendar is clear" : "Waiting for your phone", f, C, 256, th->onSurfaceVariant, a);
        return;
    }
    const cp_event_t *e = &K->e[next];
    char s[48];
    in_words(e, s, sizeof s);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, s, f, C, 144, th->primary, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_LARGE, title_of(e), 380, 2, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - l->box_w / 2, 218 - l->box_h / 2, th->onSurface, a);
    clock_words(e->start, s, sizeof s);
    if (e->place[0]) { size_t n = strlen(s); snprintf(s + n, sizeof s - n, " \xC2\xB7 %.28s", e->place); }
    fig__phone_line(&FIG_TYPE_BODY_LARGE, s, f, C, 290, 380, th->onSurfaceVariant, a);
}
static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static const char *tile_button(int *icon) { (void)icon; return "Month"; }
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button };

// ----- the app -----

static void on_start(void)
{
    K = heap_caps_calloc(1, sizeof *K, MALLOC_CAP_SPIRAM);
    int n = 0;
    if (K && fig_store_get(&CALENDAR_APP, "ev", K->e, KEPT * (int)sizeof K->e[0], &n) == FIG_OK) K->n = n / (int)sizeof K->e[0];
    find_next();
    askAt = 20;                          // (once the link has come up)
}
static void on_frame(float dt)
{
    (void)dt;
    take();
    if (fig_now() >= askAt) ask();
    int m = (int)(time(NULL) / 60);
    if (m != nextMin) { nextMin = m; find_next(); }
    if (!U || fig_nav_moving() || fig_nav_on_stack(&MAIN)) return;
    heap_caps_free(U);
    U = NULL;
}

// a page with today's number
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(CALENDAR_APP.seed);
    const float r = d / 2;
    char s[4] = "31";
    uint32_t t;
    struct tm m;
    if (now_known(&t)) { day_at(t, &m); snprintf(s, sizeof s, "%d", m.tm_mday); }
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_rrect(f, cx - 0.5f * r, cy - 0.5f * r, r, 1.02f * r, 0.2f * r, th->onPrimary, a);
    fig_rrect(f, cx - 0.5f * r, cy - 0.5f * r, r, 0.26f * r, 0.13f * r, th->tertiary, a);
    fig_circ_text(&FIG_TYPE_NUMERAL_DISPLAY, s, f, cx, cy + 0.16f * r, r * 0.62f / 96, th->primary, a);
}

const fig_app_t CALENDAR_APP = { .id = "calendar", .name = "Calendar", .icon = FIG_ICON_SCHEDULE, .draw_icon = draw_icon, .seed = 0xFFB0CF, .optional = true,
                                 .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .tile = &TILE, .complications = COMPS };
