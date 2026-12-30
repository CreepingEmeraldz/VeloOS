// Metronome as an installable app: 40 to 220 beats a minute on the crown, a buzz a beat, a stronger one on the first.
#include "../util.h"

FIG_APP("metronome", "Metronome", "FFB0CF", "music_note");
FIG_ICON("metronome.icon");

static int bpm, beats, on, beat;                                // beats in a bar
static double due;
static float dragged;
static double taps[4]; static int ntaps;

static void show(void)
{
    char b[8];
    fig_top_bar(b, put(b, putn(b, 0, beats), beats == 6 ? "/8" : "/4"), 0, 0);
    if (on) fig_edge_button(FIG_S("Stop"), 0); else fig_edge_button(FIG_S("Start"), 0);
    fig_keep_on(on);
}
FIG_EXPORT(enter) void enter(void) { bpm = load_int("bpm", 100, 40, 220); beats = load_int("beats", 4, 2, 6); on = ntaps = 0; show(); }
static void set(int v) { v = v < 40 ? 40 : v > 220 ? 220 : v; if (v != bpm) { bpm = v; fig_sfx(FIG_SFX_CLICK); } }
FIG_EXPORT(edge_tap) void edge_tap(void) { on = !on; if (on) { due = fig_now(); beat = -1; } save_int("bpm", bpm); show(); }
FIG_EXPORT(step) void step(float dt)
{
    (void)dt;
    if (!on || fig_now() < due) return;
    due += 60.0 / bpm;
    if (due < fig_now()) due = fig_now() + 60.0 / bpm;          // (held up: no beats in a burst)
    beat = (beat + 1) % beats;
    fig_vibrate(beat ? 25 : 55, beat ? 0.6f : 1);
}
FIG_EXPORT(rotary) int rotary(int d) { set(bpm + d); return 1; }
FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    if (!axis) return 0;
    if (phase == FIG_DRAG_BEGIN) dragged = 0;
    int k = (int)((dragged - dy) / 8);
    if (k) { set(bpm + k); dragged = dy; }
    if (phase == FIG_DRAG_END) save_int("bpm", bpm);
    return 1;
}
FIG_EXPORT(tap) void tap(float x, float y)                      // tapped in time: four taps give the speed
{
    double now = fig_now();
    (void)x; (void)y;
    if (ntaps && now - taps[ntaps - 1] > 1.8) ntaps = 0;
    if (ntaps == 4) { memmove(taps, taps + 1, 3 * sizeof *taps); ntaps = 3; }
    taps[ntaps++] = now;
    if (ntaps >= 3) set((int)(60 * (ntaps - 1) / (taps[ntaps - 1] - taps[0]) + 0.5));
}
FIG_EXPORT(menu_count) int menu_count(int m) { (void)m; return 4; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    static const char *const L[] = { "2/4", "3/4", "4/4", "6/8" }; static const int N[] = { 2, 3, 4, 6 }; (void)m;
    fig_menu_row(L[i], 3, FIG_S(""), 0);
    return FIG_ROW_CHOICE | (N[i] == beats ? FIG_ROW_ON : 0);
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i) { static const int N[] = { 2, 3, 4, 6 }; (void)m; save_int("beats", beats = N[i]); beat = -1; show(); }
FIG_EXPORT(draw) void draw(void)
{
    char b[8]; int n = putn(b, 0, bpm);
    float a = 150 + 240.0f * (bpm - 40) / 180;
    fig_arc(233, 233, 214, 12, 150, 390, FIG_C_TRACK, 1);
    fig_arc(233, 233, 214, 12, 150, a > 151 ? a : 151, FIG_C_PRIMARY, 1);
    const char *w = bpm < 60 ? "Largo" : bpm < 76 ? "Adagio" : bpm < 108 ? "Andante" : bpm < 120 ? "Moderato" : bpm < 156 ? "Allegro" : bpm < 176 ? "Vivace" : "Presto";
    fig_text(FIG_T_TITLE_SMALL, w, LEN(w), 233, 108, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, b, n, 233, 188, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    for (int i = 0; i < beats; i++) {
        float x = 233 + (i - (beats - 1) / 2.0f) * 44; int now = on && i == beat;
        fig_fill_circle(x, 278, now ? 16 : 10, now ? (i ? FIG_C_PRIMARY : FIG_C_TERTIARY) : FIG_C_SURFACE_CONTAINER_HIGH, 1);
    }
    fig_text(FIG_T_BODY_SMALL, FIG_S("Turn the crown, or tap"), 233, 312, FIG_ALIGN_CENTER, FIG_C_OUTLINE, 1);
}
