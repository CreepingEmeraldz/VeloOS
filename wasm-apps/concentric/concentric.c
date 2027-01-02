// Concentric: an installable watch face in the manner of the Pixel Watch's: the hour large in the middle, the minutes and
// the seconds as two rings that turn past a capsule at 3 o'clock, which holds the ones that are now. The seconds' ring
// turns all the time, as Regulator's: a step a second looked as if the watch stuttered. Its marks are dots, the cheapest there are.
// Build: tools/wasm/build.sh wasm-apps/concentric/concentric.c   Install: bin/figos install wasm-apps/concentric/concentric.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("concentric", "Concentric", "9BC2E5", "target");
FIG_ICON("concentric.icon");

#define C 233.0f
#define R_SEC 212                         // the seconds' ring, and the minutes' inside it
#define R_MIN 158
#define CAP_L 330                         // the capsule: from here to the glass's edge, this tall
#define CAP_H 60
#define X (C - 21)                        // the middle of what stands left of the capsule
// its palettes: the capsule and the slots (light), the ring's marks (the same, darker)
#define NPAL 6
static const int MAIN[NPAL] = { FIG_RGB(0xA8D8FF), FIG_RGB(0xFFD08A), FIG_RGB(0xB9EFA4), FIG_RGB(0xFFB4C8), FIG_RGB(0xD3C4FF), FIG_RGB(0xF2F2F2) };
#define WHITE FIG_RGB(0xFFFFFF)
#define BLACK FIG_C_BACKGROUND

static int shade(int c, int pc) { return FIG_RGB((c >> 16 & 255) * pc / 100 << 16 | (c >> 8 & 255) * pc / 100 << 8 | (c & 255) * pc / 100); }
static int two(int v, char *s) { s[0] = (char)('0' + v / 10); s[1] = (char)('0' + v % 10); return 2; }

/// The sines of every 6 degrees, worked out once: the rings have 120 marks.
static float SN[60], CS[60];
static int pal;
FIG_EXPORT(start) void start(void) { for (int i = 0; i < 60; i++) { SN[i] = sinf(i * 0.10471976f); CS[i] = cosf(i * 0.10471976f); } }

/// A ring of 60 turned so that `now` stands at 3 o'clock: 00 05 … 55 written, a mark for the others; none within `gap` of it.
/// off: how far the marks beside a number keep from it.
static void ring(float now, float r, float gap, int type, int ink, int tick, float len, float off_)
{
    char s[2];
    const float turn = now * 0.10471976f, st = sinf(turn), ct = cosf(turn);
    for (int v = 0; v < 60; v++) {
        const float off = remainderf(v - now, 60);
        if (fabsf(off) < gap) continue;
        if (v % 5 == 0) { fig_text_arc(type, s, two(v, s), r, off * 6, ink, 1); continue; }
        const float d = v % 5 == 1 ? off_ : v % 5 == 4 ? -off_ : 0, sn = SN[v] + d * CS[v], cs = CS[v] - d * SN[v];
        const float x = ct * cs + st * sn, y = ct * sn - st * cs;
        fig_line(C + x * (r - len), C + y * (r - len), C + x * (r + len), C + y * (r + len), 4, tick, 1);
    }
}

static void hour(int t, int ink, float y)
{
    char s[12];
    int h = t / 3600;
    if (!fig_clock_24h()) h = (h + 11) % 12 + 1;
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, s, fig_clock_24h() ? two(h, s) : fig_itoa(h, s), X, y, FIG_ALIGN_MIDDLE, ink, 1);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    const int t = fig_clock();            // since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    const int p = fig_face_palette(MAIN, sizeof MAIN), c = MAIN[p];
    char s[2];
    pal = p;
    fig_face_ring(R_SEC - 18, 0, 0, 0, 0);
    // (it stands a whole minute: what turns each second is face_moving's, outside it)
    ring(t / 60 % 60, R_MIN, 4, FIG_T_LABEL_SMALL, FIG_RGB(0xD8D8D8), shade(c, 50), 6, 0.03f);
    fig_fill_rrect(CAP_L, C - CAP_H / 2, 90, CAP_H, 0, c, 1);
    fig_arc(C, C, 190, 11, -7.4f, 7.4f, c, 1);               // (to the seconds' circle, which draws the rest of it)
    fig_fill_circle(CAP_L, C, CAP_H / 2, c, 1);
    fig_text(FIG_T_LABEL_LARGE, s, two(t / 60 % 60, s), CAP_L + 24, C, FIG_ALIGN_MIDDLE, BLACK, 1);
    const int top = fig_face_slot(0, X, 134, 76, FIG_S("sys.date"), c, BLACK, BLACK);
    const int low = fig_face_slot(1, X, 332, 76, FIG_S("sys.battery"), c, BLACK, BLACK);
    hour(t, WHITE, top == low ? C : top ? C + 12 : C - 12);
}

/// The seconds' ring, turning all the time, and the capsule's end over it.
FIG_EXPORT(face_moving) void face_moving(void)
{
    const int ms = fig_clock_ms();
    if (ms < 0) return;
    const int c = MAIN[pal], sec = ms / 1000 % 60, dot = shade(c, 44);
    const float now = ms % 60000 / 1000.0f, s0 = sinf(now * 0.10471976f) * R_SEC, c0 = cosf(now * 0.10471976f) * R_SEC;
    char s[2];
    for (int v = 0; v < 60; v++) {
        const float off = remainderf(v - now, 60);
        if (fabsf(off) < 0.9f) continue;                     // (wholly under the capsule, which they slide beneath)
        if (v % 5) fig_fill_circle(C + c0 * CS[v] + s0 * SN[v], C + c0 * SN[v] - s0 * CS[v], 2.5f, dot, 1);
        else fig_text_arc(FIG_T_BODY_SMALL, s, two(v, s), R_SEC, off * 6, FIG_RGB(0x9A9A9A), 1);
    }
    fig_fill_rrect(420, C - CAP_H / 2, 60, CAP_H, 0, c, 1);
    fig_text(FIG_T_BODY_SMALL, s, two(sec, s), C + R_SEC - 2, C, FIG_ALIGN_MIDDLE, BLACK, 1);
}

/// The always-on display, once a minute: no seconds; the capsule hollow.
FIG_EXPORT(face_aod) void face_aod(void)
{
    const int t = fig_clock();
    if (t < 0) return;
    const int c = shade(MAIN[fig_face_palette(MAIN, sizeof MAIN)], 60);
    char s[2];
    ring(t / 60 % 60, R_MIN, 4, FIG_T_LABEL_SMALL, FIG_RGB(0x6C6C6C), shade(c, 40), 6, 0.03f);
    fig_line(CAP_L, C, 470, C, CAP_H, c, 1);
    fig_line(CAP_L, C, 470, C, CAP_H - 6, BLACK, 1);
    fig_text(FIG_T_LABEL_LARGE, s, two(t / 60 % 60, s), CAP_L + 24, C, FIG_ALIGN_MIDDLE, c, 1);
    hour(t, FIG_RGB(0xA0A0A0), C);
}
