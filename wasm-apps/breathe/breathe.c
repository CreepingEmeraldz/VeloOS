// Breathe as an installable app: a circle to breathe with, a buzz at each turn so the eyes can stay shut, and how long
// is left round the rim. Three patterns and three lengths in the top bar's menu.
#include "../util.h"

FIG_APP("breathe", "Breathe", "8AD7A7", "target");
FIG_ICON("breathe.icon");

static const struct { const char *name, *sub; int s[4]; } P[] = {   // in, hold, out, hold (seconds)
    { "Calm", "In 4, out 6", { 4, 0, 6, 0 } }, { "Box", "4, 4, 4, 4", { 4, 4, 4, 4 } }, { "Sleep", "4, 7, 8", { 4, 7, 8, 0 } },
};
static const int MIN[] = { 1, 2, 3, 5 };
static const char *const SAY[] = { "Breathe in", "Hold", "Breathe out", "Hold" };
static int pat, len, on, stage, finished;
static float t, all;                                            // in this stage; in the whole of it
static float size;                                              // 0 breathed out … 1 in

static void show(void)
{
    fig_top_bar(P[pat].name, LEN(P[pat].name), 0, 0);
    if (on) fig_edge_button(FIG_S("Stop"), 0); else fig_edge_button(FIG_S("Start"), 0);
    fig_keep_on(on);
}
static void stop(int whole) { on = 0; finished = whole; size = 0; show(); }
static void turn(int s) { stage = s; t = 0; fig_vibrate(s == 0 ? 60 : s == 2 ? 120 : 30, s & 1 ? 0.4f : 0.7f); }
FIG_EXPORT(enter) void enter(void) { pat = load_int("pattern", 0, 0, 2); len = load_int("minutes", 1, 0, 3); stop(0); }
FIG_EXPORT(edge_tap) void edge_tap(void)
{
    if (on) { stop(0); fig_sfx(FIG_SFX_CLICK); return; }
    on = 1; all = 0; finished = 0; size = 0;
    show();
    fig_sfx(FIG_SFX_START);
    turn(0);
}
FIG_EXPORT(step) void step(float dt)
{
    if (!on) return;
    if (dt > 0.1f) dt = 0.1f;
    t += dt; all += dt;
    if (t >= P[pat].s[stage]) {
        int s = stage;
        do s = (s + 1) % 4; while (!P[pat].s[s]);
        if (!s && all >= MIN[len] * 60) { stop(1); fig_vibrate(400, 0.8f); fig_sfx(FIG_SFX_SUCCESS); return; }   // (a whole breath)
        turn(s);
    }
    float k = t / P[pat].s[stage];
    k = k * k * (3 - 2 * k);
    size = stage == 0 ? k : stage == 1 ? 1 : stage == 2 ? 1 - k : 0;
}
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 4; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[16];
    if (m) { fig_menu_row(b, put(b, putn(b, 0, MIN[i]), " min"), FIG_S(""), 0); return FIG_ROW_CHOICE | (i == len ? FIG_ROW_ON : 0); }
    if (i == 3) { fig_menu_row(FIG_S("Length"), b, put(b, putn(b, 0, MIN[len]), " min"), FIG_I_TIMER); return FIG_ROW_OPENS(1) | FIG_ROW_APART; }
    fig_menu_row(P[i].name, LEN(P[i].name), P[i].sub, LEN(P[i].sub), 0);
    return FIG_ROW_CHOICE | (i == pat ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    if (m) save_int("minutes", len = i); else if (i < 3) save_int("pattern", pat = i); else return;
    stop(0);
}
FIG_EXPORT(draw) void draw(void)
{
    char b[16]; int n;
    float r = 54 + 48 * size;
    if (on) {
        float left = 1 - all / (MIN[len] * 60);
        fig_arc(233, 233, 222, 8, 150, 390, FIG_C_TRACK, 1);
        if (left > 0) fig_arc(233, 233, 222, 8, 150, 150 + (int)(240 * left * 2) / 2.0f, FIG_C_PRIMARY, 1);
    }
    fig_fill_circle(233, 194, r + 14, FIG_C_PRIMARY, 0.16f);
    fig_fill_circle(233, 194, r, FIG_C_PRIMARY_CONTAINER, 1);
    fig_fill_circle(233, 194, r * 0.72f, FIG_C_PRIMARY, 1);
    if (on) {
        n = putn(b, 0, P[pat].s[stage] - (int)t);
        fig_text(FIG_T_DISPLAY_SMALL, b, n, 233, 194, FIG_ALIGN_MIDDLE, FIG_C_ON_PRIMARY, 1);
    }
    const char *s = on ? SAY[stage] : finished ? "Well done" : P[pat].sub;
    fig_text(FIG_T_TITLE_MEDIUM, s, LEN(s), 233, 329, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}
