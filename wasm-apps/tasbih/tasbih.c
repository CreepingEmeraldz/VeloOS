// Tasbih as an installable app: a tap anywhere (or the crown) counts, with a buzz at the end of each round. After prayer
// goes through its three phrases by itself.
#include "../util.h"

FIG_APP("tasbih", "Tasbih", "8AD7A7", "add");
FIG_ICON("tasbih.icon");

static const char *const PH[] = { "سبحان الله", "الحمد لله", "الله أكبر", "لا إله إلا الله", "أستغفر الله", "اللهم صل على محمد" };
#define NPH 6
static int mode, stage, count, total, day;                      // mode 0: after prayer (33, 33, 34); 1…6: one phrase, 100 a round
static spring_t ring, pop = { 1, 1, 0 };
static double saveAt = -1;

static int round_n(void) { return mode ? 100 : stage == 2 ? 34 : 33; }
static const char *phrase(void) { return PH[mode ? mode - 1 : stage]; }
static void show(void) { if (mode) fig_top_bar(PH[mode - 1], LEN(PH[mode - 1]), 0, 0); else fig_top_bar(FIG_S("After prayer"), 0, 0); }
static void save(void) { int v[] = { mode, stage, count, total, day }; fig_store_put(FIG_S("state"), v, sizeof v); saveAt = -1; }
FIG_EXPORT(enter) void enter(void)
{
    int v[5], d = fig_date();
    if (fig_store_get(FIG_S("state"), v, sizeof v) == (int)sizeof v && v[0] >= 0 && v[0] <= NPH && v[1] >= 0 && v[1] < 3) { mode = v[0]; stage = v[1]; count = v[2]; total = v[3]; day = v[4]; }
    if (d && d != day) { day = d; total = 0; }
    ring.v = ring.to = (float)count / round_n();
    show();
}
static void one(void)
{
    if (count >= round_n()) { count = 0; if (!mode) stage = (stage + 1) % 3; ring.v = 0; }
    count++; total++;
    ring.to = (float)count / round_n();
    pop.v = 1.12f; pop.to = 1;
    if (count == round_n()) { fig_vibrate(!mode && stage == 2 ? 600 : 260, 1); fig_sfx(FIG_SFX_SUCCESS); } else fig_vibrate(25, 0.6f);
    saveAt = fig_now() + 1;
}
FIG_EXPORT(tap) void tap(float x, float y) { (void)x; (void)y; one(); }
FIG_EXPORT(rotary) int rotary(int d) { if (d > 0) one(); return 1; }
FIG_EXPORT(step) void step(float dt) { spring(&ring, dt, 300, 0.9f); spring(&pop, dt, 500, 0.7f); if (saveAt >= 0 && fig_now() >= saveAt) save(); }
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return NPH + 2; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    (void)m;
    if (i == NPH + 1) { fig_menu_row(FIG_S("Start again"), FIG_S(""), FIG_I_RESTART); return FIG_ROW_ACTION | FIG_ROW_APART; }
    if (!i) fig_menu_row(FIG_S("After prayer"), FIG_S("33, 33, 34"), 0); else fig_menu_row(PH[i - 1], LEN(PH[i - 1]), FIG_S("100"), 0);
    return FIG_ROW_CHOICE | (i == mode ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { (void)m; if (i <= NPH) mode = i; stage = count = 0; ring.to = 0; show(); save(); }
FIG_EXPORT(draw) void draw(void)
{
    char b[24]; int n;
    fig_arc(233, 233, 196, 16, 0, 360, FIG_C_TRACK, 1);
    if (ring.v > 0.004f) fig_arc(233, 233, 196, 16, -90, -90 + 360 * (ring.v > 1 ? 1 : ring.v), count == round_n() ? FIG_C_SUCCESS : FIG_C_PRIMARY, 1);
    fig_text(FIG_T_DISPLAY_SMALL, phrase(), LEN(phrase()), 233, 142, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    n = putn(b, 0, count);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, b, n, 233, 240, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, pop.v > 1.02f ? 0.8f : 1);
    n = putn(b, put(b, 0, "of "), round_n());
    fig_text(FIG_T_TITLE_SMALL, b, n, 233, 304, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    if (!mode) for (int i = 0; i < 3; i++) fig_fill_circle(211 + 22 * i, 358, 6, i < stage || (i == stage && count == round_n()) ? FIG_C_SUCCESS : i == stage ? FIG_C_PRIMARY : FIG_C_SURFACE_CONTAINER_HIGH, 1);
    n = put(b, putn(b, 0, total), " today");
    fig_text(FIG_T_BODY_SMALL, b, n, 233, 374, FIG_ALIGN_CENTER, FIG_C_OUTLINE, 1);
}
