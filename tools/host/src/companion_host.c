// The phone with IDK Companion on it, as a scenario plays it (the word `companion`). The firmware's own service
// (core/companion.c) speaks to it over the same two calls as on the watch, with the watch's limits: a link that holds
// four messages, taken away once a frame, and answers that come a moment later.
//
//   companion on|off|deaf            its link; deaf: connected, and nothing answers
//   companion playing TITLE|ARTIST [POS DUR]    companion paused …   companion nothing   companion noaccess
//   companion queue N|none|drop      N songs of a made-up list; the player shares none; one item is lost on the way
//   companion gemini HEARD|ANSWER    the next questions' answer (cut into messages as the app cuts it)
//   companion gemini error 1…4       no key, no words heard, no internet, refused
//   companion reply ok|fail          companion call ok|denied|fail      companion sos call|alarm|dial|fail
//   expect companion WORDS           among what it was asked since the start (its log)
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    char log[8192];
} P = { .playing = -1, .queue = 4, .vol = 40, .reply = 1, .call = 1, .sos = 1, .sosLast = -1 };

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
    note("voice %s %.1f s level %.0f%s", P.key == CP_ASK ? "gemini" : "reply", P.clipN / 4000.0,
         P.clipN ? sqrt(sum / (P.clipN * 2)) : 0, P.lost ? " (a part missing)" : "");
    uint8_t r[8] = { 'R', '1', 'V', P.lost ? 5 : 2, (uint8_t)P.key, (uint8_t)(P.key >> 8), (uint8_t)(P.key >> 16), (uint8_t)(P.key >> 24) };
    say(0.1, r, 8);
    if (P.lost) { P.lost = false; return; }
    if (P.key != CP_ASK) { r[3] = (uint8_t)P.reply; say(1.2, r, 8); return; }
    if (P.gemErr) { uint8_t e[5] = { 'R', '1', 'G', 0x2F, (uint8_t)P.gemErr }; say(1.5, e, 5); return; }
    say_text(1.0, "R1G\x20\x01", 5, P.heard);
    int n = (int)strlen(P.answer), at = 0, k = 0;
    do {
        int l = n - at > 122 ? 122 : n - at;
        while (at + l < n && ((uint8_t)P.answer[at + l] & 0xC0) == 0x80) l--;
        uint8_t b[128] = { 'R', '1', 'G', 0x21, (uint8_t)k, (uint8_t)(at + l == n) };
        memcpy(b + 6, P.answer + at, (size_t)l);
        say(2.5 + 0.05 * k++, b, 6 + l);
        at += l;
    } while (at < n);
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
    else if (!strcmp(w, "reply")) P.reply = !strcmp(v, "ok");
    else if (!strcmp(w, "call")) P.call = !strcmp(v, "ok") ? 1 : !strcmp(v, "denied") ? 2 : 0;
    else if (!strcmp(w, "sos")) P.sos = !strcmp(v, "call") ? 1 : !strcmp(v, "alarm") ? 2 : !strcmp(v, "dial") ? 3 : 0;
    else return false;
    return true;
}
