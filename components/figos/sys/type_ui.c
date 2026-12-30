// The watch's own keyboard: a few words for a search or a question, when there is no saying them aloud. English, Arabic and
// signs; the letter under the finger shows large above it, and the finger can slide to its neighbour before it lifts.
// Its memory is the screen's (fig__screen_mem).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "arabic.h"
#include "fig_os.h"
#include "figos.h"
#include "phone_ui.h"
#include "voice_ui.h"

#define C FIG_REF_C
#define TEXT_MAX_B 122                   // bytes: what one message to the phone takes
#define ROW0 134.0f                      // the middle of the first row of letters
#define ROW_H 60.0f
#define FIELD_Y 72.0f
#define KEY_H 52.0f
#define REPEAT_S 0.45                    // the delete key held

extern bool fig__screen_mem(void *pp, size_t n, const fig_screen_t *s);

enum { EN, AR, SIGNS, PAGES };
static const char *const KEYS[PAGES][3] = {
    { "qwertyuiop", "asdfghjkl", "zxcvbnm" },
    { "ضصثقفغعهخحج", "شسيبلاتنمكط", "أرىةوزظدذ" },
    { "1234567890", "-'&?!.,@#", "/():+\"%" },
};
static const float HALF[4] = { 194, 208, 212, 196 };        // half of each row's width, inside the glass
enum { K_NONE = -1, K_BACK = 100, K_SIGNS, K_SPACE, K_LANG };

static struct {
    char s[TEXT_MAX_B + 1];
    int n;
    uint8_t page, lang;                  // lang: the letters SIGNS goes back to
    bool on, dragging;                   // a finger is on a key
    float x, y, x0, y0;
    double at;                           // since when; the delete key's next
} *T;
static const char *title, *doneLabel;
static void (*gotTo)(const char *);
static uint8_t langWas;
static const fig_screen_t TYPE;

static int cp_len(const char *s) { const uint8_t c = (uint8_t)*s; return !c ? 0 : c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; }
static int count(const char *s) { int n = 0; for (; *s; s += cp_len(s)) n++; return n; }
static const char *nth(const char *s, int i) { while (i-- && *s) s += cp_len(s); return s; }

/// Key i of row r: its middle and width. false: no such key. The last row of letters ends with the delete key.
static bool key(int r, int i, float *cx, float *w, int *id)
{
    if (r == 3) {
        static const int IDS[3] = { K_SIGNS, K_SPACE, K_LANG };
        if (i > 2) return false;
        *id = IDS[i];
        *w = i == 1 ? 196 : 90;
        *cx = i == 1 ? C : i ? C + 147 : C - 147;
        return true;
    }
    const int n = count(KEYS[T->page][r]), all = r == 2 ? n + 1 : n;
    if (i >= all) return false;
    const bool wide = r == 2 && n < 9;                       // the delete key is wider where there is room
    const float unit = fminf(2 * HALF[r] / ((float)all + (wide ? 0.6f : 0)), 44);
    const float left = C - unit * ((float)all + (wide ? 0.6f : 0)) / 2;
    *id = i == n ? K_BACK : r * 16 + i;
    *w = i == n && wide ? unit * 1.6f : unit;
    *cx = left + unit * (float)i + *w / 2;
    return true;
}
static int key_at(float x, float y, float *cx, float *cy)
{
    const int r = (int)floorf((y - ROW0) / ROW_H + 0.5f);
    if (r < 0 || r > 3) return K_NONE;
    int best = K_NONE; float d0 = 40;
    for (int i = 0, id; ; i++) {
        float kx, w;
        if (!key(r, i, &kx, &w, &id)) break;
        const float d = fmaxf(0, fabsf(x - kx) - w / 2);
        if (d < d0) { d0 = d; best = id; *cx = kx; *cy = ROW0 + (float)r * ROW_H; }
    }
    return best;
}
static void letter(int id, char o[5])
{
    const char *p = nth(KEYS[T->page][id / 16], id % 16);
    const int n = cp_len(p);
    memcpy(o, p, (size_t)n); o[n] = 0;
}

static void back_one(void)
{
    if (!T->n) return;
    do T->n--; while (T->n && ((uint8_t)T->s[T->n] & 0xC0) == 0x80);
    T->s[T->n] = 0;
}
static void put(const char *c)
{
    const int k = (int)strlen(c);
    if (T->n + k > TEXT_MAX_B) { fig_sfx(FIG_SFX_FAILURE); return; }
    memcpy(T->s + T->n, c, (size_t)k + 1);
    T->n += k;
}
static void commit(void)
{
    float cx, cy;
    const int id = key_at(T->x, T->y, &cx, &cy);
    if (id == K_NONE) return;
    fig_sfx(FIG_SFX_CLICK);
    char c[5];
    if (id == K_BACK) back_one();
    else if (id == K_SPACE) { if (T->n && T->s[T->n - 1] != ' ') put(" "); }
    else if (id == K_SIGNS) T->page = T->page == SIGNS ? T->lang : SIGNS;
    else if (id == K_LANG) { T->lang = langWas = T->lang == EN ? AR : EN; T->page = T->lang; }
    else { letter(id, c); put(c); }
}

static void enter(void)
{
    if (!fig__screen_mem(&T, sizeof *T, &TYPE)) return;
    memset(T, 0, sizeof *T);
    T->page = T->lang = langWas;
}
static void step(float dt)
{
    (void)dt;
    if (!T || !T->on || T->dragging) return;
    float cx, cy;
    const double t = fig_now();
    if (key_at(T->x, T->y, &cx, &cy) == K_BACK && t - T->at > REPEAT_S) { back_one(); T->at = t - REPEAT_S + 0.09; }
}

static void draw(const fig_xf_t *f, float a)
{
    if (!T) return;
    const fig_theme_t *th = fig_theme();
    // the words so far: their end, when they are longer than the field
    if (!T->n) fig_text_mid(&FIG_TYPE_BODY_LARGE, title, f, C, FIELD_Y, th->onSurfaceVariant, a);
    else {
        const char *s = T->s;
        const float room = 300;
        while (*s && fig_text_width(&FIG_TYPE_TITLE_MEDIUM, s) > room) s += cp_len(s);
        const float w = fig_text_width(&FIG_TYPE_TITLE_MEDIUM, s);
        const bool ar = fig_arabic_has(s, s + strlen(s));
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, s, f, C, FIELD_Y, th->onSurface, a);
        fig_rrect(f, ar ? C - w / 2 - 8 : C + w / 2 + 4, FIELD_Y - 18, FIG_STROKE_MARK, 36, FIG_RADIUS_FULL(FIG_STROKE_MARK), th->primary, a);
    }
    float px = 0, py = 0;
    const int at = T->on ? key_at(T->x, T->y, &px, &py) : K_NONE;
    for (int r = 0; r < 4; r++)
        for (int i = 0, id; ; i++) {
            float cx, w;
            if (!key(r, i, &cx, &w, &id)) break;
            const float y = ROW0 + (float)r * ROW_H;
            if (id >= K_BACK) {
                const float kw = w - 6;
                fig_rrect(f, cx - kw / 2, y - KEY_H / 2, kw, KEY_H, FIG_RADIUS_S, th->surfaceContainerHigh, a);
                if (at == id) fig_rrect(f, cx - kw / 2, y - KEY_H / 2, kw, KEY_H, FIG_RADIUS_S, th->onSurface, a * FIG_STATE_PRESSED);
                if (id == K_BACK) fig_icon(f, FIG_ICON_BACKSPACE, cx, y, FIG_ICON_SIZE_S, th->onSurface, a);
                else fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, id == K_SPACE ? "space" : id == K_SIGNS ? (T->page == SIGNS ? "abc" : "123") : T->lang == EN ? "ع" : "en",
                                  f, cx, y, id == K_SPACE ? th->onSurfaceVariant : th->onSurface, a);
                continue;
            }
            char c[5];
            letter(id, c);
            fig_text_mid(T->page == AR ? &FIG_TYPE_BODY_LARGE : &FIG_TYPE_TITLE_LARGE, c, f, cx, y, at == id ? th->primary : th->onSurface, a);
        }
    if (at != K_NONE && at < K_BACK) {   // the letter under the finger, above it
        char c[5];
        letter(at, c);
        const float y = py - 74, room = sqrtf(fmaxf(0, 190 * 190 - (y - C) * (y - C)));      // (its disc inside the glass)
        const float x = fmaxf(C - room, fminf(C + room, px));
        fig_circle(f, x, y, 40, th->primaryContainer, a);
        fig_text_mid(&FIG_TYPE_DISPLAY_SMALL, c, f, x, y, th->onPrimaryContainer, a);
    }
}
static void press(float x, float y, bool d)
{
    if (!T) return;
    T->on = d;
    T->dragging = false;
    if (d) { T->x = T->x0 = x; T->y = T->y0 = y; T->at = fig_now(); }
}
static void tap(float x, float y)
{
    if (!T) return;
    T->x = x; T->y = y;
    if (fig_now() - T->at > REPEAT_S) { float cx, cy; if (key_at(x, y, &cx, &cy) == K_BACK) return; }      // (it was held: enough went)
    commit();
}
static bool drag(int p, int axis, float dx, float dy, float v)
{
    (void)axis; (void)v;
    if (!T || T->y0 < ROW0 - ROW_H || T->y0 > ROW0 + 3.5f * ROW_H) return false;
    T->x = T->x0 + dx; T->y = T->y0 + dy;
    T->on = p != FIG_DRAG_END;
    T->dragging = true;
    if (p == FIG_DRAG_END && hypotf(dx, dy) < 160) commit();
    return true;
}
static const char *edge(int *icon, bool *tonal) { (void)icon; if (!T) return NULL; *tonal = !T->n; return doneLabel; }
static void edge_tap(void)
{
    if (!T) return;
    char s[TEXT_MAX_B + 1];
    memcpy(s, T->s, sizeof s);
    int n = T->n;
    while (n && s[n - 1] == ' ') s[--n] = 0;
    if (!n) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_nav_back();
    fig__words_later(s, gotTo);
}
static const fig_screen_t TYPE = { .name = "type", .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap, .drag = drag,
                                   .swipe = FIG_SWIPE_CONTENT, .edge_action = edge, .edge_tap = edge_tap };

void fig__type_words(const char *t, const char *done, void (*got)(const char *words))
{
    title = t; doneLabel = done; gotTo = got;
    fig_nav_push(&TYPE, FIG_ENTER_PUSH);
}
