// The watch's mic as the stock recorder gives it, made into a clip: which channels it has, its level for the meter, and
// a gain. Measured on a watch (cmf-watch-sdk docs/abi-1.4.md "Mic", 2026-11-26): two channels, 63,000 B/s, channel 0 the
// mic; speech is quiet (peaks 3,500…4,500 of 32,767) over a noise of about 50 RMS. The emulator gives one, 32,000 B/s.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MIC_WINDOW_MS 400
#define MIC_STEREO_BPS 44000             // one channel never comes near it, with 4 KB still in the stock's ring too
#define MIC_LIFT_DB 14                   // what the meter adds: speech near this mic reads as it does on the reference board
#define MIC_FRAME 320                    // 20 ms

typedef struct { uint32_t t0, bytes, total, best; bool counting, stereo; } mic_t;

// One read of k bytes at `now`. The rate is counted from a read that emptied the ring, so a recorder that starts late
// counts for nothing, and over every window: samples lost in one make two channels look like one, never the reverse.
// True: it has two (from now on).
static inline bool mic_count(mic_t *m, uint32_t k, uint32_t now, bool last)
{
    m->total += k;
    if (!m->counting) { if (k) { m->counting = true; m->t0 = now; m->bytes = 0; } return false; }
    m->bytes += k;
    uint32_t ms = now - m->t0;
    if (ms < (last ? MIC_WINDOW_MS / 2 : MIC_WINDOW_MS)) return false;
    uint32_t bps = m->bytes * 1000u / ms;
    if (bps > m->best) m->best = bps;
    m->t0 = now; m->bytes = 0;
    if (m->stereo || bps < MIC_STEREO_BPS) return false;
    return m->stereo = true;
}

// channel 0 of n interleaved samples, in place at `to`; how many it is
static inline size_t mic_ch0(int16_t *to, const int16_t *from, size_t n)
{
    n /= 2;
    for (size_t i = 0; i < n; i++) to[i] = from[2 * i];
    return n;
}

static inline float mic_dbfs(const int16_t *s, size_t n, int step)
{
    float sum = 0;
    size_t c = 0;
    for (size_t i = 0; i < n; i += (size_t)step, c++) sum += (float)s[i] * s[i];
    return 10 * log10f(sum / (float)(c ? c : 1) / (32768.0f * 32768.0f) + 1e-10f);
}
// The meter: speech's −45…−10 dBFS as 0…1 (core/audio.c's) after the lift; up at once, down over about 100 ms, so a word
// between two frames of the screen still shows.
static inline float mic_meter(float was, float db)
{
    float v = (db + MIC_LIFT_DB + 45) / 35;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return was < 0 || v >= was ? v : was + (v - was) * 0.2f;
}

// The clip brought to a steady loudness (12× at most, as the SDK's voice typing): its 200 loudest ms, but for the 60
// loudest (a knock on the glass), to −20 dBFS, which leaves its peaks room. The gain it used.
static inline float mic_gain(int16_t *s, size_t n)
{
    uint16_t hist[97] = { 0 };
    for (size_t f = 0; f + MIC_FRAME <= n; f += MIC_FRAME) {
        int k = (int)-mic_dbfs(s + f, MIC_FRAME, 1);
        hist[k < 0 ? 0 : k > 96 ? 96 : k]++;
    }
    int k = 0;
    for (int seen = 0; k < 96 && (seen += hist[k]) < 13; k++) {}
    float g = powf(10, (float)(k - 20) / 20);
    g = g < 1 ? 1 : g > 12 ? 12 : g;
    if (g > 1.05f)
        for (size_t i = 0; i < n; i++) {
            float v = s[i] * g;
            s[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    return g;
}
