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

static inline bool is_ltr_char(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') ||
           (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x0660u && cp <= 0x0669u);
}

static inline bool is_ltr_cont(uint32_t cp)
{
    return is_ltr_char(cp) || cp == ':' || cp == '.' || cp == '-' || cp == '+' || cp == '/' || cp == '%';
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
        if (b >= 0xD8 && b <= 0xDB) return true;   // U+0600..U+06FF
        if (b == 0xEF && (!e || p + 2 < e) && (p[1] == 0xB9 || p[1] == 0xBA || p[1] == 0xBB))
            return true;                           // U+FE70..U+FEFF
        p++;
    }
    return false;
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
    int nr = 0;
    const char *p = s;
    const char *e = end;
    while ((e ? p < e : *p != 0) && nr < 256) {
        uint32_t cp = 0;
        p = ar_utf8_next(p, e ? e : p + 4, &cp);
        if (!e && cp == 0) break;
        if (is_haraka(cp)) continue;
        raw[nr++] = cp;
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
            out[n++] = mirror_bracket(cp);
        }
    }

    // 2. RTL visual reordering: reverse entire line, then re-reverse contiguous LTR runs
    //    so numbers and Latin words stay naturally left-to-right.
    if (n > 1) {
        reverse_range(out, 0, n - 1);
        int i = 0;
        while (i < n) {
            if (is_ltr_char(out[i])) {
                int j = i;
                while (j + 1 < n && is_ltr_cont(out[j + 1])) j++;
                while (j > i && !is_ltr_char(out[j])) j--;
                if (j > i) reverse_range(out, i, j);
                i = j + 1;
            } else {
                i++;
            }
        }
    }
    return n;
}
