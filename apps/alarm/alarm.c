// Alarms: as many as a day needs, as Wear OS's clock has them (it takes the place of the Timer app's one alarm).
//   main    every alarm by its time; those that are on stand out; "New" at the end
//   time    the twin wheels: a new alarm's, or a change
//   page    one alarm: on or off, its time, the days it repeats on, its sound, its snooze; "Delete" at the end
//   days    every day, or any of the seven
//   ring    over everything, the screen woken: Stop, Snooze. The first ring is soft and each is louder. Left alone for a
//           minute it snoozes by itself, three times; then it says that it was missed.
// They ring with the screen off (fig_wake_at), whatever Do not disturb says, and are kept through a restart. All of them
// are one key of the store ("all"), a snooze another ("z").
#include "alarm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/sys/charge.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/sys/fig_device.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define C FIG_REF_C
#define ALARMS_MAX 20
#define RING_S 60                        // rings this long, then snoozes by itself
#define EVERY_S 3.0
#define ALONE_MAX 3                      // … this many times
#define LATE_S 300                       // the watch was off or away at its time: this much later it still rings

enum { ON = 1, SILENT = 2 };             // SILENT: it only vibrates
typedef struct { uint8_t h, m, days /* bit 0 Sunday … 6 Saturday; 0: once */, flags, snooze /* minutes */, spare[3]; } alarm_t;
typedef struct { int32_t at; alarm_t a; int32_t alone; } snooze_t;      // at 0: none
// ponytail: one snooze at a time, the last one asked for (the earlier alarm's would ring before it)

static alarm_t A[ALARMS_MAX];
static int nA;
static snooze_t Z;
static time_t nextAt, checked;           // the next ring (0: none); the clock when it was worked out
static int nextI = -1;                   // which alarm it is (-1: the snooze)
static uint32_t ver = 1, clockV, nextV;

static struct { bool on; alarm_t a; double t0, next; int n, alone; } R;     // ringing now
static volatile bool askRing, askSave;   // the console's words, acted on on the frame loop

typedef struct {
    fig_list_t L, P, D;
    int8_t row[ALARMS_MAX + 1];
    int open;                            // the page's alarm
    int hh, mm;
    bool fresh;                          // the wheels set a new one
    fig_wheels_t W;
    char sub[ALARMS_MAX][64];
    uint32_t v;
    int minute;
} ui_t;
static ui_t *U;
static const fig_screen_t MAIN, PICK, PAGE, DAYS, RING;

// ----- words -----

static void hm(const alarm_t *a, char *o, size_t n)
{
    struct tm t = { .tm_hour = a->h, .tm_min = a->m };
    fig__clock_hm(&t, o, n, true);
}
/// "Every day", "Sun\u2013Thu", "Mon, Wed": a run of three or more as its ends, from the week's first day that starts one.
static void days_words(uint8_t d, char *o, size_t n)
{
    static const char *const DAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const LONG[] = { "Sundays", "Mondays", "Tuesdays", "Wednesdays", "Thursdays", "Fridays", "Saturdays" };
    d &= 127;
    if (!d) { snprintf(o, n, "Once"); return; }
    if (d == 127) { snprintf(o, n, "Every day"); return; }
    int first = 0, count = 0;
    for (int i = 0; i < 7; i++) count += d >> i & 1;
    while (!(d >> first & 1) || d >> (first + 6) % 7 & 1) first++;      // a day whose eve is free
    if (count == 1) { snprintf(o, n, "%s", LONG[first]); return; }
    size_t k = 0;
    o[0] = 0;
    for (int i = 0; i < 7; ) {
        int run = 0;
        while (run < 7 - i && d >> (first + i + run) % 7 & 1) run++;
        if (!run) { i++; continue; }
        for (int j = 0; j < run && k < n; j = run > 2 && !j ? run - 1 : j + 1)
            k += (size_t)snprintf(o + k, n - k, "%s%s", j ? run > 2 ? "\xE2\x80\x93" : ", " : k ? ", " : "", DAY[(first + i + j) % 7]);
        i += run;
    }
}
static void in_words(long s, char *o, size_t n)
{
    long m = (s + 59) / 60;
    if (m >= 1440) snprintf(o, n, "in %ld d %ld h", m / 1440, m % 1440 / 60);
    else if (m >= 60 && m % 60) snprintf(o, n, "in %ld h %ld min", m / 60, m % 60);
    else if (m >= 60) snprintf(o, n, "in %ld h", m / 60);
    else snprintf(o, n, "in %ld min", m);
}

// ----- when -----

static bool now_known(time_t *t) { *t = time(NULL); return *t >= FIG_CLOCK_MIN; }
/// When a rings next after t (0: it is off).
static time_t rings_at(const alarm_t *a, time_t t)
{
    if (!(a->flags & ON)) return 0;
    for (int d = 0; d < 8; d++) {
        struct tm x;
        localtime_r(&t, &x);
        x.tm_mday += d; x.tm_hour = a->h; x.tm_min = a->m; x.tm_sec = 0; x.tm_isdst = -1;
        time_t at = mktime(&x);
        if (at > t && (!a->days || a->days >> x.tm_wday & 1)) return at;
    }
    return 0;
}
static void plan(time_t t)
{
    nextAt = Z.at ? (time_t)Z.at : 0; nextI = -1;
    for (int i = 0; i < nA; i++) {
        time_t at = rings_at(&A[i], t);
        if (at && (!nextAt || at < nextAt)) { nextAt = at; nextI = i; }
    }
    checked = t; nextV = ver; clockV = fig__clock_version();
    fig_comp_changed("alarm.next");
}

static int by_time(const void *a, const void *b) { const alarm_t *x = a, *y = b; return x->h * 60 + x->m - y->h * 60 - y->m; }
static void save(void)
{
    ver++;
    fig_store_txn_t *t = fig_store_begin(&ALARM_APP);
    if (!t) return;
    if (nA) fig_store_txn_put(t, "all", A, nA * (int)sizeof A[0]); else fig_store_txn_delete(t, "all");
    fig_store_txn_put(t, "z", &Z, sizeof Z);
    if (fig_store_commit(t) != FIG_OK) fig_confirm_show(false, "Not saved: storage full", &ALARM_APP);
}
/// a goes in by its time; where.
static int insert(alarm_t a)
{
    int i = nA++;
    for (; i > 0 && by_time(&a, &A[i - 1]) < 0; i--) A[i] = A[i - 1];
    A[i] = a;
    return i;
}
static void take_out(int i) { memmove(&A[i], &A[i + 1], (size_t)(--nA - i) * sizeof A[0]); }

// ----- ringing -----

static void open_list(void *ctx);
static void ring(const alarm_t *a, int alone)
{
    R.a = *a; R.on = true; R.alone = alone; R.n = 0; R.t0 = R.next = fig_now();
    ESP_LOGI("alarm", "ringing: %02d:%02d", a->h, a->m);
}
static void ring_stop(void) { R.on = false; }          // (another alarm's snooze still comes)
static void ring_snooze(bool alone)
{
    R.on = false;
    Z = (snooze_t){ .at = (int32_t)(time(NULL) + (R.a.snooze ? R.a.snooze : 10) * 60), .a = R.a, .alone = alone ? R.alone + 1 : 0 };
    save();
}
static void missed(const alarm_t *a)
{
    char s[24];
    hm(a, s, sizeof s);
    fig_notify(&ALARM_APP, "Missed alarm", s, open_list, NULL);
}

extern void fig__wake_now(void);         // the screen on, as a press turns it on (sys/os.c)
static void frame_ring(void)
{
    double t = fig_now();
    if (t >= R.next) {
        static const float GAIN[] = { 0.35f, 0.6f, 0.9f, 1.3f, 1.8f, 2.5f };
        const int n = (int)(sizeof GAIN / sizeof GAIN[0]);
        if (R.a.flags & SILENT) fig__vib_buzz(2); else fig_sfx_gain(FIG_SFX_ALARM, GAIN[R.n < n ? R.n : n - 1]);
        R.n++;
        R.next = t + EVERY_S;
    }
    if (fig_locked()) fig__wake_now();
    else {
        if (fig__charge_on()) fig__charge_end(true);
        if (!fig_nav_on_stack(&RING) && !fig_nav_moving()) fig_nav_push(&RING, FIG_ENTER_RISE);
    }
    if (t - R.t0 < RING_S) return;
    if (R.alone < ALONE_MAX) ring_snooze(true);
    else { ring_stop(); missed(&R.a); }
}

static void on_frame(float dt)
{
    (void)dt;
    time_t t;
    if (askSave) { askSave = false; save(); }
    if (askRing) { askRing = false; ring(nA ? &A[0] : &(alarm_t){ 7, 30, 0, ON, 10, { 0 } }, 0); }
    if (now_known(&t)) {
        if (nextV != ver || clockV != fig__clock_version() || t < checked) plan(t);
        else if (nextAt && t >= nextAt) {                // its time
            int i = nextI;
            alarm_t a = i < 0 ? Z.a : A[i];
            int alone = i < 0 ? Z.alone : 0;
            bool late = t - nextAt > LATE_S;
            if (i < 0) Z.at = 0; else if (!a.days) A[i].flags &= (uint8_t)~ON;
            if (i < 0 || !a.days) save();
            if (late) missed(&a); else ring(&a, alone);
            plan(t);
        }
        if (nextAt && t < nextAt) fig_wake_at(&ALARM_APP, fig_now() + (double)(nextAt - t));
    }
    if (R.on) { frame_ring(); fig_wake_at(&ALARM_APP, R.next); }
    fig_screen_keep_on(&ALARM_APP, R.on);
    if (!U || fig_nav_moving() || fig_nav_on_stack(&MAIN) || fig_nav_on_stack(&PAGE) || fig_nav_on_stack(&PICK)) return;
    heap_caps_free(U);
    U = NULL;
}

// ----- the list -----

static bool ui(void) { if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM); return U != NULL; }
static void row_box(fig_list_t *L, int i, float h) { L->h[i] = (int16_t)h; L->w[i] = i ? FIG_ROW_W : FIG_LIST_HEADER_W; L->r0[i] = i ? FIG_RADIUS_L : 0; }

static void draw_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (!i) { fig_list_header(f, a, "Alarms", w / 2, 32); return; }
    const fig_theme_t *th = fig_theme();
    const alarm_t *m = &A[i - 1];
    const bool on = m->flags & ON;
    const fig_color_t ink = on ? th->onPrimaryContainer : th->onSurfaceVariant;
    char s[24];
    fig_rrect(f, 0, 0, w, h, r, on ? th->primaryContainer : th->surfaceContainerLow, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, ink, a * FIG_STATE_PRESSED);
    hm(m, s, sizeof s);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_NUMERAL_EXTRA_SMALL, s, w - 110, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 32, 40 - l->box_h / 2, ink, a);
    l = fig_text_layer(&FIG_TYPE_BODY_SMALL, U->sub[i - 1], w - 60, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 32, h - 32 - l->box_h / 2, ink, a);
    fig_icon(f, FIG_ICON_NOTIFICATIONS, w - 48, 40, FIG_ICON_SIZE_M, on ? th->primary : th->onSurfaceVariant, a);
}
static void subs(void)
{
    time_t t;
    bool known = now_known(&t);
    for (int i = 0; i < nA; i++) {
        char d[36], in[22];
        days_words(A[i].days, d, sizeof d);
        time_t at = known ? rings_at(&A[i], t) : 0;
        if (at) { in_words((long)(at - t), in, sizeof in); snprintf(U->sub[i], sizeof U->sub[0], "%s \xC2\xB7 %s", d, in); }
        else snprintf(U->sub[i], sizeof U->sub[0], "%s%s", d, A[i].flags & ON ? "" : " \xC2\xB7 off");
    }
    U->minute = known ? (int)(t / 60 % 1440) : -1;
}
static void build(bool top)
{
    fig_list_t *L = &U->L;
    int was = L->n;
    U->v = ver;
    subs();
    L->n = nA + 1; L->draw = draw_row;
    row_box(L, 0, FIG_LIST_HEADER_H);
    for (int i = 1; i < L->n; i++) row_box(L, i, 112);
    fig_list_footer(L, FIG_ICON_ADD, "New", false);
    if (top || L->n != was) fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void enter(void) { if (ui()) build(true); }
static void step(float dt)
{
    if (!U) return;
    time_t t;
    if (U->v != ver) build(false);
    else if (now_known(&t) && (int)(t / 60 % 1440) != U->minute) subs();
    if (nA) fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (nA) fig_list_draw(&U->L, f, a);
    else fig__phone_page(f, a, FIG_ICON_NOTIFICATIONS, "No alarms", "It rings even with the watch on Do not disturb");
}
static void press(float x, float y, bool d) { if (U && nA) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && nA && fig_list_drag(&U->L, p, axis, dy); }
static void add_new(void)
{
    if (nA == ALARMS_MAX) { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, "Delete one first", &ALARM_APP); return; }
    fig_sfx(FIG_SFX_CLICK);
    U->fresh = true; U->hh = 7; U->mm = 0;
    fig_nav_push(&PICK, FIG_ENTER_PUSH);
}
static void tap(float x, float y)
{
    int i = U && nA ? fig_list_hit(&U->L, x, y) : 0;
    if (i == FIG_LIST_FOOTER) { add_new(); return; }
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    U->open = i - 1;
    fig_nav_push(&PAGE, FIG_ENTER_PUSH);
}
static const char *edge(int *icon, bool *tonal) { *icon = FIG_ICON_ADD; (void)tonal; return U && !nA ? "New" : NULL; }
static const fig_screen_t MAIN = { .name = "alarm", .app = &ALARM_APP, .time = true, .enter = enter, .step = step, .draw = draw, .press = press,
                                   .tap = tap, .drag = drag, .edge_action = edge, .edge_tap = add_new };

// ----- the time: on a 12-hour clock the hours' wheel has all 24, and the button over it says and
// turns the half of the day -----

static void t_label(int side, int k, char *o, int n, void *ctx)
{
    (void)ctx;
    if (side || fig__clock_24h()) snprintf(o, (size_t)n, "%02d", k);
    else snprintf(o, (size_t)n, "%d", k % 12 ? k % 12 : 12);
}
static void t_enter(void)
{
    if (!ui()) return;
    U->W = (fig_wheels_t){ .w = { { .n = 24, .cyclic = true, .value = &U->hh }, { .n = 60, .cyclic = true, .value = &U->mm } },
                           .label = t_label, .top_fade = 96, .bottom_fade = 318 };
    fig_wheels_init(&U->W);
}
static void t_step(float dt) { if (U) fig_wheels_step(&U->W, dt); }
static void t_draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (fig__clock_24h()) { fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Alarm", f, C, 66, fig_theme()->onSurface, a); return; }
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, C - 44, 36, 88, 52, FIG_RADIUS_FULL(52), th->primaryContainer, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, (int)(fig_wheels_pos(&U->W, 0) + 24.5f) % 24 >= 12 ? "PM" : "AM", f, C, 62, th->onPrimaryContainer, a);
}
static void t_moving(const fig_xf_t *f, float a) { if (U) fig_wheels_draw(f, a, &U->W); }
static bool t_box(int b[4]) { return U && fig_wheels_moving_box(&U->W, b); }
static void t_press(float x, float y, bool d) { if (U) fig_wheels_press(&U->W, x, y, d); }
static void t_tap(float x, float y)
{
    if (!U) return;
    if (y < 100 && !fig__clock_24h()) {                  // the other half of the day
        U->hh = (U->hh + 12) % 24;
        fig_sfx(FIG_SFX_CLICK);
        return;
    }
    fig_wheels_tap(&U->W, x, y);
}
static bool t_drag(int p, int axis, float dx, float dy, float v) { return U && fig_wheels_drag(&U->W, p, axis, dx, dy, v); }
static const char *t_edge(int *icon, bool *tonal) { (void)icon; (void)tonal; return "Set"; }
static void t_edge_tap(void)
{
    if (!U) return;
    alarm_t a = { .flags = ON, .snooze = 10 };
    if (!U->fresh) { a = A[U->open]; take_out(U->open); a.flags |= ON; }
    a.h = (uint8_t)U->hh; a.m = (uint8_t)U->mm;
    U->open = insert(a);
    save();
    fig_nav_back();
    time_t t;
    char in[24], s[40];
    if (now_known(&t)) { in_words((long)(rings_at(&a, t) - t), in, sizeof in); snprintf(s, sizeof s, "Rings %s", in); }
    else snprintf(s, sizeof s, "Alarm set");
    fig_confirm_show(true, s, &ALARM_APP);
}
static const fig_screen_t PICK = { .name = "alarm-time", .app = &ALARM_APP, .enter = t_enter, .step = t_step, .draw = t_draw, .draw_moving = t_moving,
                                   .moving_box = t_box, .press = t_press, .tap = t_tap, .drag = t_drag, .edge_action = t_edge, .edge_tap = t_edge_tap };

// ----- one alarm -----

enum { P_HEAD, P_ON, P_TIME, P_DAYS, P_SOUND, P_SNOOZE, P_N };
static bool open_ok(void) { return U && U->open >= 0 && U->open < nA; }
static fig_button_t p_button(int i, char *b, size_t n)
{
    const alarm_t *m = &A[U->open];
    switch (i) {
    case P_ON: return (fig_button_t){ .icon = -1, .label = "Alarm on", .trailing = m->flags & ON ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    case P_TIME: hm(m, b, n); return (fig_button_t){ .icon = FIG_ICON_TIMER, .label = "Time", .sub = b };
    case P_DAYS: days_words(m->days, b, n); return (fig_button_t){ .icon = FIG_ICON_REFRESH, .label = "Repeat", .sub = b };
    case P_SOUND: return (fig_button_t){ .icon = -1, .label = "Sound", .sub = "Off: it only vibrates", .trailing = m->flags & SILENT ? FIG_TRAIL_SWITCH_OFF : FIG_TRAIL_SWITCH_ON };
    default: snprintf(b, n, "%d minutes", m->snooze); return (fig_button_t){ .icon = FIG_ICON_HOURGLASS, .label = "Snooze", .sub = b };
    }
}
static void p_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (!open_ok()) return;
    char b[48];
    if (!i) { hm(&A[U->open], b, sizeof b); fig_text_mid(&FIG_TYPE_NUMERAL_SMALL, b, f, w / 2, h / 2, fig_theme()->onSurface, a); return; }
    fig_button_t t = p_button(i, b, sizeof b);
    fig_button_draw(f, a, &t, 0, 0, w, h, r, 1, pressed);
}
static void p_enter(void)
{
    if (!open_ok()) return;
    fig_list_t *L = &U->P;
    char b[48];
    L->n = P_N; L->draw = p_row;
    row_box(L, 0, FIG_LIST_HEADER_H);
    for (int i = 1; i < P_N; i++) { fig_button_t t = p_button(i, b, sizeof b); row_box(L, i, fig_button_height(&t, FIG_ROW_W)); }
    fig_list_footer(L, -1, "Delete", true);
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void p_step(float dt) { if (U) fig_list_step(&U->P, dt); }
static void p_draw(const fig_xf_t *f, float a) { if (open_ok()) fig_list_draw(&U->P, f, a); }
static void p_press(float x, float y, bool d) { if (U) fig_list_press(&U->P, x, y, d); }
static bool p_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->P, p, axis, dy); }
static void p_delete(void *ctx)
{
    (void)ctx;
    if (!open_ok()) return;
    take_out(U->open);
    U->open = -1;
    save();
    fig_nav_back();
}
static void p_tap(float x, float y)
{
    int i = open_ok() ? fig_list_hit(&U->P, x, y) : 0;
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        fig_alert_open(&(fig_alert_t){ .app = &ALARM_APP, .icon = FIG_ICON_CLOSE, .title = "Delete this alarm?", .on_confirm = p_delete });
        return;
    }
    if (i < 1) return;
    alarm_t *m = &A[U->open];
    fig_sfx(FIG_SFX_CLICK);
    if (i == P_ON) { m->flags ^= ON; save(); }
    else if (i == P_SOUND) { m->flags ^= SILENT; save(); }
    else if (i == P_SNOOZE) { m->snooze = m->snooze >= 30 ? 5 : m->snooze >= 15 ? 30 : (uint8_t)(m->snooze + 5); save(); }
    else if (i == P_TIME) { U->fresh = false; U->hh = m->h; U->mm = m->m; fig_nav_push(&PICK, FIG_ENTER_PUSH); }
    else fig_nav_push(&DAYS, FIG_ENTER_PUSH);
}
static const fig_screen_t PAGE = { .name = "alarm-page", .app = &ALARM_APP, .time = true, .enter = p_enter, .step = p_step, .draw = p_draw,
                                   .press = p_press, .tap = p_tap, .drag = p_drag };

// ----- the days -----

static void d_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    static const char *const FULL[] = { "Every day", "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    if (!open_ok()) return;
    if (!i) { fig_list_header(f, a, "Repeat", w / 2, 32); return; }
    const uint8_t d = A[U->open].days;
    const bool on = i == 1 ? d == 127 : d >> (i - 2) & 1;
    const fig_button_t b = { .icon = -1, .label = FULL[i - 1], .kind = on ? FIG_BTN_TONAL : FIG_BTN_CONTAINER, .trailing = on ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void d_enter(void)
{
    if (!open_ok()) return;
    fig_list_t *L = &U->D;
    L->n = 9; L->draw = d_row;
    row_box(L, 0, FIG_LIST_HEADER_H);
    for (int i = 1; i < 9; i++) row_box(L, i, 96);
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void d_step(float dt) { if (U) fig_list_step(&U->D, dt); }
static void d_draw(const fig_xf_t *f, float a) { if (open_ok()) fig_list_draw(&U->D, f, a); }
static void d_press(float x, float y, bool d) { if (U) fig_list_press(&U->D, x, y, d); }
static bool d_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->D, p, axis, dy); }
static void d_tap(float x, float y)
{
    int i = open_ok() ? fig_list_hit(&U->D, x, y) : 0;
    if (i < 1) return;
    alarm_t *m = &A[U->open];
    if (i == 1) m->days = m->days == 127 ? 0 : 127; else m->days ^= (uint8_t)(1 << (i - 2));
    fig_sfx(FIG_SFX_CLICK);
    save();
}
static const fig_screen_t DAYS = { .name = "alarm-days", .app = &ALARM_APP, .time = true, .enter = d_enter, .step = d_step, .draw = d_draw,
                                   .press = d_press, .tap = d_tap, .drag = d_drag };

// ----- ringing: the bell beats with each ring -----

static bool downSnooze;
#define BELL_Y 88.0f
static void r_step(float dt)
{
    (void)dt;
    if (!R.on && fig_nav_top() == &RING && !fig_nav_moving()) fig_nav_back();
}
static void r_draw(const fig_xf_t *f, float a)
{
    char s[24];
    hm(&R.a, s, sizeof s);
    fig_text_mid(&FIG_TYPE_NUMERAL_MEDIUM, s, f, C, 182, fig_theme()->onSurface, a);
    fig__phone_action(f, a, "Snooze", downSnooze);
}
static void r_moving(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float t = R.on ? (float)fmod(fig_now() - R.t0, 1.0) : 1, k = 1 - t;
    fig_circle(f, C, BELL_Y, 38 + 12 * t, th->primary, a * 0.4f * k);
    fig_circle(f, C, BELL_Y, 38, th->primary, a);
    fig_icon(f, FIG_ICON_NOTIFICATIONS, C, BELL_Y, FIG_ICON_SIZE_L, th->onPrimary, a);
}
static bool r_box(int b[4]) { b[0] = (int)C - 52; b[1] = (int)BELL_Y - 52; b[2] = (int)C + 52; b[3] = (int)BELL_Y + 52; return R.on; }
static void r_press(float x, float y, bool d) { downSnooze = d && fig__phone_action_hit(x, y); }
static void r_tap(float x, float y) { if (R.on && fig__phone_action_hit(x, y)) { fig_sfx(FIG_SFX_CLICK); ring_snooze(false); } }
static const char *r_edge(int *icon, bool *tonal) { (void)icon; (void)tonal; return "Stop"; }
static void r_edge_tap(void) { fig_sfx(FIG_SFX_CLICK); ring_stop(); }
static bool r_top(void) { if (!R.on) return false; ring_snooze(false); return true; }
static bool r_claim(float x, float y) { (void)x; (void)y; return true; }        // (a sleeve doesn't swipe it away)
static const fig_screen_t RING = { .name = "alarm-ring", .app = &ALARM_APP, .step = r_step, .draw = r_draw, .draw_moving = r_moving, .moving_box = r_box,
                                   .press = r_press, .tap = r_tap, .edge_action = r_edge, .edge_tap = r_edge_tap, .top_press = r_top, .swipe_claim = r_claim };

// ----- on the watch face, and the tile -----

static bool comp_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_NOTIFICATIONS;
    if (!nextAt) { d->type = FIG_COMP_EMPTY; snprintf(d->text, sizeof d->text, "Off"); d->tint = FIG_TINT_QUIET; }
    else { struct tm t; localtime_r(&nextAt, &t); fig__clock_hm(&t, d->text, sizeof d->text, false); }
    snprintf(d->desc, sizeof d->desc, "Next alarm");
    return true;
}
static const fig_comp_provider_t NEXT = { .id = "alarm.next", .name = "Next alarm", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = comp_get };
static const fig_comp_provider_t *const COMPS[] = { &NEXT, NULL };

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    char s[24], d[40] = "Tap to set one";
    if (nextAt) {
        struct tm t, n;
        time_t now = time(NULL);
        localtime_r(&nextAt, &t); localtime_r(&now, &n);
        fig__clock_hm(&t, s, sizeof s, true);
        if (nextI < 0) snprintf(d, sizeof d, "Snoozed");
        else if (t.tm_yday == n.tm_yday) snprintf(d, sizeof d, "Today");
        else if (nextAt - now < 86400 * 2 && (n.tm_wday + 1) % 7 == t.tm_wday) snprintf(d, sizeof d, "Tomorrow");
        else strftime(d, sizeof d, "%A", &t);
    } else snprintf(s, sizeof s, "No alarms");
    fig_text_mid(nextAt ? &FIG_TYPE_NUMERAL_MEDIUM : &FIG_TYPE_TITLE_LARGE, s, f, C, 206, th->onSurface, a);
    fig_text_mid(&FIG_TYPE_BODY_LARGE, d, f, C, 270, th->onSurfaceVariant, a);
}
static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static const char *tile_button(int *icon) { *icon = -1; return "Alarms"; }
static const fig_tile_t TILE = { .draw = tile_draw, .button = tile_button };
static void open_list(void *ctx) { (void)ctx; if (fig_nav_depth() == 1) on_open(); else { fig_nav_jump(NULL); on_open(); } }

// ----- the app -----

// alarm HH:MM [once|weekdays|daily|off] (another one), alarm ring (now), alarm clear (none left)
static void console(const char *a, const char *b)
{
    int h, m;
    if (!a) return;
    const char *w = strchr(a, ' ');      // (the simulator hands it all as one)
    if (!b && w) b = w + 1;
    if (!strcmp(a, "ring")) askRing = true;
    else if (!strcmp(a, "clear")) { nA = 0; Z.at = 0; askSave = true; }
    else if (sscanf(a, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60 && nA < ALARMS_MAX) {
        alarm_t n = { (uint8_t)h, (uint8_t)m, 0, ON, 10, { 0 } };
        if (b && !strncmp(b, "weekdays", 8)) n.days = 0x3E; else if (b && !strncmp(b, "daily", 5)) n.days = 127; else if (b && !strncmp(b, "off", 3)) n.flags = 0;
        insert(n);
        askSave = true;
    }
}
static int old(const char *k, int d)     // the one alarm the Timer app had
{
    static const fig_app_t WAS = { .id = "timer", .name = "Timer" };
    char b[8];
    return fig_settings_get(&WAS, k, b, sizeof b) ? atoi(b) : d;
}
static void on_start(void)
{
    int n = 0;
    if (fig_store_get(&ALARM_APP, "all", A, sizeof A, &n) == FIG_OK) nA = n / (int)sizeof A[0];
    else if (fig_store_get(&ALARM_APP, "z", &Z, sizeof Z, &n) != FIG_OK) {      // the first start
        int rep = old("al.rep", 0), h = old("al.h", 7), m = old("al.m", 30);
        if (rep > 0 && h >= 0 && h < 24 && m >= 0 && m < 60) insert((alarm_t){ (uint8_t)h, (uint8_t)m, rep == 2 ? 0x3E : rep == 3 ? 127 : 0, ON, 10, { 0 } });
        save();
    }
    if (fig_store_get(&ALARM_APP, "z", &Z, sizeof Z, &n) != FIG_OK || n != sizeof Z) Z = (snooze_t){ 0 };
    fig_console_add("alarm", console);
}

// a clock with its two bells
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(ALARM_APP.seed);
    const float r = d / 2, k = f->k;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_circle(f, cx - 0.40f * r, cy - 0.38f * r, 0.17f * r, th->onPrimary, a);
    fig_circle(f, cx + 0.40f * r, cy - 0.38f * r, 0.17f * r, th->onPrimary, a);
    fig_circle(f, cx, cy + 0.06f * r, 0.56f * r, th->primary, a);
    fig_circle(f, cx, cy + 0.06f * r, 0.48f * r, th->onPrimary, a);
    fig_gfx_line(FIG_X(f, cx), FIG_Y(f, cy + 0.06f * r), FIG_X(f, cx), FIG_Y(f, cy - 0.22f * r), 0.10f * r * k, th->primary, a);
    fig_gfx_line(FIG_X(f, cx), FIG_Y(f, cy + 0.06f * r), FIG_X(f, cx + 0.20f * r), FIG_Y(f, cy + 0.16f * r), 0.10f * r * k, th->primary, a);
}

const fig_app_t ALARM_APP = { .id = "alarm", .name = "Alarms", .icon = FIG_ICON_NOTIFICATIONS, .draw_icon = draw_icon, .seed = 0xFA674F,
                              .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .tile = &TILE, .complications = COMPS };
