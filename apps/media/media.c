// The phone's player, as Wear's media controls: what plays, play and skip, its volume (the crown too) and what comes next.
// IDK Companion on the phone is the only source (core/companion.h): without it the app says so and controls nothing.
// Its memory is taken when a screen opens and given back when the last one is gone.
#include "media.h"
#include "media_int.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "fig_err.h"
#include "fig_hw.h"
#include "fig_list.h"
#include "fig_loading.h"
#include "figos.h"

#define C FIG_REF_C
#define NBTN 5
#define PLAY_R 52.0f
#define RING_R 66.0f

typedef struct { float x, y, r; int cmd; } btn_t;                 // a target is its circle grown to FIG_TARGET_MIN
static const btn_t MAIN_B[NBTN] = {
    { C, 214, PLAY_R, 0 }, { 94, 214, 44, FIG_MEDIA_PREVIOUS }, { 372, 214, 44, FIG_MEDIA_NEXT },
    { 100, 310, 34, FIG_MEDIA_VOLUME_DOWN }, { 366, 310, 34, FIG_MEDIA_VOLUME_UP },
};
static const btn_t TILE_B[3] = { { C, 298, 41, 0 }, { 121, 298, 38, FIG_MEDIA_PREVIOUS }, { 345, 298, 38, FIG_MEDIA_NEXT } };
#define COVER_A 0.42f                    // the cover behind the words: how much of it shows

typedef struct {
    fig_list_t L;
    cp_media_t m;
    cp_item_t q[CP_QUEUE_MAX];
    uint32_t shown;                      // the version the queue's rows are of
    bool built;
    int down;
} ui_t;
static ui_t *M;
static float crown;                      // detents not yet a step

static bool ask(int cmd, int arg)
{
    if (cp_media_cmd(cmd, arg) != FIG_OK) { fig_sfx(FIG_SFX_FAILURE); return false; }
    fig_sfx(FIG_SFX_CLICK);
    return true;
}
static void play_pause(bool playing) { ask(playing ? FIG_MEDIA_PAUSE : FIG_MEDIA_PLAY, 0); }

static int hit(const btn_t *b, int n, float x, float y)
{
    int best = -1; float d0 = 1e9f;
    for (int i = 0; i < n; i++) {
        float d = hypotf(x - b[i].x, y - b[i].y);
        if (d < fmaxf(b[i].r, FIG_TARGET_MIN / 2) + FIG_SPACE_XXS && d - b[i].r < d0) { d0 = d - b[i].r; best = i; }
    }
    return best;
}

static void round_button(const fig_xf_t *f, float a, const btn_t *b, int icon, float size, bool main, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    fig_color_t on = main ? th->onPrimary : th->onSurface;
    fig_circle(f, b->x, b->y, b->r, main ? th->primary : th->surfaceContainer, a);
    if (pressed) fig_circle(f, b->x, b->y, b->r, on, a * FIG_STATE_PRESSED);
    fig_icon(f, icon, b->x, b->y, size, on, a);
}

static void buttons(const fig_xf_t *f, float a, const btn_t *b, int n, bool playing, int down)
{
    static const int IC[NBTN] = { 0, FIG_ICON_SKIP_PREVIOUS, FIG_ICON_SKIP_NEXT, FIG_ICON_VOLUME_DOWN, FIG_ICON_VOLUME_UP };
    for (int i = 0; i < n; i++)
        round_button(f, a, &b[i], i ? IC[i] : playing ? FIG_ICON_PAUSE : FIG_ICON_PLAY, i ? FIG_ICON_SIZE_M : FIG_ICON_SIZE_L, !i, down == i);
}

void media_why_not(const fig_xf_t *f, float a, cp_media_state_t s)
{
    if (s == CP_MEDIA_OFFLINE) fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(CP_ERR_OFFLINE), cp_err_text(CP_ERR_OFFLINE));
    else if (s == CP_MEDIA_NO_ACCESS) fig__phone_page(f, a, FIG_ICON_LOCK, "Allow it on the phone", "In VeloOS there, turn on notification access");
    else if (s == CP_MEDIA_NONE) fig__phone_page(f, a, FIG_ICON_MUSIC_NOTE, "Nothing playing", "Start a song on your phone, or go on with the last one");
    else fig__phone_line(&FIG_TYPE_BODY_LARGE, "Asking your phone", f, C, 296, 330, fig_theme()->onSurfaceVariant, a);
}

static bool ui(void)
{
    if (!M) { M = heap_caps_calloc(1, sizeof *M, MALLOC_CAP_SPIRAM); if (M) M->down = -1; }
    return M != NULL;
}

// ----- up next -----

static void q_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Up next", w / 2, 32); return; }
    int pw = 0, ph = 0; uint32_t v = 0;  // (asked for as its row comes into view)
    const uint16_t *px = cp_pic(CP_PIC_QUEUE, i - 1, &pw, &ph, &v);
    fig__phone_row_pic(f, a, w, h, r, pressed, FIG_ICON_MUSIC_NOTE, px, pw, ph, v, M->q[i - 1].title, M->q[i - 1].artist);
}
static void q_build(void)
{
    int n = 0;
    if (M->m.state == CP_MEDIA_ON && M->m.queue == CP_QUEUE_ON)
        while (n < M->m.queue_n && n < CP_QUEUE_MAX && cp_media_item(n, &M->q[n])) n++;
    M->shown = M->m.version;
    bool same = M->built && M->L.n == n + 1;
    M->built = true;
    if (same) return;                    // (new words in the same rows: the list stays where it is)
    M->L.n = n + 1;
    M->L.draw = q_row;
    M->L.h[0] = FIG_LIST_HEADER_H; M->L.w[0] = FIG_LIST_HEADER_W; M->L.r0[0] = 0;
    for (int i = 1; i <= n; i++) { M->L.h[i] = FIG_PHONE_ROW_H; M->L.w[i] = FIG_ROW_W; M->L.r0[i] = FIG_RADIUS_L; }
    fig_list_reset(&M->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static bool q_waits(void) { return M->m.state == CP_MEDIA_ASKING || (M->m.state == CP_MEDIA_ON && M->m.queue == CP_QUEUE_ASKING); }
static void q_enter(void)
{
    if (!ui()) return;
    cp_media_cmd(CP_MEDIA_REFRESH, 0);
    cp_media(&M->m);
    M->built = false;
    q_build();
}
static void q_step(float dt)
{
    if (!M) return;
    cp_media(&M->m);
    if (M->m.version != M->shown) q_build();
    if (M->L.n > 1) fig_list_step(&M->L, dt);
}
static void q_draw(const fig_xf_t *f, float a)
{
    if (!M) return;
    if (M->L.n > 1) fig_list_draw(&M->L, f, a);
    else if (M->m.state != CP_MEDIA_ON) media_why_not(f, a, M->m.state);
    else if (q_waits()) fig__phone_line(&FIG_TYPE_BODY_LARGE, "Getting the queue", f, C, 296, 330, fig_theme()->onSurfaceVariant, a);
    else if (M->m.queue == CP_QUEUE_UNSHARED) fig__phone_page(f, a, FIG_ICON_LIST, "No queue to show", "This player doesn't share its queue. Skip still works");
    else fig__phone_page(f, a, FIG_ICON_LIST, "Nothing up next", "The queue on your phone is empty");
}
static void wait_moving(const fig_xf_t *f, float a, bool on) { if (on) fig_loading(f, a, C, 206, FIG_LOADING_M, false); }
static void q_moving(const fig_xf_t *f, float a) { wait_moving(f, a, M && M->L.n <= 1 && q_waits()); }
static bool q_box(int b[4]) { return M && M->L.n <= 1 && q_waits() && fig_loading_box(C, 206, FIG_LOADING_M, b); }
static void q_press(float x, float y, bool d) { if (M && M->L.n > 1) fig_list_press(&M->L, x, y, d); }
static bool q_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return M && M->L.n > 1 && fig_list_drag(&M->L, p, axis, dy); }
static void q_tap(float x, float y)
{
    int i = M && M->L.n > 1 ? fig_list_hit(&M->L, x, y) : 0;
    if (i > 0 && ask(CP_MEDIA_PLAY_ITEM, i - 1)) fig_nav_back();
}
#define QUEUE_SCREEN(n, app_) { .name = n, .app = app_, .enter = q_enter, .step = q_step, .draw = q_draw, \
                                    .draw_moving = q_moving, .moving_box = q_box, .drag = q_drag, .press = q_press, .tap = q_tap }
static const fig_screen_t QUEUE = QUEUE_SCREEN("media-queue", &MEDIA_APP);
const fig_screen_t MUSIC_QUEUE = QUEUE_SCREEN("music-queue", &MUSIC_APP);     // the Music app's own, in its colours

// ----- now playing -----

static void enter(void) { if (ui()) { M->down = -1; cp_media(&M->m); if (M->m.state == CP_MEDIA_ON) cp_media_cmd(CP_MEDIA_REFRESH, 0); } }
static void step(float dt) { (void)dt; if (M) cp_media(&M->m); }

static void draw(const fig_xf_t *f, float a)
{
    if (!M) return;
    const fig_theme_t *th = fig_theme();
    const cp_media_t *m = &M->m;
    if (m->state != CP_MEDIA_ON) { media_why_not(f, a, m->state); return; }
    int pw = 0, ph = 0; uint32_t pv = 0;
    const uint16_t *px = cp_pic(CP_PIC_COVER, 0, &pw, &ph, &pv);
    if (px) fig__phone_backdrop(f, a, px, pw, ph, pv, COVER_A);
    fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, m->now.title, f, C, 80, 300, th->onSurface, a);
    fig__phone_line(&FIG_TYPE_BODY_MEDIUM, m->now.artist, f, C, 120, 340, th->onSurfaceVariant, a);
    if (m->dur_s > 0) {
        float v = (float)m->pos_s / (float)m->dur_s, a0 = -FIG_PI / 2;
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, MAIN_B[0].y), RING_R * f->k, FIG_STROKE_TRACK * f->k, 0, 2 * FIG_PI, th->surfaceContainerHigh, a);
        if (v > 0) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, MAIN_B[0].y), RING_R * f->k, FIG_STROKE_TRACK * f->k, a0, a0 + 2 * FIG_PI * fminf(v, 1), th->primary, a);
    }
    buttons(f, a, MAIN_B, NBTN, m->now.playing, M->down);
    if (m->volume >= 0) {
        char s[24];
        snprintf(s, sizeof s, "%d%%", m->volume);
        fig__phone_line(&FIG_TYPE_LABEL_MEDIUM, s, f, C, 316, 130, th->onSurfaceVariant, a);
    }
}
static void moving(const fig_xf_t *f, float a) { wait_moving(f, a, M && M->m.state == CP_MEDIA_ASKING); }
static bool box(int b[4]) { return M && M->m.state == CP_MEDIA_ASKING && fig_loading_box(C, 206, FIG_LOADING_M, b); }
static void press(float x, float y, bool d) { if (M) M->down = d && M->m.state == CP_MEDIA_ON ? hit(MAIN_B, NBTN, x, y) : -1; }
static void tap(float x, float y)
{
    int i = M && M->m.state == CP_MEDIA_ON ? hit(MAIN_B, NBTN, x, y) : -1;
    if (!i) play_pause(M->m.now.playing);
    else if (i > 0) ask(MAIN_B[i].cmd, 0);
}
static bool rotary(int n)
{
    if (!M || M->m.state != CP_MEDIA_ON) return false;
    crown += (float)n / 2;               // two detents a step: the phone's volume has about fifteen
    int k = (int)crown;
    crown -= (float)k;
    k = k > 3 ? 3 : k < -3 ? -3 : k;
    for (int i = k < 0 ? -k : k; i > 0; i--) cp_media_cmd(k > 0 ? FIG_MEDIA_VOLUME_UP : FIG_MEDIA_VOLUME_DOWN, 0);
    if (M->m.volume >= 0) fig_rotary_level((float)M->m.volume / 100);
    return true;
}
static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    if (!M) return NULL;
    *tonal = M->m.state == CP_MEDIA_ON;
    return M->m.state == CP_MEDIA_ON ? "Queue" : M->m.state == CP_MEDIA_NONE ? "Play" : NULL;
}
static void edge_tap(void)
{
    if (!M) return;
    if (M->m.state == CP_MEDIA_ON) fig_nav_push(fig_nav_current() == &MUSIC_NOW ? &MUSIC_QUEUE : &QUEUE, FIG_ENTER_PUSH);
    else cp_media_cmd(FIG_MEDIA_PLAY, 0);
}
#define NOW_SCREEN(n, app_) { .name = n, .app = app_, .enter = enter, .step = step, .draw = draw, \
                                   .draw_moving = moving, .moving_box = box, .press = press, .tap = tap, .rotary = rotary, \
                                   .edge_action = edge, .edge_tap = edge_tap }
static const fig_screen_t MAIN = NOW_SCREEN("media", &MEDIA_APP);
const fig_screen_t MUSIC_NOW = NOW_SCREEN("music-now", &MUSIC_APP);

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_frame(float dt)
{
    (void)dt;
    if (!M || fig_nav_on_stack(&MAIN) || fig_nav_on_stack(&QUEUE) || fig_nav_on_stack(&MUSIC_NOW) || fig_nav_on_stack(&MUSIC_QUEUE) || fig_nav_moving()) return;
    heap_caps_free(M);
    M = NULL;
    cp_pic_drop(CP_PIC_QUEUE);           // (the cover stays while the song does: the tile shows it)
}

// ----- the tile -----

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    cp_media_t m;
    cp_media(&m);
    const bool on = m.state == CP_MEDIA_ON;
    if (on) {
        int pw = 0, ph = 0; uint32_t v = 0;
        const uint16_t *px = cp_pic(CP_PIC_COVER, 0, &pw, &ph, &v);
        if (px) fig__phone_image(f, a, px, pw, ph, v, C - 40, 112, 80, 80, FIG_RADIUS_S);
        else {
            fig_rrect(f, C - 40, 112, 80, 80, FIG_RADIUS_S, th->surfaceContainerHigh, a);
            fig_icon(f, FIG_ICON_MUSIC_NOTE, C, 152, FIG_ICON_SIZE_L, th->primary, a);
        }
    }
    fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, on ? m.now.title : m.state == CP_MEDIA_OFFLINE ? cp_err_title(CP_ERR_OFFLINE) : "Nothing playing",
                    f, C, on ? 211 : 200, on ? 400 : 370, th->onSurface, a);
    fig__phone_line(&FIG_TYPE_BODY_MEDIUM, on ? m.now.artist : m.state == CP_MEDIA_OFFLINE ? "Open VeloOS on the phone" : "Play one on your phone",
                    f, C, 242, on ? 360 : 380, th->onSurfaceVariant, a);
    if (on) buttons(f, a, TILE_B, 3, m.now.playing, -1);
}
static void tile_tap(float x, float y)
{
    cp_media_t m;
    cp_media(&m);
    int i = m.state == CP_MEDIA_ON ? hit(TILE_B, 3, x, y) : -1;
    if (!i) play_pause(m.now.playing);
    else if (i > 0) ask(TILE_B[i].cmd, 0);
    else { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, 160, 90); on_open(); }
}
static const char *tile_button(int *icon)      // (its own three buttons stand there while something plays)
{
    (void)icon;
    cp_media_t m;
    cp_media(&m);
    return m.state == CP_MEDIA_ON ? NULL : "Open";
}
static const fig_tile_t TILE = { .title = "Media", .draw = tile_draw, .tap = tile_tap, .button = tile_button };

const fig_app_t MEDIA_APP = { .id = "media", .name = "Media", .icon = FIG_ICON_MUSIC_NOTE, .seed = 0x8AD7A7,
                              .on_open = on_open, .on_frame = on_frame, .tile = &TILE };
