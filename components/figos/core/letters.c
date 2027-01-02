#include "letters.h"

#include <string.h>
#include "board.h"
#include "esp_heap_caps.h"
#include "fig_err.h"
#include "gfx.h"
#include "figos.h"

#define PLACES 256
#define ALL_BYTES (160 * 1024)             // of them together, at most
#define LEAVE_KB 200                       // none is taken where less would stay free
#define ONE_BYTES 6144                     // one, at most
#define UNIT_BYTES 45                      // a unit, at most
#define PART 116                           // bytes of one in a message, but the last
#define ASK_S 4.0                          // asked again after
#define AGAIN_S 60.0                       // one there is none of: after

typedef struct {
    letter_t l;
    uint32_t used;
    char s[UNIT_BYTES + 1];
    uint8_t n, tries;
    uint8_t *d;                            // what came (the head, then the pixels)
    uint16_t size, got;
    uint64_t parts;
    double at;
} place_t;
static place_t *P;                         // [PLACES], PSRAM
static uint32_t tick, gens, bytes;
static bool wanted;
uint32_t fig__letters_ver = 1;
extern bool board_companion_link(void);

static uint32_t hash(const char *s, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u; return h; }
static int next_cp(const char *s, const char *e, uint32_t *cp)       // its bytes (0: none, or a damaged one)
{
    const uint8_t *p = (const uint8_t *)s;
    if (s >= e) return 0;
    const int n = p[0] < 0x80 ? 1 : p[0] >= 0xF0 && p[0] < 0xF5 ? 4 : p[0] >= 0xE0 && p[0] < 0xF0 ? 3 : p[0] >= 0xC2 && p[0] < 0xE0 ? 2 : 0;
    if (!n || e - s < n) return 0;
    uint32_t c = n == 1 ? p[0] : p[0] & (0x7Fu >> n);
    for (int i = 1; i < n; i++) { if ((p[i] & 0xC0) != 0x80) return 0; c = c << 6 | (p[i] & 63u); }
    *cp = c;
    return n;
}
static bool alone(uint32_t c)              // each stands by itself: Chinese, Japanese, Korean
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xA000 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
           (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
}
static bool picture(uint32_t c)            // an emoji, or a sign
{
    return (c >= 0x1F000 && c <= 0x1FAFF) || (c >= 0x2190 && c <= 0x21FF) || (c >= 0x2300 && c <= 0x23FF) || (c >= 0x2500 && c <= 0x27BF) || (c >= 0x2B00 && c <= 0x2BFF);
}
static bool joins(uint32_t c) { return (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F) || c == 0x20E3; }
static bool flag(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }

int fig__letters_unit(const char *s, const char *e, uint32_t cp, bool (*has)(void *ctx, uint32_t cp), void *ctx)
{
    uint32_t c;
    int n = next_cp(s, e, &c), k;
    if (!n) return 0;
    if (picture(cp)) {
        if (flag(cp) && (k = next_cp(s + n, e, &c)) && flag(c)) return n + k;
        while ((k = next_cp(s + n, e, &c)) && n + k <= UNIT_BYTES) {
            if (joins(c)) { n += k; continue; }
            uint32_t d;
            const int m = c == 0x200D ? next_cp(s + n + k, e, &d) : 0;      // (a family: joined by it)
            if (!m || n + k + m > UNIT_BYTES) break;
            n += k + m;
        }
        return n;
    }
    if (alone(cp)) { while ((k = next_cp(s + n, e, &c)) && (c == 0x3099 || c == 0x309A) && n + k <= UNIT_BYTES) n += k; return n; }
    while ((k = next_cp(s + n, e, &c)) && n + k <= UNIT_BYTES && c >= 0x80 && !alone(c) && !picture(c) && c != 0xA0 && !(c >= 0x2000 && c <= 0x200B) && !(c >= 0x200E && c <= 0x206F) && !has(ctx, c)) n += k;
    return n;
}

static void let_go(place_t *p)
{
    if (p->d) { bytes -= p->size; heap_caps_free(p->d); }
    *p = (place_t){ 0 };
}
static place_t *oldest(const place_t *but)
{
    place_t *o = NULL;
    for (int i = 0; i < PLACES; i++) if (P[i].l.state && &P[i] != but && P[i].used != tick && (!o || P[i].used < o->used)) o = &P[i];
    return o;
}
int fig__letters_find(const char *s, int n, bool want)
{
    if (n < 1 || n > UNIT_BYTES) return -1;
    if (!P && !want) return board_companion_link() ? -2 : -1;
    if (!P && !(want && board_companion_link() && (P = heap_caps_calloc(PLACES, sizeof *P, MALLOC_CAP_SPIRAM)))) return -1;
    const uint32_t key = hash(s, n);
    place_t *room = NULL;
    for (int i = 0; i < PLACES; i++) {
        place_t *p = &P[i];
        if (!p->l.state) { if (!room) room = p; continue; }
        if (p->l.key != key || p->n != n || memcmp(p->s, s, (size_t)n)) continue;
        p->used = tick;
        if (p->l.state == 4 && want && fig_now() - p->at > AGAIN_S && board_companion_link()) { p->l.state = 1; p->tries = 0; wanted = true; }
        return p->l.state == 4 ? -1 : i;
    }
    if (!board_companion_link()) return -1;
    if (!want) return -2;
    if (!room && !(room = oldest(NULL))) return -1;
    let_go(room);
    room->l = (letter_t){ .key = key, .gen = ++gens & 0xFFFFF, .state = 1 };
    memcpy(room->s, s, (size_t)n); room->n = (uint8_t)n; room->used = tick;
    wanted = true;
    return (int)(room - P);
}
const letter_t *fig__letter(int i) { return P && i >= 0 && i < PLACES ? &P[i].l : NULL; }
float fig__letter_adv(int i, const char *s, int n)
{
    const letter_t *l = fig__letter(i);
    if (l && l->state == 3) return (float)l->adv / LETTERS_EM;
    uint32_t c = 0;
    float w = 0;
    for (int k; (k = next_cp(s, s + n, &c)); s += k, n -= k) {
        if (alone(c) || (picture(c) && !flag(c))) return 1;
        w += flag(c) ? 0.6f : 0.55f;
    }
    return w;
}
// Deflate (RFC 1951) without its wrapper, as the phone packs the pixels: two in a byte, the first above
typedef struct { const uint8_t *in, *end; uint32_t bits; int nbits; bool bad; } bits_t;
typedef struct { uint16_t count[16], sym[288]; } codes_t;
static uint32_t bits_of(bits_t *b, int n)
{
    while (b->nbits < n) {
        if (b->in < b->end) b->bits |= (uint32_t)*b->in++ << b->nbits;
        else if (b->nbits > 24 || b->bad) { b->bad = true; return 0; }
        else if (b->in++ > b->end + 4) { b->bad = true; return 0; }
        b->nbits += 8;
    }
    const uint32_t v = b->bits & ((1u << n) - 1);
    b->bits >>= n; b->nbits -= n;
    return v;
}
static void codes_of(codes_t *c, const uint8_t *len, int n)
{
    uint16_t at[16] = { 0 };
    memset(c->count, 0, sizeof c->count);
    for (int i = 0; i < n; i++) c->count[len[i]]++;
    c->count[0] = 0;
    for (int i = 1; i < 15; i++) at[i + 1] = (uint16_t)(at[i] + c->count[i]);
    for (int i = 0; i < n; i++) if (len[i]) c->sym[at[len[i]]++] = (uint16_t)i;
}
static int code(bits_t *b, const codes_t *c)
{
    int v = 0, first = 0, at = 0;
    for (int l = 1; l < 16 && !b->bad; l++) {
        v |= (int)bits_of(b, 1);
        const int n = c->count[l];
        if (v - first < n) return c->sym[at + v - first];
        at += n; first = (first + n) << 1; v <<= 1;
    }
    b->bad = true;
    return 256;
}
static bool unpack(const uint8_t *in, int n, uint8_t *out, int cap)
{
    static const uint16_t LEN[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t LEN_X[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t FAR[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t ORDER[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    struct { codes_t lit, far; uint8_t len[320]; } *t = heap_caps_malloc(sizeof *t, MALLOC_CAP_SPIRAM);
    bits_t b = { in, in + n, 0, 0, t == NULL };
    int o = 0;
    for (bool last = false; !last && !b.bad; ) {
        last = bits_of(&b, 1);
        const int kind = (int)bits_of(&b, 2);
        if (kind == 0) {
            b.bits = 0; b.nbits = 0;
            if (b.end - b.in < 4) { b.bad = true; break; }
            int k = b.in[0] | b.in[1] << 8;
            b.in += 4;
            if (b.end - b.in < k || o + k > cap) { b.bad = true; break; }
            memcpy(out + o, b.in, (size_t)k); b.in += k; o += k;
            continue;
        }
        if (kind == 3) { b.bad = true; break; }
        int nl = 288, nf = 30;
        if (kind == 1) { for (int i = 0; i < 288; i++) t->len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; memset(t->len + 288, 5, 30); }
        else {
            nl = (int)bits_of(&b, 5) + 257; nf = (int)bits_of(&b, 5) + 1;
            const int nc = (int)bits_of(&b, 4) + 4;
            if (nl > 286 || nf > 30) { b.bad = true; break; }
            memset(t->len, 0, sizeof t->len);
            for (int i = 0; i < nc; i++) t->len[ORDER[i]] = (uint8_t)bits_of(&b, 3);
            codes_of(&t->lit, t->len, 19);
            for (int i = 0; i < nl + nf && !b.bad; ) {
                const int s = code(&b, &t->lit);
                if (s < 16) { t->len[i++] = (uint8_t)s; continue; }
                const int v = s == 16 ? (i ? t->len[i - 1] : 0) : 0, k = s == 16 ? 3 + (int)bits_of(&b, 2) : s == 17 ? 3 + (int)bits_of(&b, 3) : 11 + (int)bits_of(&b, 7);
                if (s > 18 || i + k > nl + nf) { b.bad = true; break; }
                memset(t->len + i, v, (size_t)k); i += k;
            }
            if (b.bad) break;
        }
        codes_of(&t->lit, t->len, nl); codes_of(&t->far, t->len + nl, nf);
        while (!b.bad) {
            const int s = code(&b, &t->lit);
            if (b.bad || s == 256) break;
            if (s < 256) { if (o >= cap) b.bad = true; else out[o++] = (uint8_t)s; continue; }
            if (s > 285) { b.bad = true; break; }
            const int k = LEN[s - 257] + (int)bits_of(&b, LEN_X[s - 257]), f = code(&b, &t->far);
            if (b.bad || f > 29) { b.bad = true; break; }
            const int from = FAR[f] + (int)bits_of(&b, f < 4 ? 0 : f / 2 - 1);
            if (from > o || o + k > cap) { b.bad = true; break; }
            for (int i = 0; i < k; i++, o++) out[o] = out[o - from];
        }
    }
    heap_caps_free(t);
    return !b.bad && o == cap;
}
bool fig__letter_pixels(int i, uint8_t *out, uint16_t pal[16])
{
    const letter_t *l = fig__letter(i);
    if (!l || l->state != 3) return false;
    const uint8_t *b = P[i].d + 11, *e = P[i].d + P[i].size;
    if (l->colour) for (int k = 0; k < 16; k++, b += 2) pal[k] = (uint16_t)(b[0] | b[1] << 8);
    const int all = l->w * l->h, half = (all + 1) / 2;
    uint8_t *in = out + all - half;                                        // (behind what is written of it)
    if (!all || !unpack(b, (int)(e - b), in, half)) return false;
    for (int k = 0; k < half; k++) { const uint8_t v = in[k]; out[2 * k] = v >> 4; if (2 * k + 1 < all) out[2 * k + 1] = v & 15; }
    return true;
}

void fig__letters_step(void)
{
    static double next;
    tick++;
    const double now = fig_now();
    static bool had;
    if (had != board_companion_link()) { had = !had; if (had) fig__letters_ver++; }       // (what was written without them has them now)
    if (!P || (!wanted && now < next)) return;
    if (now < next && next - now < 0.2) return;                            // (a few frames' together)
    next = now + 0.1;
    wanted = false;
    uint8_t m[128] = "R1L\x01";
    int n = 4, out = 0, k = 0;
    uint16_t of[32];
    const bool link = board_companion_link();
    bool some = false;
    for (int i = 0; i < PLACES; i++) out += P[i].l.state == 2;
    for (int i = 0; i < PLACES; i++) {
        place_t *p = &P[i];
        if (p->l.state == 2 && now - p->at > ASK_S + out * 0.1) { p->l.state = 1; out--; if (p->d) { bytes -= p->size; heap_caps_free(p->d); p->d = NULL; } }
        if (p->l.state == 2) some = true;
        if (p->l.state != 1) continue;
        if (p->tries >= 3 || !link) { p->l.state = 4; p->at = link ? now : now - AGAIN_S; fig__letters_ver++; continue; }
        some = true;
        if (out >= 24 || k >= 32 || n + 1 + p->n > (int)sizeof m) continue;
        m[n++] = p->n; memcpy(m + n, p->s, p->n); n += p->n;
        of[k++] = (uint16_t)i; out++;
    }
    if (some) wanted = true;
    if (!k) { next = now + 0.25; return; }
    if (board_phone_rpc(m, n) != FIG_OK) { next = now + 0.5; return; }
    for (int j = 0; j < k; j++) { place_t *p = &P[of[j]]; p->l.state = 2; p->at = now; p->tries++; }
}

static int u16(const uint8_t *b) { return b[0] | b[1] << 8; }
/// "R1L" 2 key:u32 size:u16 at:u16 bytes…: a part of one. It starts kind:u8 (0 coverage, 1 colours, 2 none) w h ox oy adv, each 16 bits.
void fig__letters_msg(const uint8_t *m, int n)
{
    if (!P || n < 10 || m[0] != 2) return;
    const uint32_t key = (uint32_t)u16(m + 1) | (uint32_t)u16(m + 3) << 16;
    const int size = u16(m + 5), at = u16(m + 7);
    m += 9; n -= 9;
    place_t *p = NULL;
    for (int i = 0; i < PLACES && !p; i++) if (P[i].l.key == key && P[i].l.state == 2) p = &P[i];
    if (!p || size < 1 || size > ONE_BYTES || at % PART || at >= size || n != (size - at < PART ? size - at : PART)) return;
    p->at = fig_now();
    for (int i = 0; i < PLACES; i++) if (P[i].l.state == 2 && P[i].at < p->at) P[i].at = p->at;       // (they come one after another: the rest's wait starts again)
    if (p->d && p->size != size) { bytes -= p->size; heap_caps_free(p->d); p->d = NULL; }
    if (!p->d) {
        for (place_t *o; bytes + (uint32_t)size > ALL_BYTES && (o = oldest(p));) let_go(o);
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < LEAVE_KB * 1024 || !(p->d = heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM))) return;
        p->size = (uint16_t)size; p->got = 0; p->parts = 0; bytes += (uint32_t)size;
    }
    const uint64_t bit = 1ull << (at / PART);
    if (p->parts & bit) return;
    memcpy(p->d + at, m, (size_t)n); p->parts |= bit; p->got = (uint16_t)(p->got + n);
    if (p->got < size) return;
    letter_t *l = &p->l;
    const uint8_t *b = p->d;
    if (size >= 11) { l->colour = b[0] == 1; l->w = (uint16_t)u16(b + 1); l->h = (uint16_t)u16(b + 3); l->ox = (int16_t)u16(b + 5); l->oy = (int16_t)u16(b + 7); l->adv = (uint16_t)u16(b + 9); }
    const bool good = size >= 11 && b[0] < 2 && l->w <= 700 && l->h <= 90 && l->adv <= 900 && l->ox > -200 && l->ox < 200 && l->oy > -200 && l->oy < 200 &&
                      (!l->colour || (l->w == LETTERS_EM && l->h == LETTERS_EM && size >= 11 + 32));
    l->state = good ? 3 : 4;
    if (!good) { bytes -= p->size; heap_caps_free(p->d); p->d = NULL; p->size = 0; }
    fig__letters_ver++;
    gfx_sprites_recheck();
}
void fig__letters_drop(void)
{
    for (int i = 0; P && i < PLACES; i++) let_go(&P[i]);
    heap_caps_free(P); P = NULL;
    fig__letters_ver++;
}
