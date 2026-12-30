// The phone with IDK Companion on it, as a scenario plays it (the word `companion`). The firmware's own service
// (core/companion.c) speaks to it over the same two calls as on the watch, with the watch's limits: a link that holds
// four messages, taken away once a frame, and answers that come a moment later.
//
//   companion on|off|deaf            its link; deaf: connected, and nothing answers
//   companion playing TITLE|ARTIST [POS DUR]    companion paused …   companion nothing   companion noaccess
//   companion queue N|none|drop      N songs of a made-up list; the player shares none; one item is lost on the way
//   companion gemini HEARD|ANSWER    the next questions' answer (cut into messages as the app cuts it)
//   companion gemini error 1…4       no key, no words heard, no internet, refused
//   companion write WORDS            what the next dictations say (Notes; a missing key, no internet: gemini error)
//   companion weather error E|off|TEMP WMO CITY       a forecast around it, sent when asked for
//   companion camera ok|touch|denied|off      the phone's camera: a moving picture; it wants a tap; no permission; none
//   companion store N|off|error E    the store's first N apps (off: no answer); companion get ok|error E
//   companion update none|VERSION|NOTES       companion update error E
//   companion reply ok|fail          companion call ok|denied|fail      companion sos call|alarm|dial|fail
//   expect companion WORDS           among what it was asked since the start (its log)
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "companion.h"
#include "fig_err.h"
#include "host.h"

#define OUT 4                            // the stub's outbox (boards/wp2: chan.rs DEPTH)
#define IN 256
extern double fig_now(void);

typedef struct { double at; int n; uint8_t b[128]; } in_t;
static struct {
    bool on, deaf, drop;
    int outN;
    double outAt;
    in_t in[IN];
    int inN;
    char title[64], artist[64];
    int playing, pos, dur, vol;          // playing: −1 nothing, −2 no access
    double posAt;
    int queue;                           // −1: not shared
    char heard[256], answer[2048];
    int gemErr, reply, call, sos, sosLast;
    uint8_t *clip; size_t clipN; uint32_t key; int seq; bool lost;
    char write[1024];
    int temp, wmo; char city[32];        // city empty: no forecast
    int wxErr;
    int cam;                             // 0 ok, 1 it wants a tap, 2 no permission, 3 no camera
    bool camOn, camFront; double camNext, camShot; int camN;
    int shelf, shelfErr, getErr; double getAt; char getId[16]; int getPct;
    char ver[24], notes[90]; int upErr;
    char log[8192];
} P = { .write = "Buy milk, eggs and bread on the way home", .shelf = 6, .playing = -1, .queue = 4, .vol = 40, .reply = 1, .call = 1, .sos = 1, .sosLast = -1 };

static const cp_item_t SONGS[8] = {
    { "\xD8\xAA\xD9\x85\xD9\x84\xD9\x8A \xD9\x85\xD8\xB9\xD8\xA7\xD9\x83", "\xD8\xB9\xD9\x85\xD8\xB1\xD9\x88 \xD8\xAF\xD9\x8A\xD8\xA7\xD8\xA8" },
    { "Midnight City", "M83" }, { "Starboy", "The Weeknd" }, { "Lose Yourself", "Eminem" }, { "Bad Guy", "Billie Eilish" },
    { "Clocks", "Coldplay" }, { "A song with a name that goes on for a while", "Someone" }, { "Instant Crush", "Daft Punk" },
};

static void note(const char *fmt, ...)
{
    va_list v; va_start(v, fmt);
    size_t l = strlen(P.log);
    vsnprintf(P.log + l, sizeof P.log - l, fmt, v);
    va_end(v);
    printf("companion: %s\n", P.log + l);
    l = strlen(P.log);
    if (l < sizeof P.log - 1) { P.log[l] = '\n'; P.log[l + 1] = 0; }
}

static void say(double in, const void *b, int n)
{
    if (P.deaf || P.inN == IN) return;
    in_t *m = &P.in[P.inN++];
    m->at = fig_now() + in; m->n = n;
    memcpy(m->b, b, (size_t)n);
}
static void say_text(double in, const char *head, int hn, const char *text)
{
    uint8_t b[128];
    memcpy(b, head, (size_t)hn);
    int n = (int)strlen(text);
    if (n > 128 - hn) n = 128 - hn;
    memcpy(b + hn, text, (size_t)n);
    say(in, b, hn + n);
}

static void say_playing(double in)
{
    if (P.playing < 0) { say(in, P.playing == -2 ? "R1M\x12\x01" : "R1M\x12\x00", 5); return; }
    char t[140], h[5] = { 'R', '1', 'M', 0x10, (char)P.playing };
    snprintf(t, sizeof t, "%s|%s", P.title, P.artist);
    say_text(in, h, 5, t);
    int pos = P.pos + (P.playing ? (int)(fig_now() - P.posAt) : 0);
    uint8_t b[9] = { 'R', '1', 'M', 0x13, (uint8_t)pos, (uint8_t)(pos >> 8), (uint8_t)P.dur, (uint8_t)(P.dur >> 8), (uint8_t)P.vol };
    say(in, b, 9);
}
static void say_queue(double in)
{
    if (P.playing < 0) return;
    if (P.queue < 0) { say(in, "R1M\x12\x02", 5); return; }
    if (!P.queue) { say(in, "R1M\x11\0\0", 6); return; }
    for (int i = 0; i < P.queue; i++) {
        if (P.drop && i == 2) { P.drop = false; continue; }
        char t[140], h[6] = { 'R', '1', 'M', 0x11, (char)i, (char)P.queue };
        snprintf(t, sizeof t, "%s|%s", SONGS[i].title, SONGS[i].artist);
        say_text(in + 0.03 * i, h, 6, t);
    }
}

static void clip_end(void)
{
    // decoded as VoiceTranscriber.kt does: its length and level say that what was recorded arrived
    static const int8_t IDX[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    static const int16_t ST[89] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73,
        80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876,
        963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
        7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
    int p = 0, ix = 0; double sum = 0;
    for (size_t i = 0; i < P.clipN * 2; i++) {
        int c = i & 1 ? P.clip[i / 2] >> 4 : P.clip[i / 2] & 15, d = ST[ix] >> 3;
        if (c & 4) d += ST[ix];
        if (c & 2) d += ST[ix] >> 1;
        if (c & 1) d += ST[ix] >> 2;
        p += c & 8 ? -d : d;
        p = p > 32767 ? 32767 : p < -32768 ? -32768 : p;
        ix += IDX[c & 7]; ix = ix < 0 ? 0 : ix > 88 ? 88 : ix;
        sum += (double)p * p;
    }
    note("voice %s %.1f s level %.0f%s", P.key == CP_ASK ? "gemini" : P.key == CP_DICTATE ? "dictation" : "reply", P.clipN / 4000.0,
         P.clipN ? sqrt(sum / (P.clipN * 2)) : 0, P.lost ? " (a part missing)" : "");
    bool dictation = P.key == CP_DICTATE;
    uint8_t r[8] = { 'R', '1', 'V', P.lost ? 5 : 2, (uint8_t)P.key, (uint8_t)(P.key >> 8), (uint8_t)(P.key >> 16), (uint8_t)(P.key >> 24) };
    say(0.1, r, 8);
    if (P.lost) { P.lost = false; return; }
    if (P.key != CP_ASK && !dictation) { r[3] = (uint8_t)P.reply; say(1.2, r, 8); return; }
    if (P.gemErr) { uint8_t e[5] = { 'R', '1', 'G', 0x2F, (uint8_t)P.gemErr }; say(1.5, e, 5); return; }
    if (!dictation) say_text(1.0, "R1G\x20\x01", 5, P.heard);
    const char *words = dictation ? P.write : P.answer;
    int n = (int)strlen(words), at = 0, k = 0;
    do {
        int l = n - at > 122 ? 122 : n - at;
        while (at + l < n && ((uint8_t)words[at + l] & 0xC0) == 0x80) l--;
        uint8_t b[128] = { 'R', '1', 'G', 0x21, (uint8_t)k, (uint8_t)(at + l == n) };
        memcpy(b + 6, words + at, (size_t)l);
        say(2.5 + 0.05 * k++, b, 6 + l);
        at += l;
    } while (at < n);
}

static void say_weather(double in)
{
    if (P.wxErr) { say(in, ((uint8_t[]){ 'R', '1', 'P', 0x13, (uint8_t)P.wxErr }), 5); return; }
    if (!P.city[0]) return;
    extern time_t host_time(time_t *out);
    time_t now = host_time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    uint32_t mid = (uint32_t)(now - tm.tm_hour * 3600 - tm.tm_min * 60 - tm.tm_sec), rise = mid + 6 * 3600 + 48 * 60, set = mid + 17 * 3600 + 3 * 60;
    uint8_t b[19 + 32] = { 'R', '1', 'P', 0x10, (uint8_t)P.temp, (uint8_t)P.wmo, (uint8_t)(P.temp - 2), 58, 14, tm.tm_hour > 6 && tm.tm_hour < 17,
                           (uint8_t)tm.tm_hour, (uint8_t)rise, (uint8_t)(rise >> 8), (uint8_t)(rise >> 16), (uint8_t)(rise >> 24),
                           (uint8_t)set, (uint8_t)(set >> 8), (uint8_t)(set >> 16), (uint8_t)(set >> 24) };
    int c = (int)strlen(P.city);
    memcpy(b + 19, P.city, (size_t)c);
    say(in, b, 19 + c);
    static const uint8_t KIND[] = { 0, 1, 2, 3, 61, 80, 3, 2 };
    uint8_t h[4 + 48] = { 'R', '1', 'P', 0x11 };
    for (int i = 0; i < 24; i++) { h[4 + 2 * i] = (uint8_t)(P.temp + (int)lrint(5 * cos((tm.tm_hour + i - 14) * M_PI / 12) - 5 * cos((tm.tm_hour - 14) * M_PI / 12))); h[5 + 2 * i] = i ? KIND[i / 3 % 8] : (uint8_t)P.wmo; }
    say(in + 0.02, h, sizeof h);
    uint8_t d[4 + 21] = { 'R', '1', 'P', 0x12 };
    for (int i = 0; i < 7; i++) { d[4 + 3 * i] = (uint8_t)(P.temp - 7 + i % 3); d[5 + 3 * i] = (uint8_t)(P.temp + 3 + i % 4); d[6 + 3 * i] = i ? KIND[(i * 3) % 8] : (uint8_t)P.wmo; }
    say(in + 0.04, d, sizeof d);
}

static void cam_state(double in, int st, int v) { say(in, ((uint8_t[]){ 'R', '1', 'C', 0x10, (uint8_t)st, (uint8_t)v, P.camFront }), 7); }
/// A picture as the app sends it: a room's light, and something that moves through it.
static void cam_picture(void)
{
    enum { ACROSS = 28, DOWN = 28 };
    uint8_t f = (uint8_t)++P.camN;
    say(0.01, ((uint8_t[]){ 'R', '1', 'C', 0x11, f, ACROSS, DOWN }), 7);
    int at = 0;
    while (at < ACROSS * DOWN) {
        uint8_t b[128] = { 'R', '1', 'C', 0x12, f, (uint8_t)at, (uint8_t)(at >> 8) };
        int n = 7;
        for (; n + 6 <= 128 && at < ACROSS * DOWN; n += 6, at++) {
            uint16_t px[16], lo = 0xFFFF, hi = 0;
            for (int i = 0; i < 16; i++) {
                int x = at % ACROSS * 4 + (i & 3), y = at / ACROSS * 4 + (i >> 2);
                float dx = x - 56 - 22 * sinf((float)P.camN * 0.7f), dy = y - 60, r = sqrtf(dx * dx + dy * dy);
                int R = 40 + y, G = 60 + y / 2, B = P.camFront ? 60 : 130 - y / 2;
                if (y > 80) { R = 120; G = 90; B = 60; }
                if (r < 24) { R = 230; G = 180; B = 140; }
                if (r < 24 && dy > 6 && dy < 10 && fabsf(dx) < 10) { R = 150; G = 60; B = 60; }
                px[i] = (uint16_t)((R >> 3) << 11 | (G >> 2) << 5 | B >> 3);
                if (px[i] < lo) lo = px[i];
                if (px[i] > hi) hi = px[i];
            }
            uint16_t bits = 0;
            for (int i = 0; i < 16; i++) if (px[i] - lo > hi - px[i]) bits |= (uint16_t)(1 << i);
            uint8_t c[6] = { (uint8_t)lo, (uint8_t)(lo >> 8), (uint8_t)hi, (uint8_t)(hi >> 8), (uint8_t)bits, (uint8_t)(bits >> 8) };
            memcpy(b + n, c, 6);
        }
        say(0.02 + 0.004 * at / 20, b, n);
    }
    say(0.25, ((uint8_t[]){ 'R', '1', 'C', 0x13, f }), 5);
}

static const struct { const char *id, *name, *about; int kb, flags; } SHELF[] = {
    { "tiles", "2048", "Slide the tiles, make 2048", 41, CP_APP_GAME }, { "orbit", "Orbit", "A paddle round the rim", 58, CP_APP_GAME | CP_APP_INSTALLED | CP_APP_UPDATE },
    { "tiltmaze", "Tilt Maze", "Roll the ball by tilting", 62, CP_APP_GAME }, { "pomodoro", "Pomodoro", "Focus and breaks", 47, CP_APP_INSTALLED },
    { "nocturne", "Nocturne", "A thin face for the night", 12, CP_APP_FACE }, { "agenda", "Calendar", "Your day from the phone", 73, 0 },
};
static void say_store(double in)
{
    if (P.shelf < 0) return;
    if (P.shelfErr) { say(in, ((uint8_t[]){ 'R', '1', 'S', 0x12, (uint8_t)P.shelfErr }), 5); return; }
    if (!P.shelf) say(in, "R1S\x10\0\0\0\0\0", 9);
    for (int i = 0; i < P.shelf; i++) {
        char t[120];
        uint8_t h[9] = { 'R', '1', 'S', 0x10, (uint8_t)i, (uint8_t)P.shelf, (uint8_t)SHELF[i % 6].flags, (uint8_t)SHELF[i % 6].kb, 0 };
        snprintf(t, sizeof t, "%s|%s|%s", SHELF[i % 6].id, SHELF[i % 6].name, SHELF[i % 6].about);
        say_text(in + 0.02 * i, (const char *)h, 9, t);
    }
}
static void say_update(double in, int st, int v)
{
    char t[120];
    uint8_t h[6] = { 'R', '1', 'U', 0x10, (uint8_t)st, (uint8_t)v };
    snprintf(t, sizeof t, "%s|%s", P.ver, P.notes);
    say_text(in, (const char *)h, 6, t);
}
/// What goes on by itself on the phone: the camera's pictures, an app on its way to the watch.
static void phone_goes(void)
{
    double t = fig_now();
    if (P.camOn && t >= P.camNext) { P.camNext = t + 0.7; cam_picture(); }
    if (P.camShot && t >= P.camShot) { P.camShot = 0; note("photo %s", P.camFront ? "front" : "back"); cam_state(0.05, CP_CAM_TAKEN, 0); cam_state(1.3, CP_CAM_READY, 0); }
    if (P.getAt && t >= P.getAt) {
        P.getPct += 20; P.getAt = P.getPct >= 100 ? 0 : t + 0.5;
        if (P.getErr) { say(0, ((uint8_t[]){ 'R', '1', 'S', 0x11, 0, (uint8_t)P.getErr }), 6); P.getAt = 0; }
        else say(0, ((uint8_t[]){ 'R', '1', 'S', 0x11, P.getAt ? 1 : 2, (uint8_t)P.getPct }), 6);
    }
}

static void heard(const uint8_t *m, int n)
{
    if (n < 4 || m[0] != 'R' || m[1] != '1') return;
    if (m[2] == 'M' && n == 5) {
        int c = m[3];
        note("media %d %d", c, m[4]);
        if (P.playing >= 0 && c != 8) {
            int pos = P.pos + (P.playing ? (int)(fig_now() - P.posAt) : 0);
            P.pos = pos; P.posAt = fig_now();
            if (c == FIG_MEDIA_PLAY || c == FIG_MEDIA_PAUSE) P.playing = c == FIG_MEDIA_PLAY;
            else if (c == FIG_MEDIA_VOLUME_UP) P.vol = P.vol > 93 ? 100 : P.vol + 7;
            else if (c == FIG_MEDIA_VOLUME_DOWN) P.vol = P.vol < 7 ? 0 : P.vol - 7;
            else if (P.queue > 0) {
                const cp_item_t *s = &SONGS[c == 7 ? m[4] % P.queue : c == FIG_MEDIA_NEXT ? 0 : 1];
                snprintf(P.title, sizeof P.title, "%s", s->title); snprintf(P.artist, sizeof P.artist, "%s", s->artist);
                P.playing = 1; P.pos = 0;
            }
        }
        say_playing(0.15);
        if (c == 8 || c == 7) say_queue(0.2);
    } else if (m[2] == 'D' && m[3] == 1) {
        note("dial %.*s", n - 4, m + 4);
        say(0.4, ((uint8_t[]){ 'R', '1', 'D', 0x11, (uint8_t)P.call }), 5);
    } else if (m[2] == 'D') {
        static const char *F[4] = { "\xD8\xA3\xD8\xAD\xD9\x85\xD8\xAF|+201001234567", "Mom|+201009876543", "Omar|+201112223344", "Work|+201223334455" };
        note("favourites");
        for (int i = 0; i < 4; i++) { char h[6] = { 'R', '1', 'D', 0x10, (char)i, 4 }; say_text(0.1 + 0.03 * i, h, 6, F[i]); }
    } else if (m[2] == 'N' && n > 8) {
        const char *t = (const char *)m + 7;
        note("about %s|%.*s", t, n - 8 - (int)strlen(t), t + strlen(t) + 1);
    } else if (m[2] == 'R') {
        note("reply %.*s", n - 8, m + 8);
        uint8_t r[8]; memcpy(r, m, 8); r[3] = (uint8_t)P.reply;
        say(0.6, r, 8);
    } else if (m[2] == 'G') note(m[3] == 3 ? "gemini stop" : "gemini open");
    else if (m[2] == 'F' && n == 5) {
        if (m[4] != P.sosLast) note("sos %s", m[3] == 0x10 ? "fall" : "manual");      // (the same one again: the same call)
        P.sosLast = m[4];
        say(0.8, ((uint8_t[]){ 'R', '1', 'F', 0x10, (uint8_t)P.sos }), 5);
    } else if (m[2] == 'P') { note("weather"); say_weather(0.4); }
    else if (m[2] == 'C') {
        if (m[3] == CP_CAM_OPEN) {
            note("camera open");
            if (P.cam) cam_state(0.4, P.cam == 1 ? CP_CAM_TOUCH : CP_CAM_FAILED, P.cam == 2);
            else { P.camOn = true; P.camNext = fig_now() + 0.7; cam_state(0.5, CP_CAM_READY, 0); }
        } else if (m[3] == CP_CAM_SHOOT && P.camOn) {
            int s = n > 4 ? m[4] : 0;
            note("shutter %d", s);
            for (int i = s; i > 0; i--) cam_state(0.05 + s - i, CP_CAM_COUNTING, i);
            P.camShot = fig_now() + 0.2 + s;
        } else if (m[3] == CP_CAM_FLIP) { P.camFront = !P.camFront; note("flip"); cam_state(0.3, CP_CAM_READY, 0); }
        else if (m[3] == CP_CAM_CLOSE) { P.camOn = false; P.camShot = 0; note("camera closed"); }
    } else if (m[2] == 'S') {
        if (m[3] == 1) { note("store"); say_store(0.6); }
        else { note("get %.*s", n - 4, m + 4); P.getPct = 0; P.getAt = fig_now() + 0.5; }
    } else if (m[2] == 'U') {
        note(m[3] == CP_UP_CHECK ? "update check" : "update install");
        if (P.upErr) say_update(0.4, CP_UP_FAILED, P.upErr);
        else if (m[3] == CP_UP_CHECK) say_update(0.4, P.ver[0] ? CP_UP_AVAILABLE : CP_UP_NONE, 0);
        else for (int i = 0; i <= 10; i++) say_update(0.2 + i * 0.4, i < 10 ? CP_UP_FETCHING : CP_UP_INSTALLING, i < 10 ? i * 10 : 0);
    } else if (m[2] == 'V') {
        int seq = m[8] | m[9] << 8, h = m[3] & 1 ? 12 : 10;
        if (m[3] & 1) { P.clipN = 0; P.seq = 0; P.lost = false; memcpy(&P.key, m + 4, 4); }
        if (seq != P.seq) P.lost = true;
        P.seq = seq + 1;
        P.clip = realloc(P.clip, P.clipN + 128);
        memcpy(P.clip + P.clipN, m + h, (size_t)(n - h));
        P.clipN += (size_t)(n - h);
        if (m[3] & 2) clip_end();
    }
}

int board_phone_rpc(const void *msg, int n)
{
    if (!P.on) return fig_phone_linked() ? FIG_OK : FIG_ERR_OFFLINE;      // (`console watch phone`: an app's request goes nowhere)
    if (fig_now() - P.outAt > 0.02) { P.outAt = fig_now(); P.outN = 0; }  // the phone took what was there
    if (P.outN == OUT) return FIG_ERR_BUSY;
    P.outN++;
    heard(msg, n);
    return FIG_OK;
}
bool board_companion_link(void) { return P.on; }
int board_companion_recv(void *b, int cap)
{
    if (P.on && !P.deaf) phone_goes();
    for (int i = 0; i < P.inN; i++) {
        if (P.in[i].at > fig_now()) continue;
        int n = P.in[i].n < cap ? P.in[i].n : cap;
        memcpy(b, P.in[i].b, (size_t)n);
        memmove(&P.in[i], &P.in[i + 1], (size_t)(--P.inN - i) * sizeof P.in[0]);
        return n;
    }
    return 0;
}

bool host_companion_expect(const char *words) { return strstr(P.log, words) != NULL; }
const char *host_companion_log(void) { return P.log; }
bool host_companion(const char *args)
{
    char w[16] = "", v[16] = "";
    int k = 0;
    sscanf(args, "%15s %n%15s", w, &k, v);
    const char *rest = args + k;
    if (!strcmp(w, "on") || !strcmp(w, "deaf")) { P.on = true; P.deaf = w[0] == 'd'; if (!P.deaf) { say_playing(0.3); say_queue(0.35); } }
    else if (!strcmp(w, "off")) { P.on = false; P.inN = 0; }
    else if (!strcmp(w, "playing") || !strcmp(w, "paused")) {
        char t[200]; snprintf(t, sizeof t, "%s", rest);
        char *bar = strchr(t, '|'), *sp = bar ? strrchr(bar, ' ') : NULL;
        int pos = 0, dur = 0;
        if (sp) { char *s2 = sp; while (s2 > bar && s2[-1] != ' ') s2--; if (s2 > bar && sscanf(s2, "%d %d", &pos, &dur) == 2) s2[-1] = 0; }
        if (bar) *bar++ = 0;
        snprintf(P.title, sizeof P.title, "%s", t); snprintf(P.artist, sizeof P.artist, "%s", bar ? bar : "");
        P.playing = w[1] == 'l'; P.pos = pos; P.dur = dur; P.posAt = fig_now();
        if (P.on) { say_playing(0.1); say_queue(0.15); }
    }
    else if (!strcmp(w, "nothing") || !strcmp(w, "noaccess")) { P.playing = w[2] == 't' ? -1 : -2; if (P.on) say_playing(0.1); }
    else if (!strcmp(w, "queue")) {
        if (!strcmp(v, "drop")) P.drop = true; else P.queue = !strcmp(v, "none") ? -1 : atoi(v);
        if (P.on) say_queue(0.1);
    }
    else if (!strcmp(w, "gemini")) {
        P.gemErr = !strcmp(v, "error") ? atoi(rest + 5) : 0;
        const char *bar = strchr(rest, '|');
        if (!P.gemErr && bar) { snprintf(P.heard, sizeof P.heard, "%.*s", (int)(bar - rest), rest); snprintf(P.answer, sizeof P.answer, "%s", bar + 1); }
    }
    else if (!strcmp(w, "write")) snprintf(P.write, sizeof P.write, "%s", rest);
    else if (!strcmp(w, "weather")) {
        P.city[0] = 0;
        P.wxErr = !strcmp(v, "error") ? atoi(rest + 5) : 0;       // 1 no internet, 2 the site, 5 no location
        int at = 0;
        if (sscanf(rest, "%d %d %n", &P.temp, &P.wmo, &at) >= 2 && at) { snprintf(P.city, sizeof P.city, "%s", rest + at); if (P.on) say_weather(0.1); }
    }
    else if (!strcmp(w, "camera")) P.cam = !strcmp(v, "touch") ? 1 : !strcmp(v, "denied") ? 2 : !strcmp(v, "off") ? 3 : 0;
    else if (!strcmp(w, "store")) { P.shelfErr = !strcmp(v, "error") ? atoi(rest + 5) : 0; P.shelf = !strcmp(v, "off") ? -1 : P.shelfErr ? 0 : atoi(v); }
    else if (!strcmp(w, "get")) P.getErr = !strcmp(v, "error") ? atoi(rest + 5) : 0;
    else if (!strcmp(w, "update")) {
        P.upErr = !strcmp(v, "error") ? atoi(rest + 5) : 0;
        if (!strcmp(v, "none")) P.ver[0] = 0;
        else if (!P.upErr) {
            const char *bar = strchr(rest, '|');
            snprintf(P.ver, sizeof P.ver, "%.*s", bar ? (int)(bar - rest) : 23, rest); snprintf(P.notes, sizeof P.notes, "%s", bar ? bar + 1 : "");
            if (P.on) say_update(0.1, CP_UP_AVAILABLE, 0);
        }
    }
    else if (!strcmp(w, "reply")) P.reply = !strcmp(v, "ok");
    else if (!strcmp(w, "call")) P.call = !strcmp(v, "ok") ? 1 : !strcmp(v, "denied") ? 2 : 0;
    else if (!strcmp(w, "sos")) P.sos = !strcmp(v, "call") ? 1 : !strcmp(v, "alarm") ? 2 : !strcmp(v, "dial") ? 3 : 0;
    else return false;
    return true;
}
