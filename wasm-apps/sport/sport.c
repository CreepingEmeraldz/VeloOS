// Sport: an installable watch face: the time as large as it goes, the seconds filling a ring of ticks round the rim (one
// tick a second is all it draws again), the day above and three slots under it.
// Build: tools/wasm/build.sh wasm-apps/sport/sport.c   Install: bin/figos install wasm-apps/sport/sport.wasm
#include <math.h>
#include "figos_app.h"

FIG_APP("sport", "Sport", "8AD7A7", "bolt");
FIG_ICON("sport.icon");

#define C 233.0f
#define NPAL 6
static const int MAIN[NPAL] = { FIG_RGB(0xC6FF4D), FIG_RGB(0xFF7A3D), FIG_RGB(0x4DD8FF), FIG_RGB(0xFF5C8A), FIG_RGB(0xB18CFF), FIG_RGB(0xF2F2F2) };
#define WHITE FIG_RGB(0xFFFFFF)

static int shade(int c, int pc) { return FIG_RGB((c >> 16 & 255) * pc / 100 << 16 | (c >> 8 & 255) * pc / 100 << 8 | (c & 255) * pc / 100); }
static int two(int v, char *s) { s[0] = (char)('0' + v / 10); s[1] = (char)('0' + v % 10); return 2; }

static float SN[60], CS[60];
FIG_EXPORT(start) void start(void) { for (int i = 0; i < 60; i++) { SN[i] = sinf(i * 0.10471976f); CS[i] = cosf(i * 0.10471976f); } }

/// Ticks from..to-1 of the rim, the quarters longer.
static void ticks(int from, int to, int color, float width)
{
    for (int i = from; i < to; i++) {
        const float r0 = i % 5 ? 212 : 204;
        fig_line(C + SN[i] * r0, C - CS[i] * r0, C + SN[i] * 224, C - CS[i] * 224, width, color, 1);
    }
}

static void day(int ink, int accent, float y)
{
    const int d = fig_date();
    if (!d) return;
    const int yr = d / 10000, m = d / 100 % 100, dd = d % 100;
    static const char off[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };       // Sakamoto's day of the week, 0: Sunday
    const int yy = yr - (m < 3), wd = (yy + yy / 4 - yy / 100 + yy / 400 + off[m - 1] + dd) % 7;
    char s[12];
    const int n = fig_itoa(dd, s);
    const float w = fig_text_width(FIG_T_LABEL_MEDIUM, &"SUNMONTUEWEDTHUFRISAT"[wd * 3], 3), v = fig_text_width(FIG_T_LABEL_MEDIUM, s, n);
    const float x = C - (w + 10 + v) / 2;
    fig_text(FIG_T_LABEL_MEDIUM, &"SUNMONTUEWEDTHUFRISAT"[wd * 3], 3, x + w / 2, y, FIG_ALIGN_MIDDLE, accent, 1);
    fig_text(FIG_T_LABEL_MEDIUM, s, n, x + w + 10 + v / 2, y, FIG_ALIGN_MIDDLE, ink, 1);
}

/// The hour in one colour, the minutes in the other, round the middle of the glass.
static void time_(int t, float y, int a, int b)
{
    char s[12], m[2];
    int h = t / 3600;
    if (!fig_clock_24h()) h = (h + 11) % 12 + 1;
    const int n = fig_clock_24h() ? two(h, s) : fig_itoa(h, s);
    two(t / 60 % 60, m);
    const float w = fig_text_width(FIG_T_NUMERAL_EXTRA_LARGE, s, n), v = fig_text_width(FIG_T_NUMERAL_EXTRA_LARGE, m, 2), gap = 26;
    const float x = C - (w + gap + v) / 2;
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, s, n, x + w / 2, y, FIG_ALIGN_MIDDLE, a, 1);
    fig_fill_circle(x + w + gap / 2, y - 18, 6, b, 1);
    fig_fill_circle(x + w + gap / 2, y + 18, 6, b, 1);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, m, 2, x + w + gap + v / 2, y, FIG_ALIGN_MIDDLE, b, 1);
}

FIG_EXPORT(face_draw) void face_draw(void)
{
    const int t = fig_clock();            // since midnight (the OS calls a face only once the time is known)
    if (t < 0) return;
    const int c = MAIN[fig_face_palette(MAIN, sizeof MAIN)], sec = t % 60;
    ticks(0, sec + 1, c, 7);
    ticks(sec + 1, 60, shade(c, 24), 7);
    day(WHITE, c, 98);
    time_(t, 186, WHITE, c);
    const int disc = shade(c, 12), dim = shade(c, 30);
    fig_face_slot(0, 126, 306, 86, FIG_S("heart.app"), c, disc, dim);
    fig_face_slot(1, C, 340, 86, FIG_S("activity.steps"), c, disc, dim);
    fig_face_slot(2, 340, 306, 86, FIG_S("sys.battery"), c, disc, dim);
}

/// The always-on display, once a minute: the time and the day.
FIG_EXPORT(face_aod) void face_aod(void)
{
    const int t = fig_clock();
    if (t < 0) return;
    const int c = shade(MAIN[fig_face_palette(MAIN, sizeof MAIN)], 60), ink = FIG_RGB(0x9A9A9A);
    for (int i = 0; i < 60; i += 5) ticks(i, i + 1, shade(c, 50), 5);
    day(ink, c, 128);
    time_(t, C, ink, c);
}
