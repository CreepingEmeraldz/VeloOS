// Calculator as an installable app: + − × ÷ and %, × before +, the answer under what is typed as it is typed.
#include "../util.h"

FIG_APP("calculator", "Calculator", "F3AE07", "add");
FIG_ICON("calculator.icon");

#define MAX 32
static char ex[MAX + 1];                                        // what is typed: 0-9 . % + - * /
static int n, done, held = -1;                                  // done: it shows an answer (a digit starts again)

static const struct { const char *s; char c; float x, y; } KEY[] = {
    { "7", '7', 125, 172 }, { "8", '8', 197, 172 }, { "9", '9', 269, 172 }, { "\u00F7", '/', 341, 172 },
    { "4", '4', 125, 244 }, { "5", '5', 197, 244 }, { "6", '6', 269, 244 }, { "\u00D7", '*', 341, 244 },
    { "1", '1', 125, 316 }, { "2", '2', 197, 316 }, { "3", '3', 269, 316 }, { "\u2212", '-', 341, 316 },
    { ".", '.', 125, 388 }, { "0", '0', 197, 388 }, { "%", '%', 269, 388 }, { "+", '+', 341, 388 },
    { "C", 'C', 53, 208 }, { "", '<', 53, 280 }, { "=", '=', 413, 244 },
};
#define KEYS ((int)(sizeof KEY / sizeof *KEY))
#define R 33.0f
static int is_op(char c) { return c == '+' || c == '-' || c == '*' || c == '/'; }

/// a op b op c …, × and ÷ first. 0: nothing whole to work out.
static int work(double *out)
{
    double sum = 0, term = 0, v;
    char add = '+', mul = 0;
    int i = 0, end = n, ops = 0;
    while (end && is_op(ex[end - 1])) end--;                    // "12 +" is 12 so far
    if (!end) return 0;
    while (i < end) {
        int neg = ex[i] == '-';
        double scale = 0;
        i += neg;
        for (v = 0; i < end && ((ex[i] >= '0' && ex[i] <= '9') || ex[i] == '.'); i++) {
            if (ex[i] == '.') scale = 1;
            else { v = v * 10 + (ex[i] - '0'); scale *= 10; }
        }
        if (scale > 1) v /= scale;
        while (i < end && ex[i] == '%') { v /= 100; i++; ops++; }
        if (neg) v = -v;
        term = mul == '*' ? term * v : mul == '/' ? term / v : v;
        char op = i < end ? ex[i++] : 0;
        if (op) ops++;
        if (op == '*' || op == '/') { mul = op; continue; }
        sum = add == '+' ? sum + term : sum - term;
        add = op; mul = 0;
    }
    *out = sum;
    return ops ? 2 : 1;
}
/// A number in at most ten digits (1.25e15 past that).
static int put_num(char *b, int k, double v)
{
    if (v != v || v > 1e99 || v < -1e99) return put(b, k, "Can\u2019t divide");
    if (v < 0) { b[k++] = '-'; v = -v; }
    int e = 0;
    if (v >= 1e10) while (v >= 10) { v /= 10; e++; }
    else if (v > 0 && v < 1e-7) while (v < 1) { v *= 10; e--; }
    int places = e ? 6 : 9;
    for (double t = v; t >= 10 && places; t /= 10) places--;
    double p = 1;
    for (int i = 0; i < places; i++) p *= 10;
    int64_t all = (int64_t)(v * p + 0.5), whole = all / (int64_t)p, part = all % (int64_t)p;
    char t[24]; int d = 0;
    do { t[d++] = (char)('0' + whole % 10); whole /= 10; } while (whole);
    while (d) b[k++] = t[--d];
    if (part) {
        b[k++] = '.';
        for (int i = places - 1; i >= 0; i--) { t[i] = (char)('0' + part % 10); part /= 10; }
        d = places;
        while (t[d - 1] == '0') d--;
        memcpy(b + k, t, (size_t)d); k += d;
    }
    return e ? putn(b, put(b, k, "e"), e) : k;
}
static void type(char c)
{
    double v;
    if (c == 'C') n = done = 0;
    else if (c == '<') { if (done) n = 0; else if (n) n--; done = 0; }
    else if (c == '=') {
        char b[40];
        if (work(&v) < 2) return;
        int k = put_num(b, 0, v), plain = 1;
        for (int i = 0; i < k; i++) if (!((b[i] >= '0' && b[i] <= '9') || b[i] == '.' || (b[i] == '-' && !i))) plain = 0;
        memcpy(ex, b, (size_t)k); n = k; done = plain ? 1 : 2;  // (a word or 1.2e15: only to look at)
        fig_sfx(FIG_SFX_SUCCESS);
        return;
    } else {
        if (done == 2 || (done && !is_op(c) && c != '%')) n = 0;
        done = 0;
        if (n >= MAX) return;
        char last = n ? ex[n - 1] : 0;
        if (is_op(c)) {
            if (!n) { if (c != '-') return; }
            else if (is_op(last)) { if (n == 1) return; n--; }
        } else if (c == '%') { if (!n || is_op(last) || last == '.') return; }
        else {
            if (last == '%') return;
            if (c == '.') for (int i = n - 1; i >= 0 && !is_op(ex[i]); i--) if (ex[i] == '.') return;
        }
        ex[n++] = c;
    }
    fig_sfx(FIG_SFX_CLICK);
}
static int key_at(float x, float y)
{
    for (int i = 0; i < KEYS; i++) {
        float dx = x - KEY[i].x, dy = y - KEY[i].y;
        if (KEY[i].c == '=' ? fabsf(dx) < 38 && fabsf(dy) < 74 : dx * dx + dy * dy < 37 * 37) return i;
    }
    return -1;
}
FIG_EXPORT(press) void press(float x, float y, int down) { held = down ? key_at(x, y) : -1; }
FIG_EXPORT(tap) void tap(float x, float y) { int k = key_at(x, y); if (k >= 0) type(KEY[k].c); }

/// What is typed, with real signs; only its end when it's long.
static void line(const char *s, int k, float y, const int *types, int nt, float w, int color)
{
    char b[96]; int m = 0, from = 0, ty = 0;
    for (;; from++) {
        m = from ? put(b, 0, "\u2026") : 0;
        for (int i = from; i < k; i++)
            m = s[i] == '*' ? put(b, m, "\u00D7") : s[i] == '/' ? put(b, m, "\u00F7") : s[i] == '-' ? put(b, m, "\u2212") : (b[m] = s[i], m + 1);
        while (ty < nt - 1 && fig_text_width(types[ty], b, m) > w) ty++;
        if (from >= k || fig_text_width(types[ty], b, m) <= w) break;
    }
    fig_text(types[ty], b, m, 233, y, FIG_ALIGN_MIDDLE, color, 1);
}
FIG_EXPORT(draw) void draw(void)
{
    static const int BIG[] = { FIG_T_DISPLAY_MEDIUM, FIG_T_DISPLAY_SMALL, FIG_T_TITLE_LARGE }, SMALL[] = { FIG_T_TITLE_SMALL };
    double v; char b[40];
    if (done == 2) fig_text(FIG_T_TITLE_LARGE, ex, n, 233, 78, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);
    else if (n) line(ex, n, 78, BIG, 3, 286, done ? FIG_C_PRIMARY : FIG_C_ON_SURFACE);
    else fig_text(FIG_T_DISPLAY_MEDIUM, FIG_S("0"), 233, 78, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    if (!done && work(&v) == 2) line(b, put_num(b, 0, v), 119, SMALL, 1, 300, FIG_C_ON_SURFACE_VARIANT);
    for (int i = 0; i < KEYS; i++) {
        char c = KEY[i].c;
        int num = (c >= '0' && c <= '9') || c == '.', eq = c == '=', side = c == 'C' || c == '<';
        int bg = eq ? FIG_C_PRIMARY : num ? FIG_C_SURFACE_CONTAINER : side ? FIG_C_SURFACE_CONTAINER_HIGH : FIG_C_PRIMARY_CONTAINER;
        int ink = eq ? FIG_C_ON_PRIMARY : num || side ? FIG_C_ON_SURFACE : FIG_C_ON_PRIMARY_CONTAINER;
        if (eq) fig_fill_rrect(KEY[i].x - R, KEY[i].y - 69, 2 * R, 138, R, bg, 1); else fig_fill_circle(KEY[i].x, KEY[i].y, R, bg, 1);
        if (i == held) { if (eq) fig_fill_rrect(KEY[i].x - R, KEY[i].y - 69, 2 * R, 138, R, ink, 0.16f); else fig_fill_circle(KEY[i].x, KEY[i].y, R, ink, 0.16f); }
        if (c == '<') {                                         // an arrow back
            fig_line(KEY[i].x - 12, KEY[i].y, KEY[i].x + 12, KEY[i].y, 4, ink, 1);
            fig_line(KEY[i].x - 12, KEY[i].y, KEY[i].x - 3, KEY[i].y - 9, 4, ink, 1);
            fig_line(KEY[i].x - 12, KEY[i].y, KEY[i].x - 3, KEY[i].y + 9, 4, ink, 1);
        } else fig_text(FIG_T_TITLE_LARGE, KEY[i].s, LEN(KEY[i].s), KEY[i].x, KEY[i].y, FIG_ALIGN_MIDDLE, ink, 1);
    }
}
