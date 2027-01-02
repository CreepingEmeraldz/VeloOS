// Lightweight contextual Arabic shaping + RTL visual line reordering.
// Every lookup table is static const (.rodata): 0 bytes .bss / .data.
#include "arabic.h"

typedef struct {
    uint16_t iso, fin, ini, med;
} ar_form_t;

// Indexed by (cp - 0x0621) for U+0621..U+064A (42 entries).
// 0 means that positional form does not exist.
static const ar_form_t AR_FORMS[42] = {
    { 0xFE80, 0x0000, 0x0000, 0x0000 }, // 0621 ء
    { 0xFE81, 0xFE82, 0x0000, 0x0000 }, // 0622 آ
    { 0xFE83, 0xFE84, 0x0000, 0x0000 }, // 0623 أ
    { 0xFE85, 0xFE86, 0x0000, 0x0000 }, // 0624 ؤ
    { 0xFE87, 0xFE88, 0x0000, 0x0000 }, // 0625 إ
    { 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C }, // 0626 ئ
    { 0xFE8D, 0xFE8E, 0x0000, 0x0000 }, // 0627 ا
    { 0xFE8F, 0xFE90, 0xFE91, 0xFE92 }, // 0628 ب
    { 0xFE93, 0xFE94, 0x0000, 0x0000 }, // 0629 ة
    { 0xFE95, 0xFE96, 0xFE97, 0xFE98 }, // 062A ت
    { 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C }, // 062B ث
    { 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0 }, // 062C ج
    { 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4 }, // 062D ح
    { 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8 }, // 062E خ
    { 0xFEA9, 0xFEAA, 0x0000, 0x0000 }, // 062F د
    { 0xFEAB, 0xFEAC, 0x0000, 0x0000 }, // 0630 ذ
    { 0xFEAD, 0xFEAE, 0x0000, 0x0000 }, // 0631 ر
    { 0xFEAF, 0xFEB0, 0x0000, 0x0000 }, // 0632 ز
    { 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4 }, // 0633 س
    { 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8 }, // 0634 ش
    { 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC }, // 0635 ص
    { 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0 }, // 0636 ض
    { 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4 }, // 0637 ط
    { 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8 }, // 0638 ظ
    { 0xFEC9, 0xFECA, 0xFECB, 0xFECC }, // 0639 ع
    { 0xFECD, 0xFECE, 0xFECF, 0xFED0 }, // 063A غ
    { 0x0000, 0x0000, 0x0000, 0x0000 }, // 063B
    { 0x0000, 0x0000, 0x0000, 0x0000 }, // 063C
    { 0x0000, 0x0000, 0x0000, 0x0000 }, // 063D
    { 0x0000, 0x0000, 0x0000, 0x0000 }, // 063E
    { 0x0000, 0x0000, 0x0000, 0x0000 }, // 063F
    { 0x0640, 0x0640, 0x0640, 0x0640 }, // 0640 ـ (tatweel)
    { 0xFED1, 0xFED2, 0xFED3, 0xFED4 }, // 0641 ف
    { 0xFED5, 0xFED6, 0xFED7, 0xFED8 }, // 0642 ق
    { 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC }, // 0643 ك
    { 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0 }, // 0644 ل
    { 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4 }, // 0645 م
    { 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8 }, // 0646 ن
    { 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC }, // 0647 ه
    { 0xFEED, 0xFEEE, 0x0000, 0x0000 }, // 0648 و
    { 0xFEEF, 0xFEF0, 0x0000, 0x0000 }, // 0649 ى
    { 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4 }, // 064A ي
};

static inline bool is_haraka(uint32_t cp)
{
    return (cp >= 0x064Bu && cp <= 0x065Fu) || cp == 0x0670u;
}

static inline const ar_form_t *ar_lookup(uint32_t cp)
{
    if (cp < 0x0621u || cp > 0x064Au) return 0;
    const ar_form_t *f = &AR_FORMS[cp - 0x0621u];
    return f->iso ? f : 0;
}

static inline bool joins_next(uint32_t cp)
{
    const ar_form_t *f = ar_lookup(cp);
    return f && f->ini != 0;
}

static inline bool joins_prev(uint32_t cp)
{
    const ar_form_t *f = ar_lookup(cp);
    return f && f->fin != 0;
}

static inline uint32_t lam_alef(uint32_t next, bool prev_joins)
{
    switch (next) {
    case 0x0622u: return prev_joins ? 0xFEF6u : 0xFEF5u; // لآ
    case 0x0623u: return prev_joins ? 0xFEF8u : 0xFEF7u; // لأ
    case 0x0625u: return prev_joins ? 0xFEFAu : 0xFEF9u; // لإ
    case 0x0627u: return prev_joins ? 0xFEFCu : 0xFEFBu; // لا
    default: return 0;
    }
}

static inline bool is_digit(uint32_t cp) { return (cp >= '0' && cp <= '9') || (cp >= 0x0660u && cp <= 0x0669u) || (cp >= 0x06F0u && cp <= 0x06F9u); }
/// A letter that runs left to right: Latin, Greek, Cyrillic (not × or ÷).
static inline bool is_letter(uint32_t cp)
{
    if (cp >= 0x0900u) return (cp < 0x2000u) || (cp >= 0x2E80u && cp < 0xD800u) || (cp >= FIG_WORD_LEFT && cp < FIG_WORD_SIGN);
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0xC0u && cp <= 0x52Fu && cp != 0xD7u && cp != 0xF7u);
}
/// What stands inside a number, or right beside it.
static inline bool is_ltr_cont(uint32_t cp)
{
    return cp == ':' || cp == '.' || cp == ',' || cp == '-' || cp == '+' || cp == '/' || cp == '%';
}

static inline uint32_t mirror_bracket(uint32_t cp)
{
    switch (cp) {
    case '(': return ')';
    case ')': return '(';
    case '[': return ']';
    case ']': return '[';
    case '{': return '}';
    case '}': return '{';
    case '<': return '>';
    case '>': return '<';
    default: return cp;
    }
}

static const char *ar_utf8_next(const char *p, const char *end, uint32_t *cp)
{
    const uint8_t *s = (const uint8_t *)p, *e = (const uint8_t *)end;
    uint32_t c = *s++;
    int more = c < 0x80 ? 0 : c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (more < 0 || s + more > e) { *cp = 0xFFFD; return (const char *)s; }
    if (more) {
        c &= 0x3Fu >> more;
        for (int i = 0; i < more; i++) {
            if ((s[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return (const char *)s; }
            c = (c << 6) | (s[i] & 0x3Fu);
        }
        s += more;
    }
    *cp = c;
    return (const char *)s;
}

bool fig_arabic_has(const char *s, const char *end)
{
    if (!s) return false;
    const uint8_t *p = (const uint8_t *)s;
    const uint8_t *e = end ? (const uint8_t *)end : 0;
    while (e ? p < e : *p != 0) {
        uint8_t b = *p;
        if (b >= 0xD7 && b <= 0xDF) return true;   // U+05C0..U+07FF
        if (b == 0xD6 && (!e || p + 1 < e) && p[1] >= 0x90) return true;              // U+0590..
        if (b == 0xE0 && (!e || p + 1 < e) && p[1] >= 0xA0 && p[1] <= 0xA3) return true;      // U+0800..U+08FF
        if (b == 0xEF && (!e || p + 2 < e) && ((p[1] == 0xAC && p[2] >= 0x9D) || (p[1] >= 0xAD && p[1] <= 0xB7) || (p[1] == 0xB9 && p[2] >= 0xB0) || p[1] == 0xBA || (p[1] == 0xBB && p[2] <= 0xBC)))
            return true;                           // U+FB1D..U+FDFF, U+FE70..U+FEFC
        p++;
    }
    return false;
}

bool fig_arabic_rtl(const char *s, const char *end)
{
    int more = 0, first = 0;
    while (s && (end ? s < end : *s != 0)) {
        uint32_t cp = 0;
        s = ar_utf8_next(s, end ? end : s + 4, &cp);
        if (is_digit(cp) || cp == 0x060Cu || cp == 0x061Bu || cp == 0x061Fu) continue;
        const int way = fig_rtl_cp(cp) && !fig_rtl_sign(cp) ? 1 : is_letter(cp) ? -1 : 0;
        if (!first) first = way;
        more += way;
    }
    return more ? more > 0 : first > 0;
}

static void reverse_range(uint32_t *a, int i, int j)
{
    while (i < j) {
        uint32_t t = a[i];
        a[i] = a[j];
        a[j] = t;
        i++;
        j--;
    }
}

int fig_arabic_visual_line(const char *s, const char *end, uint32_t *out, int cap)
{
    if (!s || !out || cap <= 0) return 0;
    uint32_t raw[256];
    int n = 0;
    const char *p = s;
    const char *e = end;
    while ((e ? p < e : *p != 0) && n < 256) {
        uint32_t cp = 0;
        p = ar_utf8_next(p, e ? e : p + 4, &cp);
        if (!e && cp == 0) break;
        raw[n++] = cp;
    }
    return fig_arabic_visual_cps(raw, n, out, cap);
}

int fig_arabic_visual_cps(uint32_t *raw, int count, uint32_t *out, int cap)
{
    int nr = 0;
    for (int i = 0; i < count; i++) if (!is_haraka(raw[i])) raw[nr++] = raw[i];
    // (Persian's and Urdu's kaf, he and ye, as Arabic's, whose forms the font has: a ye has its dots only where it joins the next)
    for (int i = nr - 1; i >= 0; i--) {
        if (raw[i] == 0x06A9u) raw[i] = 0x0643u;
        else if (raw[i] == 0x06C1u) raw[i] = 0x0647u;
        else if (raw[i] == 0x06CCu) raw[i] = i + 1 < nr && joins_prev(raw[i + 1]) ? 0x064Au : 0x0649u;
    }

    // 1. Contextual Arabic joining + Lam-Alef ligatures (logical order).
    int n = 0;
    for (int i = 0; i < nr && n < cap; i++) {
        uint32_t cp = raw[i];
        bool prev_j = (i > 0) && joins_next(raw[i - 1]);
        if (cp == 0x0644u && i + 1 < nr) {
            uint32_t la = lam_alef(raw[i + 1], prev_j);
            if (la) {
                out[n++] = la;
                i++;
                continue;
            }
        }
        const ar_form_t *f = ar_lookup(cp);
        if (f) {
            bool next_j = (i + 1 < nr) && joins_prev(raw[i + 1]);
            if (prev_j && next_j && f->med) out[n++] = f->med;
            else if (prev_j && f->fin) out[n++] = f->fin;
            else if (next_j && f->ini) out[n++] = f->ini;
            else out[n++] = f->iso;
        } else {
            out[n++] = cp;
        }
    }

    // 2. Where each stands (the Unicode algorithm's order, for one line, without its embeddings): a line goes the way its
    //    most of its letters do (it is one of a paragraph's: its first word says little); words keep together with the spaces between them; a number runs left to right wherever it is.
    enum { NEUTRAL, LEFT, RIGHT, NUMBER };
    uint8_t d[256];
    int more = 0, first = 0;
    for (int i = n - 1; i >= 0; i--) {
        const uint32_t cp = out[i];
        d[i] = is_digit(cp) ? NUMBER : fig_rtl_cp(cp) && !fig_rtl_sign(cp) ? RIGHT : is_letter(cp) ? LEFT : NEUTRAL;
        if (d[i] == LEFT || d[i] == RIGHT) { first = d[i]; more += d[i] == RIGHT ? 1 : -1; }
    }
    const bool rtl = more ? more > 0 : first != LEFT;
    for (int i = 0, was = rtl ? RIGHT : LEFT; i < n; i++) {
        // ("12:30", "1,500", "+20", "50%": of the number)
        if (d[i] == NEUTRAL && is_ltr_cont(out[i])) {
            const bool after = i + 1 < n && d[i + 1] == NUMBER, before = i > 0 && is_digit(out[i - 1]);
            if (before && after) d[i] = d[i - 1];
            else if ((after && (out[i] == '+' || out[i] == '-')) || (before && out[i] == '%')) d[i] = NUMBER;
        }
        if (d[i] == NUMBER && was == LEFT) d[i] = LEFT;       // (one among Latin words is a word of theirs)
        if (d[i] == LEFT || d[i] == RIGHT) was = d[i];
    }
    for (int i = 0; i < n; i++) {
        if (d[i] != NEUTRAL) continue;
        int j = i;
        while (j < n && d[j] == NEUTRAL) j++;
        const int base = rtl ? RIGHT : LEFT, l = i ? (d[i - 1] == LEFT ? LEFT : RIGHT) : base, r = j < n ? (d[j] == LEFT ? LEFT : RIGHT) : base;
        for (; i < j; i++) d[i] = (uint8_t)(l == r ? l : base);
        i--;
    }
    for (int i = 0; i < n; i++) {
        if (d[i] == RIGHT) out[i] = mirror_bracket(out[i]);
        d[i] = d[i] == RIGHT ? 1 : d[i] == NUMBER ? 2 : rtl ? 2 : 0;
    }
    for (int lv = 2; lv >= 1; lv--) {
        for (int i = 0; i < n; i++) {
            if (d[i] < lv) continue;
            int j = i;
            while (j + 1 < n && d[j + 1] >= lv) j++;
            reverse_range(out, i, j);
            if (lv == 2) for (int k = i; k <= j; k++) d[k] = 2;
            i = j;
        }
    }
    return n;
}
