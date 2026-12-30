// Dice as an installable app: one to four dice, or a coin. A tap, the button or a shake of the wrist throws them.
#include "../util.h"

FIG_APP("dice", "Dice", "FA674F", "grid");
FIG_ICON("dice.icon");

static int many, face[4] = { 5, 3, 1, 6 }, rolling;             // many 0: a coin
static float t, next, was[3];
static uint32_t seed;
static const float AT[4][4][2] = { { { 233, 176 } }, { { 163, 184 }, { 303, 184 } }, { { 233, 140 }, { 163, 272 }, { 303, 272 } }, { { 163, 140 }, { 303, 140 }, { 163, 272 }, { 303, 272 } } };

static int rnd(int n)
{
    if (!seed) seed = (uint32_t)(int64_t)(fig_now() * 1e6) | 1;
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return (int)((seed >> 8) % (uint32_t)n);
}
static void show(void)
{
    char b[12]; int n = many ? put(b, putn(b, 0, many), many == 1 ? " die" : " dice") : put(b, 0, "Coin");
    fig_top_bar(b, n, 0, 0);
    if (many) fig_edge_button(FIG_S("Roll"), 0); else fig_edge_button(FIG_S("Flip"), 0);
}
static void roll(void) { if (rolling) return; seed ^= (uint32_t)(int64_t)(fig_now() * 1e6); rolling = 1; t = next = 0; fig_sfx(FIG_SFX_START); }
FIG_EXPORT(enter) void enter(void) { many = load_int("many", 2, 0, 4); rolling = 0; fig_imu_start(30); memset(was, 0, sizeof was); show(); }
FIG_EXPORT(step) void step(float dt)
{
    float a[3];
    if (!rolling && fig_imu_get(a, sizeof a) == 1) {
        float d = fabsf(a[0] - was[0]) + fabsf(a[1] - was[1]) + fabsf(a[2] - was[2]);
        if (d > 2.6f && (was[0] || was[1] || was[2])) roll();
        memcpy(was, a, sizeof a);
    }
    if (!rolling) return;
    t += dt;
    if (t < next) return;
    for (int i = 0; i < 4; i++) face[i] = 1 + rnd(6);
    if (t >= 0.75f) { rolling = 0; fig_vibrate(90, 0.9f); fig_sfx(FIG_SFX_SUCCESS); }
    else next = t + 0.06f + t * 0.12f;                          // slower to its end
}
FIG_EXPORT(edge_tap) void edge_tap(void) { roll(); }
FIG_EXPORT(tap) void tap(float x, float y) { (void)x; (void)y; roll(); }
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 5; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[12]; (void)m; int k = (i + 1) % 5;
    fig_menu_row(b, k ? put(b, putn(b, 0, k), k == 1 ? " die" : " dice") : put(b, 0, "Coin"), FIG_S(""), 0);
    return FIG_ROW_CHOICE | (k == many ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { (void)m; save_int("many", many = (i + 1) % 5); show(); }
static void die(float cx, float cy, float s, int v)
{
    fig_fill_rrect(cx - s / 2, cy - s / 2, s, s, s * 0.24f, FIG_C_PRIMARY, 1);
    static const unsigned short BITS[7] = { 0, 0x010, 0x044, 0x054, 0x145, 0x155, 0x16D };   // a 3 × 3 grid's bits
    for (int k = 0; k < 9; k++) if (BITS[v] >> k & 1) fig_fill_circle(cx + (k % 3 - 1) * s * 0.27f, cy + (k / 3 - 1) * s * 0.27f, s * 0.09f, FIG_C_ON_PRIMARY, 1);
}
FIG_EXPORT(draw) void draw(void)
{
    char b[16];
    if (!many) {
        int h = face[0] > 3;
        fig_fill_circle(233, 205, 104, FIG_C_WARNING, 1);
        fig_fill_circle(233, 205, 88, FIG_C_BACKGROUND, 0.14f);
        fig_icon(h ? FIG_I_TROPHY : FIG_I_BOLT, 233, 205, 96, FIG_C_BACKGROUND, 1);
        if (!rolling) { const char *s = h ? "Heads" : "Tails"; fig_text(FIG_T_TITLE_MEDIUM, s, LEN(s), 233, 332, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1); }
        return;
    }
    float s = many == 1 ? 168 : 118; int sum = 0;
    for (int i = 0; i < many; i++) { die(AT[many - 1][i][0], AT[many - 1][i][1] + (many > 2 ? -4 : 0), s, face[i]); sum += face[i]; }
    if (!rolling && many <= 2) fig_text(FIG_T_DISPLAY_SMALL, b, putn(b, 0, sum), 233, 304, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    if (!rolling && many == 3) fig_text(FIG_T_TITLE_LARGE, b, putn(b, 0, sum), 356, 140, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    if (!rolling && many == 4) { fig_fill_circle(233, 202, 30, FIG_C_BACKGROUND, 1); fig_text(FIG_T_TITLE_MEDIUM, b, putn(b, 0, sum), 233, 202, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1); }
}
