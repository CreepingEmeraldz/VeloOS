// The charging motion: two strokes of light draw a bolt, a ring opens round the glass, a gap runs round it and stops where
// the battery is, and the bolt rises over the time. Measured frame by frame (30 ms each) from the user's own
// recording; the tables below are those frames, so it plays the same however many frames a second a board makes.
// It stays while the device charges, its bolt breathing: a touch or a press puts it away, and it is back, dimmed, when the
// screen would have gone off (os.c, screen_timer). Off the charger the face is there again.
// Once the ring stands only what moves is drawn and sent: the gap's two ends, the column in the middle.
// It turns as a phone's screen does, a quarter at a time, so it reads upright however the watch lies on its charger; flat,
// it is the right way up.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "charge.h"
#include "fig_clock.h"
#include "fig_dialog.h"
#include "fig_imu.h"
#include "fig_spring.h"
#include "fig_notify.h"
#include "fig_os.h"
#include "figos.h"
#include "nav.h"
#include "face.h"
#include "gfx.h"
#include "settings.h"
#include "text.h"

#define C FIG_REF_C
#define MINT fig_hex(0xADE7CEu)          // the recording's own colours, whatever the face's
#define DEEP fig_hex(0x6FE3B7u)
#define TRACK fig_hex(0x2B2D2Bu)
#define RING_R 222.0f
#define RING_W 12.0f
#define DIGITS 93.0f                     // how tall the hour's and the minutes' digits stand
#define THERE 3.2f                       // all of it stands, s
#define FADE 0.18f
#define APART 8                          // off the charger this long without a break, s: then going on is news
#define FULL_S 3600                      // a full battery's charger stops and starts by itself: not played again this long after the last

static struct {
    bool on, rest, known, finger;        // rest: it was not played, it stands since t0
    double t0, at, onAt, seen;           // begun; the battery's last look; last on the charger; the end's fade begun (0: not)
    float k, was;                        // the recording's frame now, and at the last pass
    float play;                          // s into the motion: it slows with a slow watch, never jumps ahead
    double stepped;                      // the last step (0: none yet)
    float breath;                        // the bolt's, 0…1
    int bolt[4];                         // where it stands
    int pct, shift;                      // shift: the minutes it stands (the column moves a little with them, for the panel's sake)
} S;

// ----- which way is up -----

static int imu = -1;             // the motion sensor, while the screen shows
static int quarter;              // which way is up: quarter turns clockwise
static float spun;               // degrees shown, on its way to quarter × 90
static fig_spring_t turning;     // (its degrees run past 360, so that it always goes the short way round)
static float cs = 1, sn;         // of turn
static bool placed;              // a reading has come: from then on it turns smoothly

// Gravity in the screen's axes (x to 3 o'clock, y to 12, g) to the quarter the screen should be at. Near flat there is
// no up: the right way up. Both edges have some give, so it doesn't flicker between two.
static int quarter_for(float ax, float ay, int was)
{
    const float lean = sqrtf(ax * ax + ay * ay);
    if (lean < (was ? 0.40f : 0.55f)) return 0;
    const float deg = atan2f(ax, ay) * 180 / FIG_PI;
    if (fabsf(remainderf(deg - was * 90, 360)) < 55) return was;
    return ((int)lroundf(deg / 90) + 4) % 4;
}
static void orient(float dt)
{
    if (imu < 0) imu = fig_imu_start(NULL, 10, 2);
    fig_imu_t m;
    if (imu < 0 || !fig_imu_get(imu, &m)) return;
    quarter = quarter_for(m.ax, m.ay, quarter);
    if (!placed) fig_spring_init(&turning, quarter * 90, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.3f);   // as it lies: no turn
    else fig_spring_to(&turning, turning.target + remainderf(quarter * 90 - turning.target, 360));
    fig_spring_step(&turning, dt);
    spun = remainderf(turning.value, 360);
    placed = true;
    cs = cosf(spun * FIG_PI / 180);
    sn = sinf(spun * FIG_PI / 180);
}
static void sensor_off(void)
{
    if (imu >= 0) { fig_imu_stop(imu); imu = -1; }
}
// (x, y) turned with the screen about its middle
static void spin(float *x, float *y)
{
    const float dx = *x - C, dy = *y - C;
    *x = C + dx * cs - dy * sn;
    *y = C + dx * sn + dy * cs;
}

/// A table of the recording: v[0] at frame k0, one value every `step` frames, straight between them, held at the ends.
static float at(const float *v, int n, float k0, float step, float k)
{
    float x = (k - k0) / step;
    if (x <= 0) return v[0];
    if (x >= n - 1) return v[n - 1];
    int i = (int)x;
    return v[i] + (v[i + 1] - v[i]) * (x - i);
}
#define AT(T, K0, STEP, K) at(T, (int)(sizeof T / sizeof *T), K0, STEP, K)
static float ramp(float k, float a, float b) { float x = (k - a) / (b - a); return x < 0 ? 0 : x > 1 ? 1 : x; }

static const float B_DRAWN[] = { 0, .03f, .11f, .21f, .31f, .41f, .52f, .65f, .76f, .85f, .92f, .97f, 1 };                       // from 2, by 2
static const float B_SIZE[] = { 2.94f, 2.85f, 2.65f, 2.38f, 2.15f, 1.94f, 1.73f, 1.53f, 1.29f, 1.09f, 1, 1 };                   // from 2, by 4
static const float B_RISE_Y[] = { 233, 231.5f, 221.5f, 203.5f, 180.5f, 155, 130, 109, 94.5f, 89.5f };                          // from 65, by 2
static const float B_RISE_K[] = { 1, 1, .945f, .855f, .727f, .59f, .464f, .355f, .273f, .25f };
static const float B_LEFT[] = { 1, .61f, .57f, .45f, .3f, .195f, .117f, .065f, .026f, .013f, 0 };                              // from 90, by 1
static const float P_IN[] = { 0, .15f, .38f, .56f, .7f, .82f, .9f, .95f, .98f, 1 };
static const float R_OUT[] = { 178, 187, 193.5f, 200, 206, 210, 214, 217, 220, 222, 224, 225.5f, 227, 227.5f, 228 };           // from 30, by 1
static const float R_IN[] = { .08f, .12f, .16f, .24f, .32f, .42f, .52f, .62f, .72f, .82f, .93f, .98f, 1 };
static const float GAP[] = { 0, .025f, .061f, .117f, .19f, .28f, .37f, .47f, .567f, .66f, .756f, .833f, .906f, .956f, .99f, 1 };  // from 47, by 2
static const float T_OFF[] = { 245, 209, 178, 151, 126, 105, 86, 69, 55, 43, 33, 24, 17, 12, 8, 5, 3, 1.5f, .6f, 0 };         // from 73, by 1

static float frame_of(float t) { return t < 1.38f ? 2 + t / 0.03f : t < 1.51f ? 48 : fminf(49 + (t - 1.51f) / 0.03f, 102); }
static float turn(float k) { return AT(GAP, 47, 2, k); }          // how far round the gap's front is, 0…1

// ----- when -----

/// The setting "charge.look" (Settings › Display), "0": never. (The simulator's scenarios: only when they set it, as the screen-off timer.)
static bool wanted(void)
{
    char v[4] = "";
#ifdef HOST
    extern int host_realtime;
    return settings_get("charge.look", v, sizeof v) ? v[0] != '0' : host_realtime;
#else
    return !settings_get("charge.look", v, sizeof v) || v[0] != '0';
#endif
}

bool fig__charge_on(void) { return S.on; }
bool fig__charge_look(int set)
{
    if (set >= 0) settings_set("charge.look", set ? "1" : "0");
    char v[4] = "";
    return !settings_get("charge.look", v, sizeof v) || v[0] != '0';
}
void fig__charge_start(double now, bool rest)
{
    quarter = 0; spun = 0; cs = 1; sn = 0; placed = false;       // (opened the way the watch lies, not turning to it)
    S.on = true; S.rest = rest; S.t0 = now; S.seen = 0; S.play = 0; S.stepped = 0; S.k = S.was = rest ? 102 : 2; S.breath = 1; S.shift = 0;
}
void fig__charge_end(void) { if (S.on && S.seen <= 0) S.seen = fig_now(); }
bool fig__charge_docked(double now) { return S.known && !S.on && now - S.onAt < 3 && wanted(); }
bool fig__charge_dim(double now) { return S.on && (S.rest || now - S.t0 > 10); }
static void gone(void)
{
    S.on = false;
    sensor_off();
    gfx_invalidate();
    fig__face_wake();                                            // (the face, when it shows, comes in as after a lock)
}
int fig__charge_step(double now, bool dark)
{
    int r = 0;
    if (now - S.at >= (dark ? 0 : 0.4)) {                        // (the screen off: the loop runs every couple of seconds as it is)
        S.at = now;
        bool usb = false, chg = false;
        int pct = board_caps() & BOARD_CAP_BATTERY ? board_battery(&usb, &chg) : -1;
        if (pct >= 0) {                                          // (no answer isn't off the charger)
            const bool on = usb || chg;
            S.pct = pct > 100 ? 100 : pct;
            if (!S.known) { S.known = true; S.onAt = on ? now : -100; }           // (as it starts: not news)
            else if (on && !S.on && now - S.onAt > APART && wanted()) r = S.pct < 100 || S.t0 <= 0 || now - S.t0 > FULL_S ? 1 : 2;
            if (on) S.onAt = now;                                // (the pins find each other in a few tries)
            else if (S.on && S.seen <= 0 && now - S.onAt > 1) S.seen = now;
        }
    }
    if (!S.on) return r;
    if (fig_dialog_any() || fig_notify_showing()) { gone(); return 0; }              // a call, an alarm: at once
    const float since = S.stepped > 0 ? (float)(now - S.stepped) : 0, dt = fminf(since, 0.05f);
    S.stepped = now;
    if (dark) sensor_off();
    else orient(dt);
    // a stalled pass moves the motion on by 0.05 s at most, so nothing of it (the ring) is jumped over; standing, or
    // unseen, it keeps real time
    S.play += dark || S.play >= THERE ? since : dt;
    const float t = S.rest ? (float)(now - S.t0) : S.play;
    S.was = S.k;
    if (!S.rest) S.k = frame_of(t);
    if (S.rest || t > THERE) {
        S.shift = (int)(t / 60);
        S.breath = roundf((0.5f + 0.5f * cosf(fmodf(t - (S.rest ? 0 : THERE), 3.6f) / 3.6f * 2 * FIG_PI)) * 48) / 48;
    }
    if (S.seen > 0 && now - S.seen >= FADE) gone();
    return 0;
}
bool fig__charge_touch(bool on)
{
    if (!S.on && !S.finger) return false;
    if (on && !S.finger) { S.finger = true; fig__charge_end(); }
    if (!on) S.finger = false;
    return true;
}

// ----- the picture -----

/// The bolt about (cx, cy), its strokes drawn `p` of their way (each half of it: they are each other turned round), filled by `fill`.
static void bolt(float cx, float cy, float k, float p, float fill, float a)
{
    static const float P[7][2] = { { -32.2f, 5.2f }, { 1.4f, -52.5f }, { 3.3f, -54 }, { 4.7f, -52.4f }, { 5, -49 }, { 5, -5.2f }, { 32.2f, -5.2f } };
    const float w = 3.6f * k;
    if (fill > 0.004f) {
        float xy[24];
        for (int i = 0; i < 6; i++) {
            for (int h = 0; h < 2; h++) {
                float x = cx + (h ? -P[i][0] : P[i][0]) * k, y = cy + (h ? -P[i][1] : P[i][1]) * k;
                spin(&x, &y);
                xy[12 * h + 2 * i] = gfx_px(x); xy[12 * h + 2 * i + 1] = gfx_px(y);
            }
        }
        fig_gfx_fill_poly(xy, 12, MINT, fill * a);
    }
    float len = 0;
    for (int i = 0; i < 6; i++) len += hypotf(P[i + 1][0] - P[i][0], P[i + 1][1] - P[i][1]);
    float left = len * p;
    for (int i = 0; i < 6 && left > 0; i++) {
        float dx = P[i + 1][0] - P[i][0], dy = P[i + 1][1] - P[i][1], l = hypotf(dx, dy), q = left < l ? left / l : 1;
        float x0 = P[i][0] * k, y0 = P[i][1] * k, x1 = x0 + dx * q * k, y1 = y0 + dy * q * k;
        left -= l;
        for (int s = 1; s >= -1; s -= 2) {
            float ax = cx + s * x0, ay = cy + s * y0, bx = cx + s * x1, by = cy + s * y1;
            spin(&ax, &ay);
            spin(&bx, &by);
            fig_gfx_line(gfx_px(ax), gfx_px(ay), gfx_px(bx), gfx_px(by), gfx_px(w), MINT, a);
        }
    }
}
static void arc(float r, float w, float from, float to, fig_color_t c, float a)     // parts of a turn, from 12 o'clock
{
    if (to - from > 0.0005f) fig_gfx_arc(gfx_px(C), gfx_px(C), gfx_px(r), gfx_px(w), (from - 0.25f) * 2 * FIG_PI + spun * FIG_PI / 180, (to - 0.25f) * 2 * FIG_PI + spun * FIG_PI / 180, c, a);
}
static const fig_text_style_t *digits(void)
{
    static fig_text_style_t st;
    if (!st.size) { st = fig_text_scaled(&FIG_TYPE_FACE_BOLD, 0.96f * DIGITS / fig_text_cap_height(&FIG_TYPE_FACE_BOLD)); st.tracking = -4; }
    return &st;
}
/// The day under them and the battery over them: the recording's sizes.
static const fig_text_style_t *small(int i)
{
    static fig_text_style_t st[2];
    if (!st[i].size) st[i] = fig_text_scaled(&FIG_TYPE_BODY_LARGE, i ? 1.25f : 1.12f);
    return &st[i];
}
/// fig_text_mid, turned with the screen.
static void line(const fig_text_style_t *st, const char *s, float x, float y, fig_color_t c, float a)
{
    const fig_xf_t f = { 1, 0, 0 };
    if (spun == 0) { fig_text_mid(st, s, &f, x, y, c, a); return; }
    const fig_text_layer_t *l = a > 0.004f && *s ? fig_text_layer(st, s, 0, 1, FIG_TEXT_LEFT) : NULL;
    if (!l) return;
    spin(&x, &y);
    const float px = gfx_px(x), py = gfx_px(y), reach = gfx_px(l->box_w / 2 + l->box_h) + 4;
    const float v[] = { st->font, st->size, px, py, spun, c.r, c.g, c.b, a };
    gfx_op(px - reach, py - reach, px + reach, py + reach);
    gfx_hash_f(82, v, 9);
    gfx_hash_bytes(s, strlen(s));
    if (!gfx_op_skip())
        text__layer_turned(l, l->box_w / 2, fig_text_baseline(st) - fig_text_cap_height(st) / 2, px, py, gfx_px(1), spun * FIG_PI / 180, c, a);
}
static bool words(char *h, char *m, char *d, size_t n)
{
    struct tm tm;
    if (!fig__clock_now(&tm)) return false;
    static const char *const DAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    int hh = fig__clock_24h() ? tm.tm_hour : tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
    snprintf(h, n, "%02d", hh); snprintf(m, n, "%02d", tm.tm_min); snprintf(d, n, "%s %d", DAY[tm.tm_wday], tm.tm_mday);
    return true;
}
void fig__charge_draw(void)
{
    const float k = S.k, part = S.pct / 100.0f;
    const float a = (S.seen > 0 ? 1 - ramp((float)(fig_now() - S.seen), 0, FADE) : 1) * (S.rest ? ramp((float)(fig_now() - S.t0), 0, 0.3f) : 1);
    static const int8_t DX[4] = { 0, 3, 0, -3 }, DY[4] = { 0, 2, 4, 2 };
    const float mx = DX[S.shift & 3], my = DY[S.shift & 3];
    if (k >= 30) {
        float out = AT(R_OUT, 30, 1, k), w = 6 + 6 * ramp(k, 31, 40), ra = AT(R_IN, 30, 1, k) * a, u = turn(k);
        if (u <= 0) fig_gfx_arc(gfx_px(C), gfx_px(C), gfx_px(out - w / 2), gfx_px(w), 0, 2 * FIG_PI, MINT, ra);
        else {
            if (part < 1) arc(RING_R, RING_W, part * u, u, TRACK, a);
            arc(RING_R, RING_W, 0, part * u, MINT, a);           // (up to where the battery is)
            if (u < 1) arc(RING_R, RING_W, u, 1, MINT, a);       // (what the gap has not reached)
            if (S.pct <= 0) arc(RING_R, RING_W, 0, 0.002f, MINT, a);
        }
    }
    char pc[8];
    snprintf(pc, sizeof pc, "%d%%", S.pct);
    const fig_text_style_t *ps = small(0);
    const float pw = fig_text_width(ps, pc), group = 17 + 5 + pw, bx = C - group / 2 + 8.5f;
    const float x = (k < 90 ? C : bx + (C - bx) * AT(B_LEFT, 90, 1, k)) + mx;
    if (k >= 102) { S.bolt[0] = (int)x - 11; S.bolt[1] = (int)(89 + my) - 16; S.bolt[2] = (int)x + 12; S.bolt[3] = (int)(89 + my) + 17; }
    bolt(x, AT(B_RISE_Y, 65, 2, k) + my, k < 65 ? AT(B_SIZE, 2, 4, k) : AT(B_RISE_K, 65, 2, k), AT(B_DRAWN, 2, 2, k), ramp(k, 27.6f, 44), a * (0.35f + 0.65f * S.breath));
    if (k > 90) line(ps, pc, C + mx + group / 2 - pw / 2, 90 + my, MINT, a * AT(P_IN, 90, 1, k));
    if (k > 73) {
        char h[8], m[8], d[16];
        if (!words(h, m, d, sizeof h)) return;
        const float o = AT(T_OFF, 73, 1, k) + my;
        line(digits(), h, C + mx, 174.5f + o, DEEP, a * ramp(k, 73, 75));
        if (k > 78) line(digits(), m, C + mx, 293 + o, MINT, a * ramp(k, 78, 80));
        if (k > 81) line(small(1), d, C + mx, 370 + o, MINT, a * ramp(k, 81, 84));
    }
}

/// The box of the ring between two places on it (parts of a turn), its round ends with it.
static void ring_box(int b[4], float from, float to)
{
    float x0 = 1e3f, y0 = 1e3f, x1 = 0, y1 = 0;
    from -= 0.008f; to += 0.008f;
    int n = 2 + (int)((to - from) / 0.01f);
    for (int i = 0; i <= n; i++) {
        float t = (from + (to - from) * i / n - 0.25f) * 2 * FIG_PI, x = C + RING_R * cosf(t), y = C + RING_R * sinf(t);
        x0 = fminf(x0, x); x1 = fmaxf(x1, x); y0 = fminf(y0, y); y1 = fmaxf(y1, y);
    }
    const float m = RING_W / 2 + 2;
    b[0] = (int)fmaxf(0, x0 - m); b[1] = (int)fmaxf(0, y0 - m); b[2] = (int)fminf(FIG_REF_W, x1 + m + 1); b[3] = (int)fminf(FIG_REF_H, y1 + m + 1);
}
static int upright_boxes(int b[][4], int max)
{
    const float k = S.k, p = S.was;
    if (S.seen > 0 || max < 3 || p < 2.01f) return 0;
    if (p >= 102) {                                              // it stands: the bolt alone, till the time or the battery changes
        static uint32_t drawn;
        struct tm tm = { 0 };
        fig__clock_now(&tm);
        const bool in = S.rest && fig_now() - S.t0 < 0.4;
        const uint32_t is = in ? 0 : 1u << 31 | (uint32_t)quarter << 26 | (uint32_t)(S.shift & 3) << 24 | (uint32_t)S.pct << 16 | (uint32_t)(tm.tm_mday * 1440 + tm.tm_hour * 60 + tm.tm_min);
        const bool same = is && is == drawn;
        drawn = is;
        if (!same) return 0;
        memcpy(b[0], S.bolt, sizeof S.bolt);
        return 1;
    }
    int n = 0;
    if (k < 30) {
        float s = AT(B_SIZE, 2, 4, p) + 0.06f;
        b[0][0] = (int)(C - 35 * s - 2); b[0][1] = (int)(C - 57 * s - 2); b[0][2] = (int)(C + 35 * s + 3); b[0][3] = (int)(C + 57 * s + 3);
        return 1;
    }
    if (p < 49 || p >= 101) return 0;                            // the ring opens: all of it; or it all stands still
    float u0 = turn(p), u1 = turn(k), part = S.pct / 100.0f;
    if (u1 > u0) {
        ring_box(b[n++], u0, u1);
        if (part * (u1 - u0) > 0) ring_box(b[n++], part * u0, part * u1);
        if (u0 <= 0.06f || u1 >= 0.97f) ring_box(b[n++], -0.01f, 0.01f);      // (the ends at 12 o'clock come and go)
    }
    if (k > 65) {
        float top = AT(B_RISE_Y, 65, 2, k) - 56 * AT(B_RISE_K, 65, 2, k), o = AT(T_OFF, 73, 1, p);
        b[n][0] = 126; b[n][1] = (int)top - 4; b[n][2] = 340;
        b[n][3] = k < 73 ? 292 : (int)fminf(FIG_REF_H - 20, k < 78 ? 224 + o : k < 81 ? 342 + o : 390 + o) + 4;
        if (k < 80 && b[n][3] < 292) b[n][3] = 292;
        n++;
    }
    return n;
}
int fig__charge_boxes(int b[][4], int max)
{
    static float drawnTurn;
    const bool turned = spun != drawnTurn;                       // it is turning: all of it
    drawnTurn = spun;
    const int n = upright_boxes(b, max);
    if (turned) return 0;
    for (int i = 0; i < n; i++) {                                // (at rest it is a whole quarter: a box stays a box)
        float x0 = b[i][0], y0 = b[i][1], x1 = b[i][2], y1 = b[i][3];
        spin(&x0, &y0);
        spin(&x1, &y1);
        b[i][0] = (int)floorf(fminf(x0, x1)) - 1; b[i][1] = (int)floorf(fminf(y0, y1)) - 1;
        b[i][2] = (int)ceilf(fmaxf(x0, x1)) + 1; b[i][3] = (int)ceilf(fmaxf(y0, y1)) + 1;
        for (int j = 0; j < 4; j++) b[i][j] = b[i][j] < 0 ? 0 : b[i][j] > FIG_REF_W ? FIG_REF_W : b[i][j];
    }
    return n;
}
