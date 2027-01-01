// WhatsApp on the watch: the chats whose messages reached the phone, and an answer by voice, on the keyboard or ready-made.
// WhatsApp has no way in for other apps, so all of this is what its notifications hold (IDK Companion keeps the last
// messages of each on the phone: core/companion.h, R1K), and an answer goes through the notification's own Reply. A chat
// with no message since the companion was installed isn't here, and nothing is sent that the user didn't just say or pick.
// The last list and each chat's messages are kept on the watch too (the store), so they can be read with the phone away.
// The lists' memory is taken when the app opens and given back when its last screen is gone.
#include "whatsapp.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/arabic.h"
#include "../../components/figos/core/companion.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/sys/voice_ui.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "figos.h"

#define C FIG_REF_C
#define APP 1                            // cp_chats_ask: WhatsApp's
#define ASK_S 20.0                       // the chats are asked for again this often while they show
#define BUB_W 332.0f                     // a bubble, at most; its words
#define TXT_W 284.0f
#define PIC 152.0f                       // a picture's place in its bubble

typedef struct {
    fig_list_t L, M, A;                  // the chats; a chat's messages; the answers
    uint32_t v, mv, came;
    double at;
    uint32_t id;                         // the chat on screen
    char name[48];
    bool group;
} ui_t;
static ui_t *U;
static const fig_screen_t MAIN, CHAT, ANSWER;
extern void fig__nav_back_to(const fig_screen_t *s);

static const char *const READY[] = { "OK", "On my way", "I'll call you back", "Thank you", "Can't talk now", "\xD8\xAA\xD9\x85\xD8\xA7\xD9\x85",
                                     "\xD8\xA3\xD9\x86\xD8\xA7 \xD9\x81\xD9\x8A \xD8\xA7\xD9\x84\xD8\xB7\xD8\xB1\xD9\x8A\xD9\x82" };   // … , "Fine", "On my way" in Arabic
#define NREADY ((int)(sizeof READY / sizeof READY[0]))
enum { A_HEAD, A_SAY, A_TYPE, A_READY };

/// When a message came: "10:42", "Mon", "3 Dec".
static const char *when(uint32_t t, char *b, size_t n)
{
    const time_t now = time(NULL), at = (time_t)t;
    struct tm a, d;
    localtime_r(&at, &a); localtime_r(&now, &d);
    if (a.tm_yday == d.tm_yday && a.tm_year == d.tm_year) {
        if (fig__clock_24h()) snprintf(b, n, "%d:%02d", a.tm_hour, a.tm_min);
        else snprintf(b, n, "%d:%02d", a.tm_hour % 12 ? a.tm_hour % 12 : 12, a.tm_min);
    } else strftime(b, n, now - at < 6 * 86400 ? "%a" : "%d %b", &a);
    return b;
}
static bool arabic(const char *s) { return fig_arabic_rtl(s, NULL); }

// ----- what is kept on the watch: as it came from the phone (core/companion.h cp_chats_blob) -----

#define KEEP_MAX 3900                    // a value of the store's, at most
static void put_if_new(const char *key, const void *b, int n)
{
    char *was = heap_caps_malloc(KEEP_MAX, MALLOC_CAP_SPIRAM);
    int had = 0;
    const bool same = was && fig_store_get(&WHATSAPP_APP, key, was, KEEP_MAX, &had) == FIG_OK && had == n && !memcmp(was, b, (size_t)n);
    heap_caps_free(was);
    if (!same) fig_store_put(&WHATSAPP_APP, key, b, n);              // (flash is written only for news)
}
typedef struct { char key[CP_CHATS_MAX][12]; int n; } old_t;
static void each_kept(const char *key, int size, void *ctx)
{
    (void)size;
    old_t *o = ctx;
    for (int i = 0; ; i++) {
        cp_chat_t c;
        char k[12];
        if (!cp_chat(i, &c)) break;
        snprintf(k, sizeof k, "m%08lx", (unsigned long)c.id);
        if (!strcmp(k, key)) return;
    }
    if (o->n < CP_CHATS_MAX) snprintf(o->key[o->n++], sizeof o->key[0], "%s", key);
}
static void chats_keep(void)
{
    int n;
    const void *b = cp_chats_blob(&n);
    if (!b || n > KEEP_MAX) return;
    put_if_new("chats", b, n);
    old_t *o = heap_caps_calloc(1, sizeof *o, MALLOC_CAP_SPIRAM);    // (the messages of chats that are no longer in the list)
    if (!o) return;
    fig_store_keys(&WHATSAPP_APP, "m", each_kept, o);
    for (int i = 0; i < o->n; i++) fig_store_delete(&WHATSAPP_APP, o->key[i]);
    heap_caps_free(o);
}
static void lines_keep(void)
{
    int n;
    const char *b = cp_lines_blob(&n);
    if (!b || n < 5) return;
    char *c = heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM), k[12];
    if (!c) return;
    int at = 4;                          // (the oldest go until it fits: each is a time, its flags, two strings)
    while (n - at + 4 > KEEP_MAX) for (int z = 0, p = at + 5; at < n; p++) if (p >= n || (!b[p] && ++z == 2)) { at = p + 1; break; }
    memcpy(c, b, 4);
    if (at < n) {
        memcpy(c + 4, b + at, (size_t)(n - at));
        snprintf(k, sizeof k, "m%08lx", (unsigned long)U->id);
        put_if_new(k, c, 4 + n - at);
    }
    heap_caps_free(c);
}
static void kept(const char *key, void (*put)(const void *, int))
{
    char *b = heap_caps_malloc(KEEP_MAX, MALLOC_CAP_SPIRAM);
    int n = 0;
    if (b && fig_store_get(&WHATSAPP_APP, key, b, KEEP_MAX, &n) == FIG_OK && n > 1) put(b, n);
    heap_caps_free(b);
}
static bool now(cp_state_t s) { return s == CP_DONE; }              // (what shows is the phone's word; else the kept one: its pictures' numbers may be another's by now)
static void head(const char *title, bool away, const fig_xf_t *f, float a, float w)
{
    fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, title, f, w / 2, away ? 40 : 52, w, fig_theme()->onSurface, a);
    if (away) fig__phone_line(&FIG_TYPE_LABEL_SMALL, "Saved \xC2\xB7 phone away", f, w / 2, 74, w, fig_theme()->onSurfaceVariant, a);
}

// ----- the chats -----

static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { head("WhatsApp", cp_chats(NULL, NULL, NULL) == CP_FAILED, f, a, w); return; }
    cp_chat_t c;
    if (!cp_chat(i - 1, &c)) return;
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    const float cx = 20 + 34;
    int pw = 0, ph = 0;
    uint32_t pv = 0;
    const uint16_t *px = c.face && now(cp_chats(NULL, NULL, NULL)) ? cp_pic(CP_PIC_FACE, c.face, &pw, &ph, &pv) : NULL;
    if (px) fig__phone_image(f, a, px, pw, ph, pv, cx - 34, h / 2 - 34, 68, 68, 34);
    else fig_circle(f, cx, h / 2, 34, c.unread ? th->primary : th->primaryContainer, a);
    const fig_color_t in = c.unread ? th->onPrimary : th->onPrimaryContainer;
    if (px) {}
    else if (c.group) fig_icon(f, FIG_ICON_GROUPS, cx, h / 2, FIG_ICON_SIZE_M, in, a);
    else {                               // its first letter
        char b[8] = "";
        int n = 1;
        while (n < 4 && ((uint8_t)c.name[n] & 0xC0) == 0x80) n++;
        memcpy(b, c.name, (size_t)n);
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, b, f, cx, h / 2, in, a);
    }
    char t[16];
    when(c.wall, t, sizeof t);
    const float tw = fig_text_width(&FIG_TYPE_LABEL_SMALL, t), x = 104, room = w - x - 28;
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, c.name, room - tw - 10, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, x, h / 2 - 18 - l->box_h / 2, th->onSurface, a);
    fig_text(&FIG_TYPE_LABEL_SMALL, t, f, x + room - tw, h / 2 - 34, c.unread ? th->primary : th->onSurfaceVariant, a);
    const bool ar = arabic(c.last);
    l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, c.last, room - (c.unread ? 40 : 0), 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, ar ? x + room - (c.unread ? 40 : 0) - l->box_w : x, h / 2 + 20 - l->box_h / 2, c.unread ? th->onSurface : th->onSurfaceVariant, a);
    if (c.unread) {
        snprintf(t, sizeof t, c.unread > 9 ? "9+" : "%u", c.unread);
        const float bw = c.unread > 9 ? 38 : 28;
        fig_rrect(f, x + room - bw, h / 2 + 6, bw, 28, FIG_RADIUS_FULL(28), th->primary, a);
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, t, f, x + room - bw / 2, h / 2 + 20, th->onPrimary, a);
    }
}
static void ask(void) { if (U) U->at = fig_now(); cp_chats_ask(APP); }
static void build(void)
{
    int n = 0;
    fig_list_t *L = &U->L;
    const int was = L->n;
    const cp_state_t s = cp_chats(NULL, &n, &U->v);
    if (now(s) && n) chats_keep();
    if (s == CP_WORKING && was) return;                  // (asked again: what showed stays until it's here)
    L->n = n ? n + 1 : 0;
    L->draw = row;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    for (int i = 1; i <= n; i++) { L->h[i] = FIG_PHONE_ROW_H; L->w[i] = FIG_ROW_W; L->r0[i] = FIG_RADIUS_L; }
    if (L->n && L->n != was) fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void enter(void)
{
    if (!U && !(U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM))) return;
    U->came = cp_notes_came();
    int n;
    if (!cp_chats_blob(&n)) kept("chats", cp_chats_put);
    ask();
    build();
}
static void step(float dt)
{
    if (!U) return;
    uint32_t v;
    cp_chats(NULL, NULL, &v);
    if (v != U->v) build();
    if (fig_nav_top() == &MAIN && (cp_notes_came() != U->came || fig_now() - U->at > ASK_S)) { U->came = cp_notes_came(); ask(); }
    if (U->L.n) fig_list_step(&U->L, dt);
}
static bool waiting(void) { return U && !U->L.n && cp_chats(NULL, NULL, NULL) == CP_WORKING; }
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    cp_err_t e;
    const cp_state_t s = cp_chats(&e, NULL, NULL);
    if (U->L.n) fig_list_draw(&U->L, f, a);
    else if (s == CP_WORKING) fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Getting your chats", f, C, 290, fig_theme()->onSurface, a);
    else if (s == CP_FAILED && e == CP_ERR_PERMISSION) fig__phone_page(f, a, FIG_ICON_NOTIFICATIONS, "No notifications", "Allow it for VeloOS on your phone");
    else if (s == CP_FAILED) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(e), cp_err_text(e));
    else fig__phone_page(f, a, FIG_ICON_GROUPS, "No chats yet", "A chat shows here when its next message reaches your phone");
}
static void moving(const fig_xf_t *f, float a) { if (waiting()) fig_loading(f, a, C, 200, FIG_LOADING_M, false); }
static bool box(int b[4]) { return waiting() && fig_loading_box(C, 200, FIG_LOADING_M, b); }
static void press(float x, float y, bool d) { if (U && U->L.n) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && U->L.n && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    const int i = U && U->L.n ? fig_list_hit(&U->L, x, y) : 0;
    cp_chat_t c;
    if (i <= 0 || !cp_chat(i - 1, &c)) return;
    fig_sfx(FIG_SFX_CLICK);
    U->id = c.id; U->group = c.group;
    snprintf(U->name, sizeof U->name, "%s", c.name);
    U->M.n = 0;
    cp_lines_ask(U->id);
    char k[12];
    snprintf(k, sizeof k, "m%08lx", (unsigned long)U->id);
    kept(k, cp_lines_put);                               // (at once; what the phone answers takes its place)
    fig_nav_push(&CHAT, FIG_ENTER_PUSH);
}
static const char *edge(int *icon, bool *tonal) { (void)icon; *tonal = false; return U && !U->L.n && cp_chats(NULL, NULL, NULL) == CP_FAILED ? "Try again" : NULL; }
static const fig_screen_t MAIN = { .name = "whatsapp", .app = &WHATSAPP_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving, .moving_box = box,
                                   .press = press, .tap = tap, .drag = drag, .edge_action = edge, .edge_tap = ask };

// ----- a chat: its messages, the newest at the bottom, mine at the right -----

static const fig_text_layer_t *said(const cp_line_t *l) { return l->pic && !l->text[0] ? NULL : fig_text_layer(&FIG_TYPE_BODY_MEDIUM, l->text[0] ? l->text : "Photo or file", l->pic ? TXT_W - 32 : TXT_W, 12, arabic(l->text) ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT); }
static bool named(const cp_line_t *l) { return U->group && !l->mine && l->who[0]; }
static void m_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L; (void)r; (void)pressed;
    const fig_theme_t *th = fig_theme();
    if (i == 0) { head(U->name, cp_lines(NULL, NULL, NULL) == CP_FAILED, f, a, w); return; }
    cp_line_t l;
    if (!cp_line(i - 1, &l)) return;
    char t[16];
    when(l.wall, t, sizeof t);
    const float tw = fig_text_width(&FIG_TYPE_LABEL_SMALL, t), nm = named(&l) ? 32 : 0;
    const fig_text_layer_t *s = said(&l);
    const float sw = s ? s->box_w : 40, sh = s ? s->box_h : l.pic ? 0 : 30, pic = l.pic ? PIC + FIG_SPACE_S : 0;
    float nw = nm > 0 ? fig_text_width(&FIG_TYPE_LABEL_SMALL, l.who) : 0;
    if (nw > TXT_W) nw = TXT_W;
    const float bw = fminf(BUB_W, fmaxf(fmaxf(fmaxf(sw, nw), tw), l.pic ? PIC : 0) + 48), x = l.mine ? w - bw : 0;
    if (!l.sticker) fig_rrect(f, x, 0, bw, h, 30, l.mine ? th->primaryContainer : th->surfaceContainer, a);
    if (l.pic) {
        int pw = 0, ph = 0;
        uint32_t v = 0;
        const uint16_t *px = now(cp_lines(NULL, NULL, NULL)) ? cp_pic(CP_PIC_NOTE, l.pic, &pw, &ph, &v) : NULL;
        const float k = px ? PIC / (float)(pw > ph ? pw : ph) : 1, iw = px ? (float)pw * k : PIC, ih = px ? (float)ph * k : PIC;
        const float ix = x + 24 + (bw - 48 - iw) / 2, iy = 12 + nm + (PIC - ih) / 2;
        if (px) fig__phone_image(f, a, px, pw, ph, v, ix, iy, iw, ih, l.sticker ? 1 : FIG_RADIUS_S);
        else fig_rrect(f, ix, iy, iw, ih, FIG_RADIUS_S, th->surfaceContainerHigh, a * 0.6f);      // (its place)
    }
    if ((s = said(&l))) fig_layer(s, f, arabic(l.text) ? x + bw - 24 - sw : x + 24, 12 + nm + pic, l.mine ? th->onPrimaryContainer : th->onSurface, a);
    fig_text(&FIG_TYPE_LABEL_SMALL, t, f, x + bw - 24 - tw, 12 + nm + pic + sh, th->onSurfaceVariant, a);
    if (nm > 0 && (s = fig_text_layer(&FIG_TYPE_LABEL_SMALL, l.who, TXT_W, 1, FIG_TEXT_LEFT))) fig_layer(s, f, x + 24, 10, th->primary, a);
}
static void m_build(void)
{
    int n = 0;
    fig_list_t *L = &U->M;
    const int was = L->n;
    const cp_state_t s = cp_lines(NULL, &n, &U->mv);
    if (now(s) && n) lines_keep();
    if (s == CP_WORKING && was) return;
    L->n = n ? n + 1 : 0;
    L->draw = m_row;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = 300; L->r0[0] = 0;
    for (int i = 1; i <= n; i++) {
        cp_line_t l;
        cp_line(i - 1, &l);
        const fig_text_layer_t *x = said(&l);
        L->h[i] = (int16_t)(12 + (named(&l) ? 32 : 0) + (l.pic ? PIC + FIG_SPACE_S : 0) + (x ? x->box_h : l.pic ? 0 : 30) + 30 + 10);
        L->w[i] = l.pic ? 300 : 390; L->r0[i] = 30;       // (a tall one: in from the glass's edge)
    }
    if (!n) return;
    fig_list_footer(L, FIG_ICON_NONE, "Reply", false);
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, true);     // (at its end: what came last)
}
static void m_step(float dt)
{
    if (!U) return;
    uint32_t v;
    cp_lines(NULL, NULL, &v);
    if (v != U->mv) m_build();
    if (fig_nav_top() == &CHAT && cp_notes_came() != U->came) { U->came = cp_notes_came(); cp_lines_ask(U->id); }
    if (U->M.n) fig_list_step(&U->M, dt);
    cp_pic_trim(CP_PIC_NOTE, 4);                         // (each is some 80 KB)
}
static bool m_waiting(void) { return U && !U->M.n && cp_lines(NULL, NULL, NULL) == CP_WORKING; }
static void m_draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    cp_err_t e;
    const cp_state_t s = cp_lines(&e, NULL, NULL);
    if (U->M.n) fig_list_draw(&U->M, f, a);
    else if (s == CP_WORKING) fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, U->name, f, C, 290, 330, fig_theme()->onSurface, a);
    else if (s == CP_FAILED) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(e), cp_err_text(e));
    else fig__phone_page(f, a, FIG_ICON_GROUPS, U->name, "Its messages are no longer on the phone");
}
static void m_moving(const fig_xf_t *f, float a) { if (m_waiting()) fig_loading(f, a, C, 200, FIG_LOADING_M, false); }
static bool m_box(int b[4]) { return m_waiting() && fig_loading_box(C, 200, FIG_LOADING_M, b); }
static void m_press(float x, float y, bool d) { if (U && U->M.n) fig_list_press(&U->M, x, y, d); }
static bool m_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && U->M.n && fig_list_drag(&U->M, p, axis, dy); }
static void m_tap(float x, float y)
{
    if (!U || !U->M.n || fig_list_hit(&U->M, x, y) != FIG_LIST_FOOTER) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_push(&ANSWER, FIG_ENTER_PUSH);
}
static const char *m_edge(int *icon, bool *tonal) { (void)icon; *tonal = false; return U && !U->M.n && cp_lines(NULL, NULL, NULL) == CP_FAILED ? "Try again" : NULL; }
static void m_edge_tap(void) { if (U) cp_lines_ask(U->id); }
static const fig_screen_t CHAT = { .name = "whatsapp-chat", .app = &WHATSAPP_APP, .step = m_step, .draw = m_draw, .draw_moving = m_moving, .moving_box = m_box,
                                   .press = m_press, .tap = m_tap, .drag = m_drag, .edge_action = m_edge, .edge_tap = m_edge_tap };

// ----- the answer -----

static void answered(void)               // it has gone (voice_ui.c): back in the chat, which has it now
{
    if (fig_nav_has(&CHAT)) fig__nav_back_to(&CHAT); else fig_nav_back();
    if (U) cp_lines_ask(U->id);
}
static void send(const char *s) { if (U && s[0]) fig__reply_text(U->id, s, answered); }
static void a_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == A_HEAD) { fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, U->name, f, w / 2, h / 2 + 8, w, fig_theme()->onSurface, a); return; }
    if (i == A_SAY) {
        const fig_button_t b = { .icon = FIG_ICON_MIC, .label = "Say it", .kind = FIG_BTN_FILLED };
        fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
    } else if (i == A_TYPE) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_KEYBOARD, "Type it", NULL);
    else {
        const fig_theme_t *th = fig_theme();
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
        if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, READY[i - A_READY], f, w / 2, h / 2, th->onSurface, a);
    }
}
static void a_enter(void)
{
    if (!U) return;
    fig_list_t *L = &U->A;
    L->n = A_READY + NREADY; L->draw = a_row;
    for (int i = 0; i < L->n; i++) { L->h[i] = i ? 96 : FIG_LIST_HEADER_H; L->w[i] = i ? FIG_ROW_W : 300; L->r0[i] = i ? 48 : 0; }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void a_step(float dt) { if (U) fig_list_step(&U->A, dt); }
static void a_draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->A, f, a); }
static void a_press(float x, float y, bool d) { if (U) fig_list_press(&U->A, x, y, d); }
static bool a_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->A, p, axis, dy); }
static void a_tap(float x, float y)
{
    const int i = U ? fig_list_hit(&U->A, x, y) : -1;
    if (i <= A_HEAD) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i == A_SAY) fig__reply_voice(U->id, answered);
    else if (i == A_TYPE) fig__type_words("A message", "Send", send);
    else send(READY[i - A_READY]);
}
static const fig_screen_t ANSWER = { .name = "whatsapp-reply", .app = &WHATSAPP_APP, .enter = a_enter, .step = a_step, .draw = a_draw, .press = a_press, .tap = a_tap, .drag = a_drag };

// ----- the app -----

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_frame(float dt)
{
    (void)dt;
    if (!U || fig_nav_moving()) return;
    if (cp_chat_open() && !fig_nav_on_stack(&CHAT)) { cp_lines_drop(); cp_pic_drop(CP_PIC_NOTE); }     // (its messages come as cards again)
    if (fig_nav_on_stack(&MAIN)) return;
    heap_caps_free(U);
    U = NULL;
    cp_chats_drop();
    cp_pic_drop(CP_PIC_FACE);
}
extern const fig_app_icon_t WHATSAPP_ICON;
const fig_app_t WHATSAPP_APP = { .id = "whatsapp", .name = "WhatsApp", .icon = FIG_ICON_GROUPS, .icon_image = &WHATSAPP_ICON, .seed = 0x8AD7A7, .optional = true,
                                 .on_open = on_open, .on_frame = on_frame };
