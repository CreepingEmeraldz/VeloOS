// Prayer Times as an installable app: today's times for the city picked in the top bar's menu, worked out on the watch
// (no internet, no phone) from the sun's height, with the angles each country's authority uses, and how long is left.
#include "../util.h"

FIG_APP("prayer", "Prayer Times", "8AD7A7", "sunny");
FIG_ICON("prayer.icon");

enum { EGYPT, MAKKAH, DUBAI, KUWAIT, MWL, METHODS };
static const struct { float fajr, isha; } M[METHODS] = { { 19.5f, 17.5f }, { 18.5f, 0 }, { 18.2f, 18.2f }, { 18, 17.5f }, { 18, 17 } };   // isha 0: 90 minutes after Maghrib
static const struct { const char *name; float lat, lon; signed char zone, method; } CITY[] = {
    { "Cairo", 30.044f, 31.236f, 2, EGYPT }, { "Alexandria", 31.200f, 29.919f, 2, EGYPT }, { "Mansoura", 31.041f, 31.379f, 2, EGYPT },
    { "Tanta", 30.787f, 31.001f, 2, EGYPT }, { "Port Said", 31.265f, 32.302f, 2, EGYPT }, { "Suez", 29.967f, 32.550f, 2, EGYPT },
    { "Asyut", 27.180f, 31.184f, 2, EGYPT }, { "Luxor", 25.687f, 32.640f, 2, EGYPT }, { "Aswan", 24.089f, 32.900f, 2, EGYPT },
    { "Makkah", 21.423f, 39.826f, 3, MAKKAH }, { "Madinah", 24.468f, 39.611f, 3, MAKKAH }, { "Riyadh", 24.713f, 46.675f, 3, MAKKAH },
    { "Jeddah", 21.486f, 39.193f, 3, MAKKAH }, { "Dubai", 25.204f, 55.271f, 4, DUBAI }, { "Abu Dhabi", 24.454f, 54.377f, 4, DUBAI },
    { "Kuwait City", 29.376f, 47.977f, 3, KUWAIT }, { "Doha", 25.286f, 51.531f, 3, MAKKAH }, { "Amman", 31.954f, 35.911f, 3, MWL },
    { "Istanbul", 41.008f, 28.978f, 3, MWL },
};
#define CITIES ((int)(sizeof CITY / sizeof *CITY))
static const char *const NAME[6] = { "Fajr", "Sunrise", "Dhuhr", "Asr", "Maghrib", "Isha" };
static int city, at[6], tomorrow, forDay = -1, forCity;         // minutes since midnight; the next day's Fajr
#define RAD 0.017453292f

static int weekday(int y, int m, int d) { if (m < 3) { y--; m += 12; } return (d + (13 * (m + 1)) / 5 + y + y / 4 - y / 100 + y / 400 + 6) % 7; }   // 0: Sunday
/// Egypt's summer time: from the last Friday of April to the last Thursday of October.
static int summer(int y, int m, int d)
{
    if (m < 4 || m > 10) return 0;
    if (m > 4 && m < 10) return 1;
    int last = m == 4 ? 30 : 31, want = m == 4 ? 5 : 4, on = last - (weekday(y, m, last) - want + 7) % 7;
    return m == 4 ? d >= on : d <= on;
}
/// Hours from noon to the sun this many degrees under the horizon (over it: less than 0).
static float hours(float lat, float decl, float down)
{
    float c = (-sinf(down * RAD) - sinf(lat * RAD) * sinf(decl)) / (cosf(lat * RAD) * cosf(decl));
    return acosf(c < -1 ? -1 : c > 1 ? 1 : c) / RAD / 15;
}
static void work(int date, int c, int out[6])
{
    int y = date / 10000, m = date / 100 % 100, d = date % 100, yy = m < 3 ? y - 1 : y, mm = m < 3 ? m + 12 : m;
    int n = 365 * yy + yy / 4 - yy / 100 + yy / 400 + (153 * (mm - 3) + 2) / 5 + d - 730426;   // days since 1 Jan 2000
    float zone = CITY[c].zone + (CITY[c].method == EGYPT && summer(y, m, d)), lat = CITY[c].lat;
    double days = n - 0.5 + (12 - zone) / 24.0;             // (at about noon there)
    float g = (float)fmod(357.529 + 0.98560028 * days, 360) * RAD, q = (float)fmod(280.459 + 0.98564736 * days, 360);
    float l = (q + 1.915f * sinf(g) + 0.020f * sinf(2 * g)) * RAD, e = 23.439f * RAD;
    float decl = asinf(sinf(e) * sinf(l)), ra = atan2f(cosf(e) * sinf(l), cosf(l)) / RAD / 15;
    float eq = q / 15 - ra;
    while (eq > 12) eq -= 24;
    while (eq < -12) eq += 24;
    float noon = 12 + zone - CITY[c].lon / 15 - eq, sun = hours(lat, decl, 0.833f);
    float high = atanf(1 / (1 + tanf(fabsf(lat * RAD - decl)))) / RAD;   // the sun's height when a shadow is as long as the thing and noon's
    const float t[6] = { noon - hours(lat, decl, M[CITY[c].method].fajr), noon - sun, noon + 1 / 60.0f,
                         noon + hours(lat, decl, -high), noon + sun,
                         M[CITY[c].method].isha ? noon + hours(lat, decl, M[CITY[c].method].isha) : noon + sun + 1.5f };
    for (int i = 0; i < 6; i++) out[i] = (int)(t[i] * 60 + 0.5f);
}
static int after(int date)                                      // the next day
{
    static const char DAYS[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int y = date / 10000, m = date / 100 % 100, d = date % 100 + 1;
    if (d > DAYS[m - 1] + (m == 2 && y % 4 == 0)) { d = 1; if (++m > 12) { m = 1; y++; } }
    return y * 10000 + m * 100 + d;
}
static void show(void) { fig_top_bar(CITY[city].name, LEN(CITY[city].name), 0, 0); }
static void look(void)
{
    int d = fig_date(), t[6];
    if (!d || (d == forDay && city == forCity)) return;
    forDay = d; forCity = city;
    work(d, city, at);
    work(after(d), city, t);
    tomorrow = t[0];
}
FIG_EXPORT(enter) void enter(void) { city = load_int("city", 0, 0, CITIES - 1); show(); look(); }
FIG_EXPORT(step) void step(float dt) { (void)dt; look(); }
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return CITIES; }
FIG_EXPORT(menu_item) int menu_item(int m, int i) { (void)m; fig_menu_row(CITY[i].name, LEN(CITY[i].name), FIG_S(""), 0); return FIG_ROW_CHOICE | (i == city ? FIG_ROW_ON : 0); }
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { (void)m; save_int("city", city = i); show(); look(); }

static int put_time(char *b, int m, int half)
{
    int h = m / 60 % 24;
    if (fig_clock_24h()) return put2(b, put(b, put2(b, 0, h), ":"), m % 60);
    int n = put2(b, put(b, putn(b, 0, h % 12 ? h % 12 : 12), ":"), m % 60);
    return half ? put(b, n, h < 12 ? " AM" : " PM") : n;
}
FIG_EXPORT(draw) void draw(void)
{
    char b[40]; int n, s = fig_clock();
    if (forDay < 0 || s < 0) { fig_text_box(FIG_T_BODY_LARGE, FIG_S("The time isn\u2019t set. Connect your phone."), 73, 190, 320, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1); return; }
    int now = s / 60, next = 0;
    while (next < 6 && (next == 1 || at[next] <= now)) next++;  // (Sunrise is no prayer)
    int is = next == 6 ? 0 : next, left = (next == 6 ? tomorrow + 1440 : at[next]) - now;
    fig_text(FIG_T_TITLE_MEDIUM, NAME[is], LEN(NAME[is]), 233, 88, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);
    n = put_time(b, next == 6 ? tomorrow : at[next], 0);
    fig_text(FIG_T_DISPLAY_LARGE, b, n, 233, 144, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    n = put(b, 0, "in ");
    if (left >= 60) n = put(b, putn(b, n, left / 60), " h ");
    n = put(b, putn(b, n, left % 60), " min");
    fig_text(FIG_T_BODY_MEDIUM, b, n, 233, 182, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    for (int i = 0; i < 6; i++) {
        float y = 242 + 32 * i;
        int ink = i == next ? FIG_C_ON_PRIMARY_CONTAINER : at[i] <= now ? FIG_C_OUTLINE : i == 1 ? FIG_C_ON_SURFACE_VARIANT : FIG_C_ON_SURFACE;
        if (i == next) fig_fill_rrect(74, y - 16, 318, 32, 16, FIG_C_PRIMARY_CONTAINER, 1);
        fig_text(FIG_T_BODY_MEDIUM, NAME[i], LEN(NAME[i]), 94, y - 16, FIG_ALIGN_LEFT, ink, 1);
        n = put_time(b, at[i], 1);
        fig_text(FIG_T_BODY_MEDIUM, b, n, 372, y - 16, FIG_ALIGN_RIGHT, ink, 1);
    }
}
