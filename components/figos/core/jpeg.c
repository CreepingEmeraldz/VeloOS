#include "jpeg.h"

#include <string.h>

#include "esp_heap_caps.h"

typedef struct { uint8_t len[256], val[256]; uint16_t first[17], at[17], count[17]; uint8_t quick[256], qlen[256]; } huff_t;
typedef struct {
    const uint8_t *p, *end;
    uint32_t bits; int nbits;
    bool dry;                            // past the end: zeros from here
    huff_t h[4];                         // DC 0, 1, AC 0, 1
    uint16_t q[4][64];
    struct { uint8_t id, hs, vs, q, dc, ac; int pred; } c[3];
    int nc, w, h_, restart;
    int16_t coef[64];
    uint8_t y[4][64], cb[64], cr[64];
} jd_t;

static const uint8_t ZIG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

// ----- the entropy-coded bits -----

static void fill(jd_t *d)
{
    while (d->nbits <= 24) {
        uint32_t v = 0;
        if (d->p < d->end) {
            v = *d->p;
            if (v == 0xFF) {
                if (d->p + 1 < d->end && d->p[1] == 0) d->p += 2;
                else { v = 0; d->dry = true; }       // a marker: zeros until it is taken (restart)
            } else d->p++;
        } else d->dry = true;
        d->bits |= v << (24 - d->nbits);
        d->nbits += 8;
    }
}
static int take(jd_t *d, int n)
{
    if (!n) return 0;
    if (d->nbits < n) fill(d);
    int v = (int)(d->bits >> (32 - n));
    d->bits <<= n; d->nbits -= n;
    return v;
}
static int symbol(jd_t *d, const huff_t *h)
{
    if (d->nbits < 16) fill(d);
    int k = (int)(d->bits >> 24);
    if (h->qlen[k]) { d->bits <<= h->qlen[k]; d->nbits -= h->qlen[k]; return h->quick[k]; }
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = code << 1 | (int)(d->bits >> 31);
        d->bits <<= 1; d->nbits--;
        int i = code - h->first[l];
        if (i >= 0 && i < h->count[l] && h->at[l] + i < 256) return h->val[h->at[l] + i];
    }
    return -1;
}
static int extend(int v, int n) { return n && v < 1 << (n - 1) ? v - (1 << n) + 1 : v; }

// ----- the inverse transform: whole numbers, 12-bit constants, rows then columns -----

#define F(x) ((int)((x) * 4096 + 0.5))
static void idct1(const int *s, int st, int *o)      // o: the eight outputs, unscaled
{
    int p2 = s[2 * st], p3 = s[6 * st], p1 = (p2 + p3) * F(0.5411961);
    int t2 = p1 - p3 * F(1.847759065), t3 = p1 + p2 * F(0.765366865);
    int t0 = (s[0] + s[4 * st]) * 4096, t1 = (s[0] - s[4 * st]) * 4096;
    int x0 = t0 + t3, x3 = t0 - t3, x1 = t1 + t2, x2 = t1 - t2;
    t0 = s[7 * st]; t1 = s[5 * st]; t2 = s[3 * st]; t3 = s[st];
    p3 = t0 + t2; int p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2;
    int p5 = (p3 + p4) * F(1.175875602);
    t0 *= F(0.298631336); t1 *= F(2.053119869); t2 *= F(3.072711026); t3 *= F(1.501321110);
    p1 = p5 - p1 * F(0.899976223); p2 = p5 - p2 * F(2.562915447);
    p3 *= -F(1.961570560); p4 *= -F(0.390180644);
    t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;
    o[0] = x0 + t3; o[7] = x0 - t3; o[1] = x1 + t2; o[6] = x1 - t2;
    o[2] = x2 + t1; o[5] = x2 - t1; o[3] = x3 + t0; o[4] = x3 - t0;
}
static uint8_t clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }
static void idct(const int16_t *c, uint8_t *out)
{
    int in[64], m[64], o[8];
    for (int i = 0; i < 64; i++) in[i] = c[i];
    for (int x = 0; x < 8; x++) {
        if (!(in[x + 8] | in[x + 16] | in[x + 24] | in[x + 32] | in[x + 40] | in[x + 48] | in[x + 56])) {   // (most: the same, without the sums)
            for (int y = 0; y < 8; y++) m[y * 8 + x] = in[x] * 4 < -16383 ? -16383 : in[x] * 4 > 16383 ? 16383 : in[x] * 4;
            continue;
        }
        idct1(in + x, 8, o);
        for (int y = 0; y < 8; y++) { int v = (o[y] + 512) >> 10; m[y * 8 + x] = v < -16383 ? -16383 : v > 16383 ? 16383 : v; }
    }
    for (int y = 0; y < 8; y++) {
        idct1(m + y * 8, 1, o);
        for (int x = 0; x < 8; x++) out[y * 8 + x] = clip8(((o[x] + (1 << 16)) >> 17) + 128);
    }
}

static bool block(jd_t *d, int ci, uint8_t *out)
{
    const uint16_t *q = d->q[d->c[ci].q];
    memset(d->coef, 0, sizeof d->coef);
    int n = symbol(d, &d->h[d->c[ci].dc]);
    if (n < 0 || n > 11) return false;
    d->c[ci].pred = (int16_t)(d->c[ci].pred + extend(take(d, n), n));
    n = d->c[ci].pred * q[0];                        // (16 bits by 8, or by 16 in a damaged file)
    d->coef[0] = (int16_t)(n < -8191 ? -8191 : n > 8191 ? 8191 : n);
    bool flat = true;
    for (int k = 1; k < 64; k++) {
        int rs = symbol(d, &d->h[2 + d->c[ci].ac]);
        if (rs < 0) return false;
        int s = rs & 15;
        if (!s) { if (rs != 0xF0) break; k += 15; continue; }
        k += rs >> 4;
        if (k > 63) return false;
        int v = extend(take(d, s), s) * q[k];
        d->coef[ZIG[k]] = (int16_t)(v < -8191 ? -8191 : v > 8191 ? 8191 : v);
        flat = false;
    }
    if (flat) memset(out, clip8(((d->coef[0] + 4) >> 3) + 128), 64); else idct(d->coef, out);
    return true;
}

// ----- the headers -----

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }

static bool tables(jd_t *d, int m, const uint8_t *p, const uint8_t *e)
{
    if (m == 0xDB) while (p < e) {
        int t = *p & 15, wide = *p >> 4; p++;
        if (t > 3 || wide > 1 || e - p < 64 << wide) return false;
        for (int i = 0; i < 64; i++) { d->q[t][i] = (uint16_t)(wide ? be16(p) : *p); p += 1 + wide; }
    }
    if (m == 0xC4) while (p < e) {
        if (e - p < 17) return false;
        int cls = *p >> 4, id = *p & 15, n = 0, code = 0;
        if (cls > 1 || id > 1) return false;
        huff_t *h = &d->h[cls * 2 + id];
        memset(h, 0, sizeof *h);
        for (int l = 1; l <= 16; l++) {
            h->count[l] = p[l]; h->first[l] = (uint16_t)code; h->at[l] = (uint16_t)n;
            n += p[l]; code = (code + p[l]) << 1;
        }
        p += 17;
        if (n > 256 || e - p < n) return false;
        memcpy(h->val, p, (size_t)n); p += n;
        for (int l = 1; l <= 8; l++)                 // the short codes, at a glance
            for (int i = 0; i < h->count[l]; i++) {
                int c = (h->first[l] + i) << (8 - l);
                for (int j = 0; j < 1 << (8 - l) && c + j < 256; j++) { h->quick[c + j] = h->val[h->at[l] + i]; h->qlen[c + j] = (uint8_t)l; }
            }
    }
    return true;
}

/// Up to the picture's data (d->p: its first byte). size_only: up to its size.
static bool head(jd_t *d, const uint8_t *b, size_t n, bool size_only)
{
    const uint8_t *p = b, *end = b + n;
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return false;
    p += 2;
    while (end - p >= 4) {
        if (*p != 0xFF) return false;
        while (p < end && *p == 0xFF) p++;
        if (end - p < 3) return false;
        int m = *p++;
        uint32_t len = be16(p);
        if (len < 2 || (size_t)(end - p) < len) return false;
        const uint8_t *s = p + 2, *e = p + len;
        p = e;
        if (m == 0xC0 || m == 0xC1) {
            if (e - s < 6 || s[0] != 8) return false;
            d->h_ = (int)be16(s + 1); d->w = (int)be16(s + 3); d->nc = s[5];
            if (d->w < 1 || d->h_ < 1 || d->w > 1024 || d->h_ > 1024 || (d->nc != 1 && d->nc != 3) || e - s < 6 + 3 * d->nc) return false;
            if (size_only) return true;
            for (int i = 0; i < d->nc; i++) {
                const uint8_t *c = s + 6 + 3 * i;
                d->c[i].id = c[0]; d->c[i].hs = c[1] >> 4; d->c[i].vs = c[1] & 15; d->c[i].q = c[2] & 3;
            }
            if (d->nc == 1) d->c[0].hs = d->c[0].vs = 1;
            else if (d->c[1].hs != 1 || d->c[1].vs != 1 || d->c[2].hs != 1 || d->c[2].vs != 1) return false;
            if (d->c[0].hs < 1 || d->c[0].hs > 2 || d->c[0].vs < 1 || d->c[0].vs > 2) return false;
        } else if (m >= 0xC2 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) return false;   // progressive and the like
        else if (m == 0xDD && e - s >= 2) d->restart = (int)be16(s);
        else if (m == 0xDA) {
            if (!d->nc || e - s < 1 || s[0] != d->nc || e - s < 1 + 2 * d->nc) return false;
            for (int i = 0; i < d->nc; i++) { d->c[i].dc = s[2 + 2 * i] >> 4 & 1; d->c[i].ac = s[2 + 2 * i] & 1; }
            d->p = p; d->end = end;
            return true;
        } else if (!size_only && !tables(d, m, s, e)) return false;
    }
    return false;
}

bool fig__jpeg_size(const uint8_t *b, size_t n, int *w, int *h)
{
    jd_t *d = heap_caps_calloc(1, sizeof *d, MALLOC_CAP_SPIRAM);
    bool ok = d && head(d, b, n, true);
    if (ok) { *w = d->w; *h = d->h_; }
    heap_caps_free(d);
    return ok;
}

bool fig__jpeg(const uint8_t *b, size_t n, uint16_t *px, int w, int h)
{
    jd_t *d = heap_caps_calloc(1, sizeof *d, MALLOC_CAP_SPIRAM);
    bool ok = d && head(d, b, n, false) && d->w == w && d->h_ == h;
    if (ok) {
        const int hs = d->c[0].hs, vs = d->c[0].vs, mw = 8 * hs, mh = 8 * vs;
        memset(d->cb, 128, 64); memset(d->cr, 128, 64);
        int left = d->restart;
        for (int my = 0; my < h && ok; my += mh)
            for (int mx = 0; mx < w; mx += mw) {
                if (d->restart && !left) {           // the next restart marker
                    d->bits = 0; d->nbits = 0; d->dry = false;
                    while (d->p + 1 < d->end && !(d->p[0] == 0xFF && (d->p[1] & 0xF8) == 0xD0)) d->p++;
                    if (d->p + 1 < d->end) d->p += 2;
                    for (int i = 0; i < 3; i++) d->c[i].pred = 0;
                    left = d->restart;
                }
                left--;
                for (int i = 0; i < hs * vs && ok; i++) ok = block(d, 0, d->y[i]);
                if (d->nc == 3) ok = ok && block(d, 1, d->cb) && block(d, 2, d->cr);
                if (!ok) break;
                const int yn = h - my < mh ? h - my : mh, xn = w - mx < mw ? w - mx : mw;
                for (int y = 0; y < yn; y++) {
                    uint16_t *o = px + (my + y) * w + mx;
                    const uint8_t *cb = d->cb + (y >> (vs - 1)) * 8, *cr = d->cr + (y >> (vs - 1)) * 8;
                    for (int x = 0; x < xn; x++) {
                        int l = d->y[(y >> 3) * hs + (x >> 3)][(y & 7) * 8 + (x & 7)];
                        int u = cb[x >> (hs - 1)] - 128, v = cr[x >> (hs - 1)] - 128;
                        // rounded to 5, 6 and 5 bits with an ordered dither, so a sky has no steps in it
                        static const int8_t D[4] = { 0, 4, 6, 2 };
                        const int t = D[(y & 1) * 2 + (x & 1)];
                        int r = clip8(l + ((v * 1436) >> 10) + t), g = clip8(l - ((u * 352 + v * 731) >> 10) + (t >> 1)), c = clip8(l + ((u * 1815) >> 10) + t);
                        o[x] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | c >> 3);
                    }
                }
            }
    }
    heap_caps_free(d);
    return ok;
}
