// Water as an installable app: the glasses you drank today against your goal, and the last seven days.
#include "../util.h"

FIG_APP("water", "Water", "9BC2E5", "add");
FIG_ICON("water.icon");

static struct { int day, n[7]; } D;                             // n[0] today … n[6] six days ago
#define WATER FIG_RGB(0x1F6FB8)                                  // (what is in the glass)
static int goal, held;
static spring_t fill;
static const char DAY[] = "SMTWTFS";

static int days(int d)                                          // yyyymmdd as a count of days
{
    int y = d / 10000, m = d / 100 % 100;
    if (m < 3) { y--; m += 12; }
    return 365 * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d % 100;
}
static void save(void) { fig_store_put(FIG_S("days"), &D, sizeof D); }
static void roll(void)                                          // a new day: today moves back
{
    int d = fig_date();
    if (!d || d == D.day) return;
    int by = D.day ? days(d) - days(D.day) : 0;
    if (by > 0) for (int i = 6; i >= 0; i--) D.n[i] = i >= by ? D.n[i - by] : 0;
    D.day = d;
    save();
}
static void show(void)
{
    char b[16];
    fig_top_bar(b, putn(b, put(b, 0, "Goal "), goal), 0, 0);
    fig_edge_button(FIG_S("Add glass"), 0);
    fill.to = D.n[0] >= goal ? 1 : (float)D.n[0] / goal;
}
FIG_EXPORT(enter) void enter(void)
{
    if (fig_store_get(FIG_S("days"), &D, sizeof D) != (int)sizeof D) memset(&D, 0, sizeof D);
    goal = load_int("goal", 8, 4, 16);
    roll(); show();
    fill.v = fill.to;
}
FIG_EXPORT(step) void step(float dt) { int was = D.day; roll(); if (was != D.day) show(); spring(&fill, dt, 160, 0.8f); }
FIG_EXPORT(edge_tap) void edge_tap(void)
{
    if (D.n[0] < 99) D.n[0]++;
    save(); show();
    if (D.n[0] == goal) { fig_sfx(FIG_SFX_SUCCESS); fig_vibrate(200, 0.8f); fig_confirm(1, FIG_S("Goal reached")); } else fig_sfx(FIG_SFX_CLICK);
}
static int on_minus(float x, float y) { x -= 86; y -= 210; return x * x + y * y < 48 * 48; }
FIG_EXPORT(press) void press(float x, float y, int down) { held = down && on_minus(x, y); }
FIG_EXPORT(tap) void tap(float x, float y) { if (on_minus(x, y) && D.n[0]) { D.n[0]--; save(); show(); fig_sfx(FIG_SFX_CLICK); } }
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 7; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[16], c[16]; int g = 4 + 2 * i; (void)m;
    fig_menu_row(b, put(b, putn(b, 0, g), " glasses"), c, put(c, put2(c, put(c, putn(c, 0, g / 4), "."), g * 25 % 100), " L"), 0);
    return FIG_ROW_CHOICE | (g == goal ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { (void)m; save_int("goal", goal = 4 + 2 * i); show(); }

FIG_EXPORT(draw) void draw(void)
{
    char b[24]; int n;
    float f = fill.v < 0 ? 0 : fill.v > 1.05f ? 1.05f : fill.v;
    // the glass: 104 × 136, its water from the bottom
    fig_fill_rrect(181, 90, 104, 138, 28, FIG_C_SURFACE_CONTAINER_HIGH, 1);
    if (f > 0.01f) { float h = 126 * (f > 1 ? 1 : f); if (h < 24) h = 24; fig_fill_rrect(187, 222 - h, 92, h, h < 44 ? h / 2 : 22, WATER, 1); }
    n = putn(b, 0, D.n[0]);
    fig_text(FIG_T_DISPLAY_LARGE, b, n, 233, 160, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_fill_circle(86, 210, 34, held ? FIG_C_SURFACE_CONTAINER_HIGH : FIG_C_SURFACE_CONTAINER, 1);
    fig_icon(FIG_I_REMOVE, 86, 210, 36, D.n[0] ? FIG_C_ON_SURFACE : FIG_C_OUTLINE, 1);
    n = D.n[0] >= goal ? put(b, 0, "Goal reached") : put(b, putn(b, 0, goal - D.n[0]), " to go");
    fig_text(FIG_T_BODY_MEDIUM, b, n, 233, 236, FIG_ALIGN_CENTER, D.n[0] >= goal ? FIG_C_SUCCESS : FIG_C_ON_SURFACE_VARIANT, 1);
    int wd = D.day ? (days(D.day) + 2) % 7 : 0;                 // 0: Sunday
    for (int i = 0; i < 7; i++) {                               // the week, today at the right
        int v = D.n[6 - i], k = (wd - (6 - i) + 7) % 7;
        float x = 107 + 42 * i, h = v >= goal ? 34 : 34.0f * v / goal;
        if (h && h < 8) h = 8;
        fig_fill_rrect(x - 7, 280, 14, 34, 7, FIG_C_SURFACE_CONTAINER, 1);
        if (h) fig_fill_rrect(x - 7, 314 - h, 14, h, h < 14 ? h / 2 : 7, v >= goal ? FIG_C_SUCCESS : FIG_C_PRIMARY, 1);
        fig_text(FIG_T_BODY_SMALL, DAY + k, 1, x, 331, FIG_ALIGN_MIDDLE, i == 6 ? FIG_C_ON_SURFACE : FIG_C_OUTLINE, 1);
    }
}
