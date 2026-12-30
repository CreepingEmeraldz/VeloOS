// Chrono: an installable watch face in the manner of a chronograph: batons, a minute track, a sweeping hand's place taken
// by one that steps, and three small dials that are the user's slots (the battery, the steps, the heart rate).
// Build: tools/wasm/build.sh wasm-apps/chrono/chrono.c   Install: bin/figos install wasm-apps/chrono/chrono.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("chrono", "Chrono", "D97757", "timer");
FIG_ICON("chrono.icon");

#define C 233.0f
#define NPAL 6
static const int MAIN[NPAL] = { FIG_RGB(0xFF8A4C), FIG_RGB(0x5AA9FF), FIG_RGB(0x7BD88F), FIG_RGB(0xFF5C6C), FIG_RGB(0xE8C46A), FIG_RGB(0xE8E8E8) };
#define WHITE FIG_RGB(0xF4F4F4)
#define BLACK FIG_C_BACKGROUND

static int shade(int c, int pc) { return FIG_RGB((c >> 16 & 255) * pc / 100 << 16 | (c >> 8 & 255) * pc / 100 << 8 | (c & 255) * pc / 100); }

static float SN[60], CS[60];
FIG_EXPORT(start) void start(void) { for (int i = 0; i < 60; i++) { SN[i] = sinf(i * 0.10471976f); CS[i] = cosf(i * 0.10471976f); } }

static void mark(int i, float r0, float r1, float width, int color) { fig_line(C + SN[i] * r0, C - CS[i] * r0, C + SN[i] * r1, C - CS[i] * r1, width, color, 1); }

/// A hand at `turn` (0…1 clockwise from 12), its lit slot inside a paler edge; hollow: the edge alone.
static void hand(float turn, float r, float width, int edge, int fill)
{
    const float s = sinf(turn * 6.2831853f), c = -cosf(turn * 6.2831853f);
    fig_line(C, C, C + s * 34, C + c * 34, width * 0.45f, edge, 1);
    fig_line(C + s * 34, C + c * 34, C + s * r, C + c * r, width + 6, BLACK, 1);
    fig_line(C + s * 34, C + c * 34, C + s * r, C + c * r, width, edge, 1);
    fig_line(C + s * 38, C + c * 38, C + s * (r - 4), C + c * (r - 4), width - 7, fill, 1);
}

static void track(int main_, int batons, int fine, int all)
{
    for (int i = 0; i < 60; i++) {
        if (i % 5 == 0) mark(i, i % 15 ? 184 : 176, 206, i % 15 ? 9 : 13, i ? batons : main_);
        else if (all) mark(i, 204, 210, 3, fine);
    }
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    const int t = fig_clock();            // since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    const int c = MAIN[fig_face_palette(MAIN, sizeof MAIN)], disc = shade(c, 16), dim = shade(c, 28);
    fig_arc(C, C, 226, 4, 0, 360, FIG_RGB(0x2C2C2C), 1);
    track(c, WHITE, FIG_RGB(0x8A8A8A), 1);
    fig_face_slot(0, 136, C, 92, FIG_S("sys.battery"), c, disc, dim);
    fig_face_slot(1, 330, C, 92, FIG_S("activity.steps"), c, disc, dim);
    fig_face_slot(2, C, 330, 92, FIG_S("heart.app"), c, disc, dim);
    hand((t % 43200) / 43200.0f, 118, 18, WHITE, FIG_RGB(0x3A3A3A));
    hand((t % 3600 / 10) / 360.0f, 172, 14, WHITE, FIG_RGB(0x3A3A3A));     // (a step in 10 s: between them only the thin hand moves)
    const int s = t % 60;
    fig_line(C - SN[s] * 40, C + CS[s] * 40, C + SN[s] * 196, C - CS[s] * 196, 4, c, 1);
    fig_fill_circle(C, C, 11, c, 1);
    fig_fill_circle(C, C, 4, BLACK, 1);
}

/// The always-on display, once a minute: the batons and two hollow hands.
FIG_EXPORT(face_aod) void face_aod(void)
{
    const int t = fig_clock();
    if (t < 0) return;
    const int c = shade(MAIN[fig_face_palette(MAIN, sizeof MAIN)], 60), ink = FIG_RGB(0x8C8C8C);
    track(c, FIG_RGB(0x5C5C5C), 0, 0);
    hand((t % 43200) / 43200.0f, 118, 18, ink, BLACK);
    hand((t % 3600) / 3600.0f, 172, 14, ink, BLACK);
    fig_arc(C, C, 9, 4, 0, 360, c, 1);
}
