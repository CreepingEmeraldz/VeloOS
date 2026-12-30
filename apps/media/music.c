// Music: what to play, chosen here and played on the phone. The song now, the queue with its covers, and a search by voice or
// on the watch's keyboard; the phone's own player plays it (Spotify, YouTube Music, …). IDK Companion finds the songs
// (core/companion.h, R1M 09); the search words are kept on the watch, the last few of them.
// Its memory is taken when it opens and given back when its last screen is gone.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/sys/voice_ui.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "fig_err.h"
#include "fig_list.h"
#include "fig_loading.h"
#include "media_int.h"

#define C FIG_REF_C
#define KEPT 5
#define ONE 64                           // a search's bytes

enum { K_HEAD, K_NOW, K_SAY, K_TYPE, K_MORE, K_QUEUE, K_SUB, K_OLD, KINDS };
typedef struct {
    fig_list_t L, F;                     // the first page; the songs found
    cp_media_t m;
    uint8_t what[8 + KEPT], arg[8 + KEPT];
    uint32_t shown;
    char more[ONE + 16], upnext[24];
    char q[ONE];                         // what is looked for
    cp_state_t st; cp_err_t err; int n;
} ui_t;
static ui_t *U;
static char old[KEPT][ONE];              // the last searches, the newest first
static int nold;
static const fig_screen_t MAIN, FOUND;

static bool ui(void) { if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM); return U != NULL; }

// ----- the last searches -----

static void remember(const char *s)
{
    int at = nold < KEPT ? nold : KEPT - 1;
    for (int i = 0; i < nold; i++) if (!strcmp(old[i], s)) { at = i; break; }
    if (at == nold) nold++;
    memmove(old[1], old[0], (size_t)at * ONE);
    snprintf(old[0], ONE, "%s", s);
    fig_store_put(&MUSIC_APP, "old", old, (size_t)nold * ONE);
}
static void look(const char *s)          // the words to look for: cut at a whole letter
{
    if (!ui()) return;
    size_t n = strlen(s);
    if (n > ONE - 1) { n = ONE - 1; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    char w[ONE];
    memcpy(w, s, n); w[n] = 0;
    memcpy(U->q, w, sizeof w);
    remember(w);
    cp_media_search(w);                  // (what fails shows in its state)
    U->st = CP_IDLE;
    if (fig_nav_top() != &FOUND) fig_nav_push(&FOUND, FIG_ENTER_PUSH);
}

// ----- the first page -----

static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const int k = U->what[i];
    if (k == K_HEAD) fig_list_header(f, a, U->m.player[0] ? U->m.player : "Music", w / 2, 32);
    else if (k == K_SUB) fig_list_subheader(f, a, "Searched before", 28, h / 2);
    else if (k == K_NOW) {
        int pw = 0, ph = 0; uint32_t v = 0;
        const uint16_t *px = cp_pic(CP_PIC_COVER, 0, &pw, &ph, &v);
        fig__phone_row_pic(f, a, w, h, r, pressed, U->m.now.playing ? FIG_ICON_MUSIC_NOTE : FIG_ICON_PAUSE, px, pw, ph, v, U->m.now.title, U->m.now.artist);
    } else if (k == K_SAY) {
        const fig_button_t b = { .icon = FIG_ICON_MIC, .label = "Say a song", .kind = FIG_BTN_FILLED };
        fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
    } else if (k == K_TYPE) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_KEYBOARD, "Type a search", NULL);
    else if (k == K_MORE) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_GROUPS, U->more, NULL);
    else if (k == K_QUEUE) fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_LIST, "Up next", U->upnext);
    else fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_RESTART, old[U->arg[i]], NULL);
}
static void add(int k, int arg)
{
    fig_list_t *L = &U->L;
    const int i = L->n++;
    const bool head = k == K_HEAD, sub = k == K_SUB;
    U->what[i] = (uint8_t)k; U->arg[i] = (uint8_t)arg;
    L->h[i] = head ? FIG_LIST_HEADER_H : sub ? 64 : k == K_NOW || k == K_QUEUE ? FIG_PHONE_ROW_H : 96;
    L->w[i] = head ? FIG_LIST_HEADER_W : FIG_ROW_W;
    L->r0[i] = head || sub ? 0 : FIG_RADIUS_L;
}
static void build(void)
{
    const cp_media_t *m = &U->m;
    const int was = U->L.n;
    U->shown = m->version;
    U->L.n = 0; U->L.draw = row;
    add(K_HEAD, 0);
    const bool on = m->state == CP_MEDIA_ON;
    if (on) add(K_NOW, 0);
    add(K_SAY, 0); add(K_TYPE, 0);
    if (on) {
        if (m->queue == CP_QUEUE_ON) snprintf(U->upnext, sizeof U->upnext, m->queue_n == 1 ? "1 song" : "%d songs", m->queue_n);
        else snprintf(U->upnext, sizeof U->upnext, "%s", m->queue == CP_QUEUE_ASKING ? "Asking" : m->queue == CP_QUEUE_EMPTY ? "Empty" : "Not shared");
        add(K_QUEUE, 0);
        if (m->now.artist[0]) { snprintf(U->more, sizeof U->more, "More by %s", m->now.artist); add(K_MORE, 0); }
    }
    if (nold) add(K_SUB, 0);
    for (int i = 0; i < nold; i++) add(K_OLD, i);
    if (U->L.n != was) fig_list_reset(&U->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
/// Nothing can be asked of the phone: a page in place of the list. (Nothing playing is no reason: a search starts it.)
static bool closed(void) { return U->m.state == CP_MEDIA_OFFLINE || U->m.state == CP_MEDIA_NO_ACCESS; }

static void enter(void)
{
    if (!ui()) return;
    cp_media(&U->m);
    if (!closed()) cp_media_cmd(CP_MEDIA_REFRESH, 0);
    U->L.n = 0;
    build();
}
static void step(float dt)
{
    if (!U) return;
    static int had;
    const cp_media_state_t was = U->m.state;
    cp_media(&U->m);
    if (U->m.version != U->shown || was != U->m.state || had != nold) build();
    had = nold;
    fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (closed()) media_why_not(f, a, U->m.state); else fig_list_draw(&U->L, f, a);
}
static void press(float x, float y, bool d) { if (U && !closed()) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && !closed() && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    const int i = U && !closed() ? fig_list_hit(&U->L, x, y) : -1;
    const int k = i < 0 ? K_HEAD : U->what[i];
    if (k == K_HEAD || k == K_SUB) return;
    fig_sfx(FIG_SFX_CLICK);
    if (k == K_NOW) fig_nav_push(&MUSIC_NOW, FIG_ENTER_PUSH);
    else if (k == K_QUEUE) fig_nav_push(&MUSIC_QUEUE, FIG_ENTER_PUSH);
    else if (k == K_SAY) fig__say_words("Say a song", look);
    else if (k == K_TYPE) fig__type_words("A song, an artist", "Search", look);
    else if (k == K_MORE) look(U->m.now.artist);
    else { char s[ONE]; memcpy(s, old[U->arg[i]], ONE); look(s); }
}
static const fig_screen_t MAIN = { .name = "music", .app = &MUSIC_APP, .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap, .drag = drag };

// ----- the songs found -----

static void f_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    cp_item_t it;
    if (i == 0) { fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, U->q, f, w / 2, h / 2 + 8, w, fig_theme()->onSurface, a); return; }
    if (!cp_media_found_item(i - 1, &it)) return;
    int pw = 0, ph = 0; uint32_t v = 0;
    const uint16_t *px = cp_pic(CP_PIC_FOUND, i - 1, &pw, &ph, &v);
    fig__phone_row_pic(f, a, w, h, r, pressed, FIG_ICON_MUSIC_NOTE, px, pw, ph, v, it.title, it.artist);
}
static void f_enter(void) { if (ui()) { U->F.n = 0; U->st = CP_IDLE; } }
static void f_step(float dt)
{
    if (!U) return;
    int n;
    const cp_state_t s = cp_media_found(&U->err, &n);
    if (s != U->st || n != U->n) {
        U->st = s; U->n = n;
        U->F.n = s == CP_DONE && n ? n + 1 : 0;
        U->F.draw = f_row;
        U->F.h[0] = FIG_LIST_HEADER_H; U->F.w[0] = FIG_LIST_HEADER_W; U->F.r0[0] = 0;
        for (int i = 1; i <= n; i++) { U->F.h[i] = FIG_PHONE_ROW_H; U->F.w[i] = FIG_ROW_W; U->F.r0[i] = FIG_RADIUS_L; }
        if (U->F.n) fig_list_reset(&U->F, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
    }
    if (U->F.n) fig_list_step(&U->F, dt);
}
static bool looking(void) { return U && !U->F.n && (U->st == CP_WORKING || U->st == CP_SENDING); }
static void f_draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (U->F.n) fig_list_draw(&U->F, f, a);
    else if (looking()) fig__phone_line(&FIG_TYPE_BODY_LARGE, U->q, f, C, 296, 330, fig_theme()->onSurfaceVariant, a);
    else if (U->st == CP_FAILED) fig__phone_page(f, a, FIG_ICON_WIFI_OFF, cp_err_title(U->err), cp_err_text(U->err));
    else if (U->st == CP_DONE) fig__phone_page(f, a, FIG_ICON_MUSIC_NOTE, "No songs found", "Try the artist's name, or fewer words");
}
static void f_moving(const fig_xf_t *f, float a) { if (looking()) fig_loading(f, a, C, 206, FIG_LOADING_M, false); }
static bool f_box(int b[4]) { return looking() && fig_loading_box(C, 206, FIG_LOADING_M, b); }
static void f_press(float x, float y, bool d) { if (U && U->F.n) fig_list_press(&U->F, x, y, d); }
static bool f_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && U->F.n && fig_list_drag(&U->F, p, axis, dy); }
static void f_tap(float x, float y)
{
    const int i = U && U->F.n ? fig_list_hit(&U->F, x, y) : 0;
    if (i <= 0) return;
    if (cp_media_play_found(i - 1) != FIG_OK) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_push(&MUSIC_NOW, FIG_ENTER_PUSH);
}
static const char *f_edge(int *icon, bool *tonal) { (void)icon; *tonal = false; return U && !U->F.n && U->st == CP_FAILED ? "Try again" : NULL; }
static void f_edge_tap(void) { if (U) cp_media_search(U->q); }
static const fig_screen_t FOUND = { .name = "music-found", .app = &MUSIC_APP, .enter = f_enter, .step = f_step, .draw = f_draw, .draw_moving = f_moving, .moving_box = f_box,
                                    .press = f_press, .tap = f_tap, .drag = f_drag, .edge_action = f_edge, .edge_tap = f_edge_tap };

// ----- the app -----

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_start(void)
{
    int n = 0;
    if (fig_store_get(&MUSIC_APP, "old", old, sizeof old, &n) == FIG_OK) nold = n / ONE;
    for (int i = 0; i < KEPT; i++) old[i][ONE - 1] = 0;
}
static void on_frame(float dt)
{
    (void)dt;
    if (!U || fig_nav_moving() || fig_nav_on_stack(&MAIN) || fig_nav_on_stack(&FOUND)) return;
    heap_caps_free(U);
    U = NULL;
    cp_pic_drop(CP_PIC_FOUND);
}

static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)      // sound, as three waves
{
    const fig_theme_t *th = fig_theme_for_seed(MUSIC_APP.seed);
    const float r = d / 2;
    fig_circle(f, cx, cy, r, th->primary, a);
    for (int i = 0; i < 3; i++) {
        const float R = (0.95f - 0.2f * (float)i) * r, half = 0.62f - 0.04f * (float)i;
        fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy + 0.62f * r - 0.06f * r * (float)i), R * f->k, (0.15f - 0.02f * (float)i) * r * f->k, -FIG_PI / 2 - half, -FIG_PI / 2 + half, th->onPrimary, a);
    }
}
const fig_app_t MUSIC_APP = { .id = "music", .name = "Music", .icon = FIG_ICON_MUSIC_NOTE, .draw_icon = draw_icon, .seed = 0x8AD7A7,
                              .on_start = on_start, .on_open = on_open, .on_frame = on_frame };
