// Snake as an installable app: swipe to turn, or turn the crown (each click a quarter). It eats, grows and gets faster;
// the edges wrap round.
#include "../util.h"

FIG_APP("snake", "Snake", "8AD7A7", "play");
FIG_ICON("snake.icon");

#define N 15
#define CELL 20.0f
#define X0 (233 - N * CELL / 2)
#define Y0 (225 - N * CELL / 2)
static unsigned char at[N * N];                                 // cells, the head first
static int len, dir, turns[2], nturns, food, score, best, on, over, turned;
static double next;
static uint32_t seed;
static const signed char DX[] = { 1, 0, -1, 0 }, DY[] = { 0, 1, 0, -1 };

static void show(void)
{
    if (on) fig_edge_button("", 0, 0); else if (over) fig_edge_button(FIG_S("Again"), 0); else fig_edge_button(FIG_S("Play"), 0);
    fig_keep_on(on);
}
static void feed(void)
{
    for (;;) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        food = (int)((seed >> 8) % (N * N));
        int in = 0, x = food % N, y = food / N;
        for (int i = 0; i < len; i++) in |= at[i] == food;
        if (!in && (x - 7) * (x - 7) + (y - 7) * (y - 7) < 82) return;   // (not in a corner, where the glass ends)
    }
}
static void start(void)
{
    seed = (uint32_t)(int64_t)(fig_now() * 1e6) | 1;
    len = 4; dir = nturns = score = over = 0; on = 1;
    for (int i = 0; i < len; i++) at[i] = (unsigned char)(7 * N + 6 - i);
    feed(); next = fig_now() + 0.5;
    show(); fig_sfx(FIG_SFX_START);
}
FIG_EXPORT(enter) void enter(void) { best = load_int("best", 0, 0, 9999); on = over = 0; len = 0; fig_swipe_content(1); show(); }
static void turn(int d)
{
    int last = nturns ? turns[nturns - 1] : dir;
    if (!on || nturns == 2 || d == last || d == (last + 2) % 4) return;
    turns[nturns++] = d;
}
FIG_EXPORT(step) void step(float dt)
{
    (void)dt;
    if (!on || fig_now() < next) return;
    float wait = 0.24f - score * 0.004f;
    next = fig_now() + (wait < 0.1f ? 0.1f : wait);
    if (nturns) { dir = turns[0]; turns[0] = turns[1]; nturns--; }
    int x = (at[0] % N + DX[dir] + N) % N, y = (at[0] / N + DY[dir] + N) % N, to = y * N + x, ate = to == food;
    for (int i = 0; i < len - !ate; i++) if (at[i] == to) {
        on = 0; over = 1;
        if (score > best) save_int("best", best = score);
        fig_sfx(FIG_SFX_FAILURE); fig_vibrate(300, 1); show();
        return;
    }
    if (ate && len < N * N / 2) len++;
    memmove(at + 1, at, (size_t)(len - 1));
    at[0] = (unsigned char)to;
    if (ate) { score++; feed(); fig_vibrate(30, 0.7f); fig_sfx(FIG_SFX_CLICK); }
}
FIG_EXPORT(edge_tap) void edge_tap(void) { if (!on) start(); }
FIG_EXPORT(rotary) int rotary(int d) { turn(((nturns ? turns[nturns - 1] : dir) + (d > 0 ? 1 : 3)) % 4); return 1; }
FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    (void)v;
    if (phase == FIG_DRAG_BEGIN) turned = 0;
    if (!turned && (fabsf(dx) > 18 || fabsf(dy) > 18)) { turned = 1; turn(axis ? (dy > 0 ? 1 : 3) : dx > 0 ? 0 : 2); }
    return 1;
}
FIG_EXPORT(draw) void draw(void)
{
    char b[24]; int n;
    if (!on && !over) {
        fig_text(FIG_T_DISPLAY_SMALL, FIG_S("Snake"), 233, 120, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);
        for (int i = 0; i < 6; i++) fig_fill_rrect(143 + 26 * i, i > 3 ? 186 : 212, 24, 24, 8, i == 5 ? FIG_C_PRIMARY : FIG_C_PRIMARY_DIM, 1);
        fig_fill_circle(337, 198, 10, FIG_C_ERROR, 1);
        fig_text(FIG_T_BODY_MEDIUM, FIG_S("Swipe, or turn the crown"), 233, 262, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        if (best) fig_text(FIG_T_BODY_MEDIUM, b, putn(b, put(b, 0, "Best "), best), 233, 300, FIG_ALIGN_CENTER, FIG_C_OUTLINE, 1);
        return;
    }
    float a = over ? 0.3f : 1;
    fig_fill_rrect(X0 - 6, Y0 - 6, N * CELL + 12, N * CELL + 12, 28, FIG_C_SURFACE_CONTAINER_LOW, a);
    for (int i = len - 1; i >= 0; i--) fig_fill_rrect(X0 + at[i] % N * CELL + 1, Y0 + at[i] / N * CELL + 1, CELL - 2, CELL - 2, 6, i ? FIG_C_PRIMARY_DIM : FIG_C_PRIMARY, a);
    fig_fill_circle(X0 + food % N * CELL + CELL / 2, Y0 + food / N * CELL + CELL / 2, 8, FIG_C_ERROR, a);
    n = putn(b, 0, score);
    if (!over) fig_text(FIG_T_TITLE_SMALL, b, n, 233, 42, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    else {
        fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Game over"), 233, 118, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
        fig_text(FIG_T_NUMERAL_MEDIUM, b, n, 233, 206, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);
        fig_text(FIG_T_BODY_MEDIUM, b, putn(b, put(b, 0, "Best "), best), 233, 256, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    }
}
