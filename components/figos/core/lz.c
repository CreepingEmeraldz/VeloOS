#include "lz.h"

#include <stdbool.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int more(uint8_t *out, int o, int v) { for (v -= 15; v >= 255; v -= 255) out[o++] = 255; out[o++] = (uint8_t)v; return o; }

/// len bytes as they are from s, then a match of m bytes (0: none, the end) back bytes before.
static int put(uint8_t *out, int o, int cap, const uint8_t *s, int len, int m, int back)
{
    if (o < 0 || o + len + len / 255 + m / 255 + 6 > cap) return -1;
    const int k = m ? m - 4 : 0;
    out[o++] = (uint8_t)((len < 15 ? len : 15) << 4 | (k < 15 ? k : 15));
    if (len >= 15) o = more(out, o, len);
    memcpy(out + o, s, (size_t)len); o += len;
    if (!m) return o;
    out[o++] = (uint8_t)back; out[o++] = (uint8_t)(back >> 8);
    return k >= 15 ? more(out, o, k) : o;
}
int fig__lz(const uint8_t *in, int n, uint8_t *out, int cap, void *work)
{
    uint32_t *at = work;                             // where four such bytes were last, one more (0: nowhere)
    memset(at, 0, FIG_LZ_WORK);
    int o = 0, from = 0;
    for (int i = 0; i + 4 <= n && o >= 0;) {
        const uint32_t v = rd32(in + i), h = v * 2654435761u >> 20;
        const int was = (int)at[h] - 1;
        at[h] = (uint32_t)i + 1;
        if (was < 0 || i - was > 65535 || rd32(in + was) != v) { i++; continue; }
        int m = 4;
        while (i + m < n && in[was + m] == in[i + m]) m++;
        o = put(out, o, cap, in + from, i - from, m, i - was);
        i += m; from = i;
    }
    if (o >= 0) o = put(out, o, cap, in + from, n - from, 0, 0);
    return o < 0 ? 0 : o;
}
static bool count(const uint8_t *in, int n, int *i, int *v)
{
    if (*v < 15) return true;
    for (int b = 255; b == 255;) { if (*i >= n || *v > 1 << 24) return false; *v += b = in[(*i)++]; }
    return true;
}
int fig__unlz(const uint8_t *in, int n, uint8_t *out, int cap)
{
    int o = 0;
    for (int i = 0; i < n;) {
        const int t = in[i++];
        int len = t >> 4, m = t & 15;
        if (!count(in, n, &i, &len) || len > n - i || len > cap - o) return -1;
        memcpy(out + o, in + i, (size_t)len); o += len; i += len;
        if (i == n) return o;
        if (i + 2 > n) return -1;
        const int back = in[i] | in[i + 1] << 8;
        i += 2;
        if (!count(in, n, &i, &m)) return -1;
        m += 4;
        if (!back || back > o || m > cap - o) return -1;
        if (back >= m) memcpy(out + o, out + o - back, (size_t)m); else for (int k = 0; k < m; k++) out[o + k] = out[o + k - back];
        o += m;
    }
    return -1;
}
