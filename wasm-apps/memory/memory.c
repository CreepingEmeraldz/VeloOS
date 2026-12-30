// Pairs as an installable app: sixteen cards, eight pairs. Turn two over; remember where the others were.
#include "../util.h"

FIG_APP("memory", "Pairs", "9BC2E5", "grid");
FIG_ICON("memory.icon");

#define CELL 72.0f
#define GAP 8.0f
#define X0 (233 - (4 * CELL + 3 * GAP) / 2)
#define Y0 (X0 + 6)
static const int ICON[8] = { FIG_I_TROPHY, FIG_I_BOLT, FIG_I_COFFEE, FIG_I_MUSIC_NOTE, FIG_I_LIGHTBULB, FIG_I_SUNNY, FIG_I_LOCK, FIG_I_PLAY };
static const int TONE[8] = { FIG_C_WARNING, FIG_C_TERTIARY, FIG_C_SUCCESS, FIG_C_ERROR, FIG_C_PRIMARY, FIG_C_WARNING, FIG_C_ERROR, FIG_C_SUCCESS };
static int card[16], up[16], a = -1, b2 = -1, moves, best, found; // up: 0 down, 1 turned, 2 found
static spring_t turn[16];
static double back;

static void show(void) { if (found == 8) fig_edge_button(FIG_S("Again"), 0); else fig_edge_button("", 0, 0); }
static void deal(void)
{
    uint32_t s = (uint32_t)(int64_t)(fig_now() * 1e6) | 1;
    for (int i = 0; i < 16; i++) { card[i] = i / 2; up[i] = 0; turn[i] = (spring_t){ 0, 0, 0 }; }
    for (int i = 15; i > 0; i--) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; int j = (int)((s >> 8) % (uint32_t)(i + 1)), t = card[i]; card[i] = card[j]; card[j] = t; }
    a = b2 = -1; moves = found = 0; back = 0; show();
}
FIG_EXPORT(enter) void enter(void) { best = load_int("best", 0, 0, 999); if (!moves || found == 8) deal(); else show(); }
static void hide(void) { if (b2 < 0) return; up[a] = up[b2] = 0; turn[a].to = turn[b2].to = 0; a = b2 = -1; }
FIG_EXPORT(step) void step(float dt)
{
    if (b2 >= 0 && fig_now() > back) hide();
    for (int i = 0; i < 16; i++) spring(&turn[i], dt, 420, 0.9f);
}
FIG_EXPORT(tap) void tap(float x, float y)
{
    int c = (int)floorf((x - X0) / (CELL + GAP)), r = (int)floorf((y - Y0) / (CELL + GAP)), i = r * 4 + c;
    if (found == 8 || c < 0 || c > 3 || r < 0 || r > 3) return;
    hide();
    if (up[i]) return;
    up[i] = 1; turn[i].to = 1; fig_sfx(FIG_SFX_CLICK);
    if (a < 0) { a = i; return; }
    moves++;
    if (card[a] == card[i]) {
        up[a] = up[i] = 2; a = -1; found++; fig_vibrate(60, 0.8f);
        if (found == 8) { if (!best || moves < best) save_int("best", best = moves); fig_sfx(FIG_SFX_SUCCESS); show(); }
    } else { b2 = i; back = fig_now() + 0.9; }
}
FIG_EXPORT(edge_tap) void edge_tap(void) { deal(); fig_sfx(FIG_SFX_START); }
FIG_EXPORT(draw) void draw(void)
{
    char b[24]; int n;
    if (found == 8 && turn[0].v > 0.98f) {
        fig_icon(FIG_I_TROPHY, 233, 112, 72, FIG_C_WARNING, 1);
        fig_text(FIG_T_TITLE_LARGE, FIG_S("All found"), 233, 164, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
        fig_text(FIG_T_TITLE_SMALL, b, put(b, putn(b, 0, moves), " moves"), 233, 222, FIG_ALIGN_CENTER, FIG_C_PRIMARY, 1);
        fig_text(FIG_T_BODY_MEDIUM, b, putn(b, put(b, 0, "Best "), best), 233, 266, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        return;
    }
    n = putn(b, 0, moves);
    fig_text(FIG_T_TITLE_SMALL, b, n, 233, 42, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    for (int i = 0; i < 16; i++) {
        float t = turn[i].v, w = fabsf(1 - 2 * t) * CELL, x = X0 + i % 4 * (CELL + GAP) + CELL / 2, y = Y0 + i / 4 * (CELL + GAP);
        if (w < 6) w = 6;
        fig_fill_rrect(x - w / 2, y, w, CELL, w < 40 ? w / 2 : 20, t < 0.5f ? FIG_C_PRIMARY_CONTAINER : FIG_C_SURFACE_CONTAINER_HIGH, up[i] == 2 && t > 0.98f ? 0.6f : 1);
        if (t > 0.7f) fig_icon(ICON[card[i]], x, y + CELL / 2, 44, TONE[card[i]], 1);
        else if (t < 0.3f) fig_fill_circle(x, y + CELL / 2, 7, FIG_C_PRIMARY, 0.5f);
    }
}
