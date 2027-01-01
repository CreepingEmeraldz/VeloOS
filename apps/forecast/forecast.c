// The weather where the phone is, on a watch without a network of its own: IDK Companion sends the forecast (R1P,
// core/companion.h), and with it gone the last one the phone's own app left with the watch is shown. Now, the next hours, the
// week, and the day's facts down one list, as Wear OS's Weather has them. (apps/weather is the reference app for a board with
// Wi-Fi: it asks the server itself.) Memory: taken when a screen opens, given back when the last one goes.
#include "forecast.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "figos.h"

#define C FIG_REF_C
#define OLD_S 3600                       // asked for again after this
#define GONE_S (6 * 3600)                // past this it says nothing about now
#define COLS 4
#define FACTS 4

static bool fahrenheit;
static cp_weather_t *X;                  // the last one (PSRAM), its version, and what it says about this hour
static uint32_t ver = UINT32_MAX;
static bool known, extras;               // extras: feels like, humidity, wind (the companion's alone)
static int hour0, day0;                  // where this hour and today are in its lists

typedef struct { fig_list_t L, H; uint32_t ver; int hour; bool shown; } ui_t;
static ui_t *U;

static const fig_screen_t MAIN, HOURS;

// ----- the data -----

/// Read again when the phone sent another or the hour turned.
static void read_now(void)
{
    static double at;
    double t = fig_now();
    if (ver == cp_weather_version() && at && t - at < 10) return;
    at = t;
    if (!X && !(X = heap_caps_calloc(1, sizeof *X, MALLOC_CAP_SPIRAM))) return;
    bool was = known;
    int h0 = hour0, temp = X->w.temp_c;
    time_t now = time(NULL);
    known = extras = cp_weather(X) && now - X->w.received < GONE_S;
    if (!known) known = fig_weather_get(&X->w) && X->w.received && now - X->w.received < GONE_S;
    ver = cp_weather_version();
    hour0 = day0 = 0;
    if (known) {
        struct tm n, r;
        localtime_r(&now, &n);
        localtime_r(&X->w.received, &r);
        hour0 = (n.tm_hour - X->w.first_hour + 24) % 24;
        if (hour0 > GONE_S / 3600 + 1) hour0 = 0;        // (its clock isn't this one's)
        day0 = n.tm_yday != r.tm_yday;
        if (hour0) { X->w.temp_c = X->w.hour[hour0].temp_c; X->w.code = X->w.hour[hour0].code; X->feels_c = FIG_WEATHER_NONE; }
    }
    if (known != was || hour0 != h0 || temp != X->w.temp_c) fig_comp_changed("forecast.now");
}
static void ask_if_old(int old_s)
{
    static double asked;
    if (!cp_on() || (asked && fig_now() - asked < 120)) return;
    if (known && extras && time(NULL) - X->w.received < old_s) return;
    asked = fig_now();
    cp_weather_ask();
}

static void temp_text(char *b, size_t n, int c)
{
    if (c == FIG_WEATHER_NONE) { snprintf(b, n, "--°"); return; }
    int v = (int)lroundf(fahrenheit ? c * 1.8f + 32 : (float)c);
    snprintf(b, n, "%d°", v);
}
/// 100 + the WMO's code (the companion's); the stock app's own codes have no words.
static int icon_of(int code, bool day)
{
    int c = code - 100;
    if (c < 0) return FIG_ICON_CLOUD;
    if (c <= 1) return day ? FIG_ICON_SUNNY : FIG_ICON_CLEAR_NIGHT;
    if (c == 2) return day ? FIG_ICON_PARTLY_CLOUDY_DAY : FIG_ICON_PARTLY_CLOUDY_NIGHT;
    if (c == 45 || c == 48) return FIG_ICON_FOGGY;
    if (c >= 51 && c <= 57) return FIG_ICON_RAINY_LIGHT;
    if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) return FIG_ICON_RAINY;
    if ((c >= 71 && c <= 77) || c == 85 || c == 86) return FIG_ICON_SNOWY;
    return c >= 95 ? FIG_ICON_THUNDERSTORM : FIG_ICON_CLOUD;
}
static const char *word_of(int code)
{
    int c = code - 100;
    if (c < 0) return "";
    if (c == 0) return "Clear";
    if (c == 1) return "Mostly clear";
    if (c == 2) return "Partly cloudy";
    if (c == 45 || c == 48) return "Fog";
    if (c >= 51 && c <= 57) return "Drizzle";
    if (c >= 61 && c <= 67) return "Rain";
    if (c >= 71 && c <= 77) return "Snow";
    if (c >= 80 && c <= 82) return "Showers";
    if (c == 85 || c == 86) return "Snow showers";
    return c >= 95 ? "Thunderstorm" : "Cloudy";
}
static bool sun_up(int hour)
{
    if (!X->w.sunrise || !X->w.sunset) return hour >= 6 && hour < 18;
    struct tm r, s;
    localtime_r(&X->w.sunrise, &r);
    localtime_r(&X->w.sunset, &s);
    return hour > r.tm_hour && hour <= s.tm_hour;
}
static int hour_at(int i) { return (X->w.first_hour + i) % 24; }
static void hour_text(char *b, size_t n, int h)
{
    if (fig__clock_24h()) snprintf(b, n, "%02d", h);
    else snprintf(b, n, "%d %s", h % 12 ? h % 12 : 12, h < 12 ? "AM" : "PM");
}
static void clock_text(char *b, size_t n, time_t t)
{
    struct tm m;
    if (!t) { snprintf(b, n, "--"); return; }
    localtime_r(&t, &m);
    if (fig__clock_24h()) snprintf(b, n, "%02d:%02d", m.tm_hour, m.tm_min);
    else snprintf(b, n, "%d:%02d", m.tm_hour % 12 ? m.tm_hour % 12 : 12, m.tm_min);
}

// ----- the list: now, the next hours, the week, the facts -----

enum { I_NOW, I_HOURS, I_WEEK, I_DAY };              // then the days, and the facts
static int days(void) { return FIG_WEATHER_DAYS - day0; }
#define I_FACTS (I_DAY + days())

static void draw_now(const fig_xf_t *f, float a, float cx, float cy, const fig_text_style_t *st, float isz)
{
    const fig_theme_t *th = fig_theme();
    struct tm n;
    time_t t = time(NULL);
    localtime_r(&t, &n);
    char b[12];
    temp_text(b, sizeof b, X->w.temp_c);
    float tw = fig_text_width(st, b), x = cx - (isz + FIG_SPACE_S + tw) / 2;
    fig_icon(f, icon_of(X->w.code, sun_up(n.tm_hour)), x + isz / 2, cy, isz, th->primary, a);
    fig_text_mid(st, b, f, x + isz + FIG_SPACE_S + tw / 2, cy, th->onSurface, a);
}
static void high_low(char *b, size_t n)
{
    char h[12], l[12];
    temp_text(h, sizeof h, X->w.day[day0].hi_c);
    temp_text(l, sizeof l, X->w.day[day0].lo_c);
    snprintf(b, n, "H %s   L %s", h, l);
}
static void draw_hours(const fig_xf_t *f, float a, float w, float h)
{
    const fig_theme_t *th = fig_theme();
    const float pitch = (w - 2 * FIG_PAD_BUTTON) / COLS;
    for (int k = 0; k < COLS; k++) {
        int i = hour0 + 1 + k;
        if (i >= FIG_WEATHER_HOURS) break;
        float x = FIG_PAD_BUTTON + (k + 0.5f) * pitch;
        char hb[12], tb[12];
        hour_text(hb, sizeof hb, hour_at(i));
        temp_text(tb, sizeof tb, X->w.hour[i].temp_c);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, hb, f, x, h / 2 - 40, th->onSurfaceVariant, a);
        fig_icon(f, icon_of(X->w.hour[i].code, sun_up(hour_at(i))), x, h / 2 - 2, FIG_ICON_SIZE_M, th->primary, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, tb, f, x, h / 2 + 40, th->onSurface, a);
    }
}
static void draw_day(const fig_xf_t *f, float a, float w, float h, int d)
{
    static const char *const NAME[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    const fig_theme_t *th = fig_theme();
    time_t t = time(NULL);
    struct tm n;
    localtime_r(&t, &n);
    int lo = 99, hi = -99;
    for (int i = day0; i < FIG_WEATHER_DAYS; i++) { if (X->w.day[i].lo_c < lo) lo = X->w.day[i].lo_c; if (X->w.day[i].hi_c > hi) hi = X->w.day[i].hi_c; }
    const float cy = h / 2, bx = 236, bw = 84, span = hi > lo ? (float)(hi - lo) : 1;
    char l[12], u[12];
    temp_text(l, sizeof l, X->w.day[d].lo_c);
    temp_text(u, sizeof u, X->w.day[d].hi_c);
    fig_text_layer_t *y = (fig_text_layer_t *)fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, d == day0 ? "Today" : NAME[(n.tm_wday + d - day0) % 7], 0, 1, FIG_TEXT_LEFT);
    if (y) fig_layer(y, f, FIG_PAD_SCREEN, cy - y->box_h / 2, th->onSurface, a);
    fig_icon(f, icon_of(X->w.day[d].code, true), 156, cy, FIG_ICON_SIZE_M, th->primary, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, l, f, bx - 32, cy, th->onSurfaceVariant, a);
    // the day's span in the week's
    fig_rrect(f, bx, cy - 4, bw, 8, 4, th->surfaceContainerHigh, a);
    float x0 = bw * (float)(X->w.day[d].lo_c - lo) / span, x1 = bw * (float)(X->w.day[d].hi_c - lo) / span;
    if (x1 < x0 + 8) x1 = x0 + 8;
    if (x1 > bw) { x1 = bw; x0 = fminf(x0, bw - 8); }
    fig_rrect(f, bx + x0, cy - 4, x1 - x0, 8, 4, th->primary, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, u, f, fminf(bx + bw + 36, w - 40), cy, th->onSurface, a);
}
static void draw_facts(const fig_xf_t *f, float a, float w, float h)
{
    const fig_theme_t *th = fig_theme();
    static const char *const NAME[FACTS] = { "Humidity", "Wind", "Sunrise", "Sunset" };
    char v[FACTS][16];
    if (extras) snprintf(v[0], sizeof v[0], "%d%%", X->humidity); else snprintf(v[0], sizeof v[0], "--");
    if (!extras) snprintf(v[1], sizeof v[1], "--");
    else if (fahrenheit) snprintf(v[1], sizeof v[1], "%d mph", (int)lroundf(X->wind_kmh * 0.6214f));
    else snprintf(v[1], sizeof v[1], "%d km/h", X->wind_kmh);
    clock_text(v[2], sizeof v[2], X->w.sunrise);
    clock_text(v[3], sizeof v[3], X->w.sunset);
    for (int i = 0; i < FACTS; i++) {
        float x = w * (i % 2 ? 0.72f : 0.28f), y = h * (i / 2 ? 0.74f : 0.27f);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, NAME[i], f, x, y - 17, th->onSurfaceVariant, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, v[i], f, x, y + 16, th->onSurface, a);
    }
}
static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const fig_theme_t *th = fig_theme();
    if (!known) return;
    if (i == I_NOW) {
        char b[48], feels[12];
        draw_now(f, a, w / 2, 52, &FIG_TYPE_NUMERAL_LARGE, 72);
        fig_text_mid(&FIG_TYPE_TITLE_SMALL, word_of(X->w.code), f, w / 2, 124, th->onSurface, a);
        high_low(b, sizeof b);
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, w / 2, 160, th->onSurfaceVariant, a);
        if (extras && X->feels_c != FIG_WEATHER_NONE) {
            temp_text(feels, sizeof feels, X->feels_c);
            snprintf(b, sizeof b, "Feels like %s", feels);
            fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, w / 2, 194, th->onSurfaceVariant, a);
        }
        return;
    }
    if (i == I_WEEK) { fig_list_subheader(f, a, "This week", 28, h / 2); return; }
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed && i == I_HOURS) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    if (i == I_HOURS) draw_hours(f, a, w, h);
    else if (i == I_FACTS) draw_facts(f, a, w, h);
    else draw_day(f, a, w, h, i - I_DAY + day0);
}
static void build(void)
{
    fig_list_t *L = &U->L;
    const int n = known ? I_FACTS + 1 : 0;
    bool same = U->shown == known && L->n == n;          // new numbers in the same rows: it stays where it was scrolled to
    U->ver = ver; U->hour = hour0; U->shown = known;
    L->n = n;
    L->draw = row;
    for (int i = 0; i < L->n; i++) {
        bool plain = i == I_NOW || i == I_WEEK;
        const float h = i == I_NOW ? (extras && X->feels_c != FIG_WEATHER_NONE ? 218 : 184) : i == I_HOURS ? 144 : i == I_WEEK ? 60 : i == I_FACTS ? 168 : 76;
        if (L->h[i] != h) same = false;
        L->h[i] = h;
        L->w[i] = FIG_ROW_W;
        L->r0[i] = plain ? 0 : i == I_HOURS || i == I_FACTS ? FIG_RADIUS_L : FIG_RADIUS_M;
    }
    // (the facts' card is tall: higher, or the glass cuts its lower corners)
    if (known && !same) fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM + FIG_SPACE_XXL, false);
}
static bool ui(void) { if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM); return U != NULL; }
static void enter(void) { read_now(); if (ui()) { U->L.n = 0; build(); } ask_if_old(900); }
static void step(float dt)
{
    if (!U) return;
    read_now();
    ask_if_old(OLD_S);
    if (U->ver != ver || U->hour != hour0 || U->shown != known) build();
    if (known) fig_list_step(&U->L, dt);
}
static bool asking(void) { return cp_on() && cp_weather_state(NULL) == CP_WORKING; }
static void draw(const fig_xf_t *f, float a)
{
    if (!U || !X) return;
    if (known) { fig_list_draw(&U->L, f, a); return; }
    cp_err_t e = CP_OK;
    cp_state_t s = cp_weather_state(&e);
    const fig_theme_t *th = fig_theme();
    if (asking()) fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Getting the weather", f, C, 270, th->onSurface, a);
    else if (!cp_on()) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(CP_ERR_OFFLINE), "The weather comes from VeloOS on the phone");
    else fig__phone_page(f, a, FIG_ICON_CLOUD, s == CP_FAILED ? cp_err_title(e) : "No weather yet", s == CP_FAILED ? cp_err_text(e) : "Ask your phone for it");
}
static void moving(const fig_xf_t *f, float a) { if (!known && asking()) fig_loading(f, a, C, 190, FIG_LOADING_M, false); }
static bool moving_box(int b[4]) { return !known && asking() && fig_loading_box(C, 190, FIG_LOADING_M, b); }
static void press(float x, float y, bool d) { if (U && known) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && known && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    if (!U || !known || fig_list_hit(&U->L, x, y) != I_HOURS) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_push(&HOURS, FIG_ENTER_PUSH);
}
static const char *edge(int *icon, bool *tonal) { (void)icon; *tonal = true; return known || asking() || !cp_on() ? NULL : "Try again"; }
static void edge_tap(void) { cp_weather_ask(); }

// ----- the next hours, one a row -----

static void h_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L; (void)pressed;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, "Next hours", w / 2, 32); return; }
    int k = hour0 + i;
    if (!known || k >= FIG_WEATHER_HOURS) return;
    char hb[12], tb[12];
    hour_text(hb, sizeof hb, hour_at(k));
    temp_text(tb, sizeof tb, X->w.hour[k].temp_c);
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, hb, f, 76, h / 2, th->onSurface, a);
    fig_icon(f, icon_of(X->w.hour[k].code, sun_up(hour_at(k))), w / 2, h / 2, FIG_ICON_SIZE_M, th->primary, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, tb, f, w - 68, h / 2, th->onSurface, a);
}
static void h_enter(void)
{
    if (!ui()) return;
    fig_list_t *L = &U->H;
    int n = FIG_WEATHER_HOURS - 1 - hour0;
    L->n = known ? (n > 14 ? 14 : n) + 1 : 1;
    L->draw = h_row;
    for (int i = 0; i < L->n; i++) { L->h[i] = i ? 76 : FIG_LIST_HEADER_H; L->w[i] = i ? FIG_ROW_W : FIG_LIST_HEADER_W; L->r0[i] = i ? FIG_RADIUS_M : 0; }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void h_step(float dt) { if (U) fig_list_step(&U->H, dt); }
static void h_draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->H, f, a); }
static bool h_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->H, p, axis, dy); }
static const fig_screen_t HOURS = { .name = "forecast-hours", .app = &FORECAST_APP, .enter = h_enter, .step = h_step, .draw = h_draw, .drag = h_drag };

// ----- the top bar: where it is; Fahrenheit, ask again, how old it is -----

static int m_count(void) { return 3; }
static void m_item(int i, fig_menu_item_t *o)
{
    static char age[40];
    if (i == 1) { o->kind = FIG_MENU_SWITCH; o->label = "Fahrenheit"; o->on = fahrenheit; }
    else if (i == 2) { o->kind = FIG_MENU_ACTION; o->icon = FIG_ICON_REFRESH; o->label = "Refresh"; }
    else {
        char t[12];
        clock_text(t, sizeof t, known ? X->w.received : 0);
        snprintf(age, sizeof age, "%s%s", known ? t : "Not yet", extras ? ", Open-Meteo.com" : "");      // (its data's licence asks for the name)
        o->kind = FIG_MENU_INFO; o->icon = -1; o->label = "Updated"; o->sub = age;
    }
}
static void m_pick(int i)
{
    if (i == 1) { fahrenheit = !fahrenheit; fig_settings_set(&FORECAST_APP, "unit", fahrenheit ? "f" : "c"); fig_comp_changed("forecast.now"); }
    else if (i == 2 && cp_weather_ask() != FIG_OK) fig_confirm_show(false, cp_err_title(CP_ERR_OFFLINE), &FORECAST_APP);
}
static const fig_menu_t MENU = { .app = &FORECAST_APP, .title = "Weather", .count = m_count, .item = m_item, .pick = m_pick };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    float up = U && known ? fig_list_first_offset(&U->L) : 0, gone = isnan(up) ? 1 : fmaxf(0, fminf(1, up / 72));
    b = (fig_top_bar_t){ .n = 1, .hidden = gone, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_LOCATION,
                         .label = known && X->w.city[0] ? X->w.city : "Weather", .menu = &MENU } } };
    return &b;
}
static const fig_screen_t MAIN = { .name = "forecast", .app = &FORECAST_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving,
                                   .moving_box = moving_box, .press = press, .tap = tap, .drag = drag, .edge_action = edge, .edge_tap = edge_tap, .top_bar = bar };

// ----- the faces and the tile -----

static bool now_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    (void)type;
    d->icon = FIG_ICON_CLOUD;
    if (!known) return false;
    time_t now = time(NULL);
    struct tm n;
    localtime_r(&now, &n);
    d->icon = icon_of(X->w.code, sun_up(n.tm_hour));
    temp_text(d->text, sizeof d->text, X->w.temp_c);
    snprintf(d->long_text, sizeof d->long_text, "%s %s", d->text, word_of(X->w.code));
    snprintf(d->desc, sizeof d->desc, "%s %s", d->text, word_of(X->w.code));
    d->valid_until = fig_now() + GONE_S - (double)(now - X->w.received);
    return true;
}
static const fig_comp_provider_t NOW = { .id = "forecast.now", .name = "Now", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT) | FIG_COMP_T(FIG_COMP_LONG_TEXT), .get = now_get };
static const fig_comp_provider_t *const COMPS[] = { &NOW, NULL };

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    char b[48];
    if (!known) {
        fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, asking() ? "Getting the weather" : cp_on() ? "No weather yet" : cp_err_title(CP_ERR_OFFLINE), f, C, 220, 390, th->onSurface, a);
        return;
    }
    draw_now(f, a, C, 168, &FIG_TYPE_NUMERAL_MEDIUM, FIG_ICON_SIZE_XL);
    fig__phone_line(&FIG_TYPE_TITLE_SMALL, word_of(X->w.code), f, C, 232, 400, th->onSurface, a);
    high_low(b, sizeof b);
    fig_text_mid(&FIG_TYPE_BODY_MEDIUM, b, f, C, 268, th->onSurfaceVariant, a);
    fig__phone_line(&FIG_TYPE_BODY_SMALL, X->w.city, f, C, 304, 380, th->onSurfaceVariant, a);
}
static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void tile_tap(float x, float y) { (void)x; (void)y; fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, C, 120); on_open(); }
static const char *tile_button(int *icon) { (void)icon; return "Forecast"; }
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap, .button = tile_button };

static void on_start(void)
{
    char u[4];
    fahrenheit = fig_settings_get(&FORECAST_APP, "unit", u, sizeof u) && u[0] == 'f';
}
static void on_frame(float dt)
{
    (void)dt;
    static double next;
    if (fig_now() >= next) { next = fig_now() + 5; read_now(); ask_if_old(OLD_S); }     // (only while the screen is on)
    if (!U || fig_nav_on_stack(&MAIN) || fig_nav_moving()) return;
    heap_caps_free(U);
    U = NULL;
}

// a sun behind a cloud
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(FORECAST_APP.seed);
    const float r = d / 2;
    fig_circle(f, cx, cy, r, th->primaryContainer, a);
    fig_circle(f, cx + 0.20f * r, cy - 0.22f * r, 0.36f * r, th->warning, a);
    fig_circle(f, cx - 0.26f * r, cy + 0.20f * r, 0.27f * r, th->onPrimaryContainer, a);
    fig_circle(f, cx + 0.08f * r, cy + 0.08f * r, 0.32f * r, th->onPrimaryContainer, a);
    fig_circle(f, cx + 0.36f * r, cy + 0.24f * r, 0.23f * r, th->onPrimaryContainer, a);
    fig_rrect(f, cx - 0.30f * r, cy + 0.14f * r, 0.68f * r, 0.33f * r, 0.12f * r, th->onPrimaryContainer, a);
}

const fig_app_t FORECAST_APP = { .id = "forecast", .name = "Weather", .icon = FIG_ICON_PARTLY_CLOUDY_DAY, .draw_icon = draw_icon, .seed = 0x9BC2E5,
                                 .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .tile = &TILE, .complications = COMPS };
