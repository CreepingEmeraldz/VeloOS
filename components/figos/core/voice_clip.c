// voice_clip.h: the coder, its blocks, and whether anybody speaks.
#include "voice_clip.h"

#include <math.h>
#include <string.h>

#include "audio.h"
#include "esp_heap_caps.h"

#define FRAME 320                        // 20 ms at 16 kHz

static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
    8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

voice_clip_t *vc_new(int gain)
{
    voice_clip_t *c = heap_caps_calloc(1, sizeof *c, MALLOC_CAP_SPIRAM);
    if (!c) return NULL;
    if (!(c->block[0] = heap_caps_malloc(VC_BLOCK, MALLOC_CAP_SPIRAM))) { heap_caps_free(c); return NULL; }
    c->half = -1;
    c->gain = (uint8_t)(gain < 1 ? 1 : gain > 16 ? 16 : gain);
    return c;
}

void vc_free(voice_clip_t *c)
{
    if (!c) return;
    for (int i = 0; i < VC_BLOCKS; i++) heap_caps_free(c->block[i]);
    heap_caps_free(c);
}

static int code(voice_clip_t *c, int s)  // one sample, IMA
{
    static const int8_t MOVE[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    int step = STEP[c->idx], diff = s - c->pred, out = 0, delta = step >> 3;
    if (diff < 0) { out = 8; diff = -diff; }
    for (int bit = 4; bit; bit >>= 1, step >>= 1) if (diff >= step) { out |= bit; diff -= step; delta += step; }
    c->pred += out & 8 ? -delta : delta;
    c->pred = c->pred > 32767 ? 32767 : c->pred < -32768 ? -32768 : c->pred;
    c->idx += MOVE[out & 7];
    c->idx = c->idx < 0 ? 0 : c->idx > 88 ? 88 : c->idx;
    return out;
}

static bool put(voice_clip_t *c, int s)  // one sample of 8 kHz
{
    int v = code(c, s);
    if (c->half < 0) { c->half = v; return true; }                       // the low nibble first
    size_t b = c->bytes / VC_BLOCK;
    if (b >= VC_BLOCKS || (!c->block[b] && !(c->block[b] = heap_caps_malloc(VC_BLOCK, MALLOC_CAP_SPIRAM)))) { c->full = true; return false; }
    c->block[b][c->bytes++ % VC_BLOCK] = (uint8_t)(c->half | v << 4);
    c->half = -1;
    return true;
}

bool vc_add(voice_clip_t *c, const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n && !c->full; i++) {
        c->sum += (float)pcm[i] * pcm[i];
        if (++c->inFrame == FRAME) {
            int k = (int)-lrintf(10 * log10f(c->sum / FRAME / (32768.0f * 32768.0f) + 1e-10f));
            c->hist[k < 0 ? 0 : k > 96 ? 96 : k]++;
            c->sum = 0; c->inFrame = 0;
        }
        c->samples++;
        int s = pcm[i] * c->gain;
        s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
        // every second one, with its neighbours, so what is over 4 kHz doesn't fold into the voice
        if (!c->odd) c->even = (int16_t)s;
        else {
            if (!c->any) { c->before = c->even; c->any = true; }
            put(c, (c->before + 2 * c->even + s) / 4);
            c->before = (int16_t)s;
        }
        c->odd = !c->odd;
    }
    return !c->full;
}

void vc_read(const voice_clip_t *c, size_t at, uint8_t *to, size_t n)
{
    while (n) {
        size_t o = at % VC_BLOCK, k = VC_BLOCK - o < n ? VC_BLOCK - o : n;
        memcpy(to, c->block[at / VC_BLOCK] + o, k);
        to += k; at += k; n -= k;
    }
}

float vc_seconds(const voice_clip_t *c) { return (float)c->samples / AUDIO_RATE; }

// Speech is a frame 12 dB over the clip's floor (its quietest 15 %) and over −45 dBFS once the clip is as loud as it
// should be (its 200 loudest ms, but for the 60 loudest, at −20 dBFS; 12 times louder at most); 10 of them are words.
bool vc_speech(const voice_clip_t *c)
{
    int all = 0, loud = 0, floorAt = 96, voiced = 0;
    for (int k = 0; k <= 96; k++) all += c->hist[k];
    if (all < 15) return false;                                          // under 0.3 s: nothing said
    for (int seen = 0; loud < 96 && (seen += c->hist[loud]) < 13; loud++) {}
    int lift = loud - 20 < 0 ? 0 : loud - 20 > 21 ? 21 : loud - 20;
    for (int k = 96, seen = 0; k >= 0; k--) if ((seen += c->hist[k]) >= all * 15 / 100 + 1) { floorAt = k; break; }
    int gate = floorAt - 12 < 45 + lift ? floorAt - 12 : 45 + lift;      // (in dB under full: a smaller number is louder)
    for (int k = 0; k <= gate && k <= 96; k++) voiced += c->hist[k];
    return voiced >= 10;
}

// A board that records into one piece of memory: its samples made a clip as it stops. The watch makes them as they come.
__attribute__((weak)) voice_clip_t *audio_rec_take(void)
{
    size_t n = 0;
    const int16_t *pcm = audio_rec_stop(&n);
    if (!pcm || !n) return NULL;
    voice_clip_t *c = vc_new(1);
    if (c) vc_add(c, pcm, n);
    return c;
}
