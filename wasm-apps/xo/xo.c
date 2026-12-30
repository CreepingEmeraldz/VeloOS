// X O as an installable app: against the watch (easy, or one that never loses) or two people on one watch.
#include "../util.h"

FIG_APP("xo", "X O", "FACD35", "close");
FIG_ICON("xo.icon");

#define CELL 84.0f
#define X0 (233 - 1.5f * CELL)
#define Y0 (188 - 1.5f * CELL)
static int g[9], turn, level, won[3], over, line = -1;          // 1: X, 2: O; won: draws, X, O
static double think;
static uint32_t seed;
static const int L[8][3] = { { 0, 1, 2 }, { 3, 4, 5 }, { 6, 7, 8 }, { 0, 3, 6 }, { 1, 4, 7 }, { 2, 5, 8 }, { 0, 4, 8 }, { 2, 4, 6 } };
static const char *const LV[] = { "Easy", "Hard", "Two people" };

static int winner(int *l) { for (int i = 0; i < 8; i++) if (g[L[i][0]] && g[L[i][0]] == g[L[i][1]] && g[L[i][0]] == g[L[i][2]]) { if (l) *l = i; return g[L[i][0]]; } return 0; }
static int full(void) { for (int i = 0; i < 9; i++) if (!g[i]) return 0; return 1; }
static int look(int who, int depth, int *best)                  // the watch is O: 10 - depth when it wins
{
    int w = winner(0);
    if (w) return w == 2 ? 10 - depth : depth - 10;
    if (full()) return 0;
    int top = who == 2 ? -99 : 99;
    for (int i = 0; i < 9; i++) if (!g[i]) {
        g[i] = who; int v = look(3 - who, depth + 1, 0); g[i] = 0;
        if (who == 2 ? v > top : v < top) { top = v; if (best) *best = i; }
    }
    return top;
}
static void show(void) { fig_top_bar(LV[level], LEN(LV[level]), 0, 0); if (over) fig_edge_button(FIG_S("Again"), 0); else fig_edge_button("", 0, 0); }
static void fresh(void) { memset(g, 0, sizeof g); turn = 1; over = 0; line = -1; show(); }
FIG_EXPORT(enter) void enter(void) { level = load_int("level", 1, 0, 2); fresh(); }
static void play(int i)
{
    g[i] = turn; turn = 3 - turn;
    int w = winner(&line);
    if (w || full()) {
        over = 1; won[w]++; show();
        fig_sfx(!w ? FIG_SFX_CLICK : w == 2 && level < 2 ? FIG_SFX_FAILURE : FIG_SFX_SUCCESS); fig_vibrate(150, 0.8f);
    } else { fig_sfx(FIG_SFX_CLICK); if (turn == 2 && level < 2) think = fig_now() + 0.45; }
}
FIG_EXPORT(step) void step(float dt)
{
    int i = 0; (void)dt;
    if (over || level == 2 || turn != 2 || fig_now() < think) return;
    int n = 0; for (int k = 0; k < 9; k++) n += !!g[k];
    if (!seed) seed = (uint32_t)(int64_t)(fig_now() * 1e6) | 1;
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    if (n == 1) i = g[4] ? (int)(seed >> 8 & 1) * 6 + (int)(seed >> 9 & 1) * 2 : 4;   // (the first answer is known)
    else if (!level && seed % 5 < 3) { do i = (int)((seed = seed * 1664525u + 1013904223u) >> 16) % 9; while (g[i]); }
    else look(2, 0, &i);
    play(i);
}
FIG_EXPORT(tap) void tap(float x, float y)
{
    int c = (int)floorf((x - X0) / CELL), r = (int)floorf((y - Y0) / CELL);
    if (over || c < 0 || c > 2 || r < 0 || r > 2 || g[r * 3 + c] || (level < 2 && turn == 2)) return;
    play(r * 3 + c);
}
FIG_EXPORT(edge_tap) void edge_tap(void) { if (over) { fresh(); fig_sfx(FIG_SFX_START); } }
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 3; }
FIG_EXPORT(menu_item) int menu_item(int m, int i) { (void)m; fig_menu_row(LV[i], LEN(LV[i]), FIG_S(""), 0); return FIG_ROW_CHOICE | (i == level ? FIG_ROW_ON : 0); }
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { (void)m; save_int("level", level = i); memset(won, 0, sizeof won); fresh(); }
FIG_EXPORT(draw) void draw(void)
{
    char b[40]; int n;
    for (int i = 0; i < 9; i++) {
        float x = X0 + (i % 3 + 0.5f) * CELL, y = Y0 + (i / 3 + 0.5f) * CELL;
        int hit = line >= 0 && (L[line][0] == i || L[line][1] == i || L[line][2] == i);
        fig_fill_rrect(x - 38, y - 38, 76, 76, 22, hit ? FIG_C_PRIMARY_CONTAINER : FIG_C_SURFACE_CONTAINER, 1);
        if (g[i] == 1) { fig_line(x - 18, y - 18, x + 18, y + 18, 10, FIG_C_PRIMARY, 1); fig_line(x + 18, y - 18, x - 18, y + 18, 10, FIG_C_PRIMARY, 1); }
        else if (g[i] == 2) fig_arc(x, y, 20, 10, 0, 360, FIG_C_ON_SURFACE, 1);
    }
    int w = line >= 0 ? g[L[line][0]] : 0;
    if (over) n = put(b, 0, !w ? "A draw" : level == 2 ? (w == 1 ? "X wins" : "O wins") : w == 1 ? "You win" : "The watch wins");
    else if (won[0] + won[1] + won[2]) n = putn(b, put(b, putn(b, put(b, 0, "X "), won[1]), "  \u00B7  O "), won[2]);
    else n = put(b, 0, level == 2 ? (turn == 1 ? "X\u2019s turn" : "O\u2019s turn") : "You are X");
    fig_text(FIG_T_LABEL_SMALL, b, n, 233, over ? 333 : 346, FIG_ALIGN_MIDDLE, over ? FIG_C_ON_SURFACE : FIG_C_ON_SURFACE_VARIANT, 1);
}
