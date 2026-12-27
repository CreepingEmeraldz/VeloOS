// Wear OS-style Media Controller + Spotify Queue (PSRAM-only state, 4 B .bss on ARM).
// Controls stock phone media (Nothing X via fig_media_cmd) AND companion BLE R1M (board_media_r1_cmd),
// with a scrollable upcoming Spotify Queue view (supports Arabic RTL titles via text.c).
#include "media.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/figos/core/arabic.h"
#include "../../components/figos/core/board.h"
#include "esp_heap_caps.h"
#include "fig_hw.h"
#include "fig_list.h"
#include "fig_phone.h"
#include "figos.h"

#define QUEUE_MAX 8

typedef struct {
    float x, y, w, h, r;
    int id;
} btn_rect_t;

static const btn_rect_t BTNS[5] = {
    {  90.0f, 199.0f,  68.0f, 64.0f, 32.0f, FIG_MEDIA_PREVIOUS    }, // 0: Prev
    { 187.0f, 188.0f,  92.0f, 86.0f, 43.0f, 0                     }, // 1: Play/Pause (dynamic)
    { 308.0f, 199.0f,  68.0f, 64.0f, 32.0f, FIG_MEDIA_NEXT        }, // 2: Next
    { 118.0f, 292.0f, 104.0f, 48.0f, 24.0f, FIG_MEDIA_VOLUME_DOWN }, // 3: Vol -
    { 244.0f, 292.0f, 104.0f, 48.0f, 24.0f, FIG_MEDIA_VOLUME_UP   }, // 4: Vol +
};

typedef struct {
    fig_list_t L;
    fig_media_t now;
    bool has_now;
    board_media_item_t q[QUEUE_MAX];
    int qn;
    int down_btn;
    float vol_lvl;
    double opt_until;
    bool opt_playing;
    double status_until;
    char status[36];
} media_ui_t;

static media_ui_t *M;

static void media_ensure(void)
{
    if (!M) {
        M = heap_caps_calloc(1, sizeof *M, MALLOC_CAP_SPIRAM);
        if (M) {
            M->down_btn = -1;
            M->vol_lvl = 0.5f;
        }
    }
}

static void refresh_now(void)
{
    if (!M) return;
    fig_media_t m;
    memset(&m, 0, sizeof m);
    if (board_media_r1_now(&m) && m.available) {
        M->now = m;
        M->has_now = true;
    } else if (fig_media_get(&m) && m.available) {
        M->now = m;
        M->has_now = true;
    } else {
        M->has_now = false;
    }
    if (M->has_now && fig_now() < M->opt_until) {
        M->now.playing = M->opt_playing;
    }
}

static void set_status(const char *msg)
{
    if (!M) return;
    snprintf(M->status, sizeof M->status, "%s", msg ? msg : "");
    M->status_until = fig_now() + 2.0;
}

// Send via R1M ONLY when companion link is active; fall back to stock fig_media_cmd otherwise.
// Prevents Nothing X + IDK Companion from double-toggling play/pause.
static int send_media_once(fig_media_cmd_t cmd)
{
    int rc = board_media_r1_cmd((uint8_t)cmd, 0);
    if (rc == FIG_OK) return FIG_OK;
    return fig_media_cmd(cmd);
}

static void send_cmd(fig_media_cmd_t cmd)
{
    // Immediate optimistic UI update so button feels snappy
    if (cmd == FIG_MEDIA_PLAY || cmd == FIG_MEDIA_PAUSE) {
        M->opt_playing = (cmd == FIG_MEDIA_PLAY);
        M->opt_until = fig_now() + 1.5;
        M->now.playing = M->opt_playing;
        M->has_now = true;
    }
    int rc = send_media_once(cmd);
    if (rc == FIG_OK) {
        if (cmd == FIG_MEDIA_VOLUME_DOWN) set_status("Volume -");
        else if (cmd == FIG_MEDIA_VOLUME_UP) set_status("Volume +");
        else if (cmd == FIG_MEDIA_NEXT) set_status("Next track");
        else if (cmd == FIG_MEDIA_PREVIOUS) set_status("Previous");
        fig_sfx(FIG_SFX_CLICK);
        fig_vibrate(15, 0.35f);
    } else {
        M->opt_until = 0;
        set_status("Phone offline");
        fig_sfx(FIG_SFX_FAILURE);
    }
}

static void draw_centered(const fig_text_style_t *st, const char *s, const fig_xf_t *f,
                          float cx, float y, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, max_w, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w * 0.5f, y, c, a);
}

static int hit_btn(float x, float y)
{
    for (int i = 0; i < 5; i++) {
        const btn_rect_t *b = &BTNS[i];
        if (x >= b->x && x <= b->x + b->w && y >= b->y && y <= b->y + b->h) return i;
    }
    return -1;
}

// ----- Queue screen -----
static void queue_item_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    media_ui_t *u = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) {
        fig_list_header(f, a, "Up next", w * 0.5f, 32.0f);
        return;
    }
    if (u->qn == 0) {
        const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM,
                                                    "No queue yet\nConnect companion for queue",
                                                    w - 40.0f, 3, FIG_TEXT_CENTER);
        if (nl) fig_layer(nl, f, (w - nl->box_w) * 0.5f, (h - nl->box_h) * 0.5f, th->onSurfaceVariant, a);
        return;
    }
    int idx = i - 1;
    const board_media_item_t *it = &u->q[idx];
    fig_color_t bg = pressed ? fig_color_mix(th->surfaceContainer, fig_hex(0xFFFFFFu), 0.14f) : th->surfaceContainer;
    fig_rrect(f, 0, 0, w, h, r, bg, a);

    fig_icon(f, FIG_ICON_MUSIC_NOTE, 38.0f, h * 0.5f, 22, th->primary, a);
    float tx = 66.0f, tw = w - 88.0f;
    bool ar_t = fig_arabic_has(it->title, it->title + strlen(it->title));
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, it->title, tw, 1,
                                                ar_t ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    if (tl) {
        float x = ar_t ? (tx + tw - tl->box_w) : tx;
        fig_layer(tl, f, x, 18.0f, th->onSurface, a);
    }
    if (it->artist[0]) {
        bool ar_a = fig_arabic_has(it->artist, it->artist + strlen(it->artist));
        const fig_text_layer_t *al = fig_text_layer(&FIG_TYPE_BODY_SMALL, it->artist, tw, 1,
                                                    ar_a ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
        if (al) {
            float x = ar_a ? (tx + tw - al->box_w) : tx;
            fig_layer(al, f, x, 54.0f, th->onSurfaceVariant, a);
        }
    }
}

static void queue_enter(void)
{
    media_ensure();
    if (!M) return;
    board_media_r1_cmd(8, 0);   // request queue refresh from companion
    M->qn = board_media_queue(M->q, QUEUE_MAX);
    M->L.n = 1 + (M->qn > 0 ? M->qn : 1);
    M->L.draw = queue_item_draw;
    M->L.ctx = M;
    M->L.h[0] = FIG_LIST_HEADER_H;
    M->L.w[0] = FIG_LIST_HEADER_W;
    M->L.r0[0] = 0;
    for (int i = 1; i < M->L.n; i++) {
        M->L.w[i] = M->qn == 0 ? 340 : FIG_ROW_W;
        M->L.h[i] = M->qn == 0 ? 116 : 92;
        M->L.r0[i] = M->qn == 0 ? 0 : FIG_RADIUS_L;
    }
    fig_list_reset(&M->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void queue_step(float dt) { if (M) fig_list_step(&M->L, dt); }
static void queue_draw(const fig_xf_t *f, float a) { if (M) fig_list_draw(&M->L, f, a); }
static bool queue_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return M && fig_list_drag(&M->L, p, axis, dy);
}
static void queue_press(float x, float y, bool down)
{
    if (M && M->qn > 0) fig_list_press(&M->L, x, y, down);
}
static void queue_tap(float x, float y)
{
    if (!M || M->qn == 0) return;
    int i = fig_list_hit(&M->L, x, y);
    if (i >= 1 && i <= M->qn) {
        board_media_r1_cmd(7, (uint8_t)(i - 1));
        set_status("Playing next...");
        fig_sfx(FIG_SFX_CLICK);
        fig_vibrate(15, 0.35f);
        refresh_now();
        fig_nav_back();
    }
}

static const fig_screen_t MEDIA_QUEUE = {
    .name = "media-queue",
    .app = &MEDIA_APP,
    .time = true,
    .enter = queue_enter,
    .step = queue_step,
    .draw = queue_draw,
    .drag = queue_drag,
    .press = queue_press,
    .tap = queue_tap,
};

// ----- Main Now Playing screen -----
static const char *main_edge_action(int *icon, bool *tonal)
{
    if (icon) *icon = FIG_ICON_LIST;
    if (tonal) *tonal = true;
    return "Queue";
}

static void main_edge_tap(void)
{
    fig_nav_push(&MEDIA_QUEUE, FIG_ENTER_PUSH);
}

static void main_enter(void)
{
    media_ensure();
    if (!M) return;
    M->down_btn = -1;
    refresh_now();
}

static void main_step(float dt)
{
    (void)dt;
    if (!M) return;
    refresh_now();
    if (M->status[0] && fig_now() >= M->status_until) M->status[0] = 0;
}

static void main_draw(const fig_xf_t *f, float a)
{
    if (!M) return;
    const fig_theme_t *th = fig_theme();

    // Now Playing card
    fig_rrect(f, 68.0f, 72.0f, 330.0f, 96.0f, 28.0f, th->surfaceContainer, a);
    const char *title = (M->has_now && M->now.title[0]) ? M->now.title : "Nothing playing";
    const char *artist = (M->has_now && M->now.artist[0]) ? M->now.artist : "Connect phone player";
    draw_centered(&FIG_TYPE_TITLE_MEDIUM, title, f, 233.0f, 89.0f, 294.0f, th->onSurface, a);
    draw_centered(&FIG_TYPE_BODY_SMALL, artist, f, 233.0f, 129.0f, 290.0f, th->onSurfaceVariant, a);

    // Transport buttons
    for (int i = 0; i < 5; i++) {
        const btn_rect_t *b = &BTNS[i];
        bool pressed = (M->down_btn == i);
        fig_color_t bg = th->surfaceContainerHigh;
        fig_color_t fg = th->onSurface;
        int icon = FIG_ICON_PLAY;
        if (i == 0) {
            icon = FIG_ICON_SKIP_PREVIOUS;
        } else if (i == 1) {
            bool pl = M->has_now && M->now.playing;
            bg = pl ? th->primary : th->primaryContainer;
            fg = pl ? th->onPrimary : th->onPrimaryContainer;
            icon = pl ? FIG_ICON_PAUSE : FIG_ICON_PLAY;
        } else if (i == 2) {
            icon = FIG_ICON_SKIP_NEXT;
        } else if (i == 3) {
            bg = th->surfaceContainer;
            icon = FIG_ICON_VOLUME_DOWN;
        } else if (i == 4) {
            bg = th->surfaceContainer;
            icon = FIG_ICON_VOLUME_UP;
        }
        if (pressed) bg = fig_color_mix(bg, fig_hex(0xFFFFFFu), 0.18f);
        fig_rrect(f, b->x, b->y, b->w, b->h, b->r, bg, a);
        int isz = (i == 1) ? 38 : 26;
        fig_icon(f, icon, b->x + b->w * 0.5f, b->y + b->h * 0.5f, isz, fg, a);
    }

    if (M->status[0]) {
        draw_centered(&FIG_TYPE_LABEL_SMALL, M->status, f, 233.0f, 348.0f, 240.0f, th->onSurfaceVariant, a);
    }
}

static void main_press(float x, float y, bool down)
{
    if (!M) return;
    M->down_btn = down ? hit_btn(x, y) : -1;
}

static void main_tap(float x, float y)
{
    if (!M) return;
    int i = hit_btn(x, y);
    if (i < 0) return;
    if (i == 1) {
        bool pl = M->has_now && M->now.playing;
        send_cmd(pl ? FIG_MEDIA_PAUSE : FIG_MEDIA_PLAY);
    } else {
        send_cmd((fig_media_cmd_t)BTNS[i].id);
    }
}

static bool media_volume_rotary(int detents)
{
    if (detents == 0) return false;
    media_ensure();
    if (!M) return false;
    fig_media_cmd_t cmd = detents > 0 ? FIG_MEDIA_VOLUME_UP : FIG_MEDIA_VOLUME_DOWN;
    int steps = detents > 0 ? detents : -detents;
    if (steps > 4) steps = 4;
    for (int i = 0; i < steps; i++) {
        send_media_once(cmd);
    }
    M->vol_lvl += (float)detents * 0.1f;
    if (M->vol_lvl < 0.0f) M->vol_lvl = 0.0f;
    if (M->vol_lvl > 1.0f) M->vol_lvl = 1.0f;
    fig_rotary_level(M->vol_lvl);
    fig_sfx(FIG_SFX_CLICK);
    return true;
}

static const fig_screen_t MEDIA_MAIN = {
    .name = "media",
    .app = &MEDIA_APP,
    .time = true,
    .enter = main_enter,
    .step = main_step,
    .draw = main_draw,
    .press = main_press,
    .tap = main_tap,
    .rotary = media_volume_rotary,
    .edge_action = main_edge_action,
    .edge_tap = main_edge_tap,
};

static void on_open(void) { fig_nav_push(&MEDIA_MAIN, FIG_ENTER_PUSH); }

// ----- Wear OS Live Tile (0 B .bss, y=110..340, interactive Prev / Play-Pause / Next) -----
static const btn_rect_t TILE_BTNS[3] = {
    {  96.0f, 228.0f, 68.0f, 64.0f, 32.0f, FIG_MEDIA_PREVIOUS },
    { 189.0f, 220.0f, 88.0f, 80.0f, 40.0f, 0                  },
    { 302.0f, 228.0f, 68.0f, 64.0f, 32.0f, FIG_MEDIA_NEXT     },
};

static bool tile_read_media(fig_media_t *m)
{
    memset(m, 0, sizeof *m);
    bool ok = false;
    if (board_media_r1_now(m) && m->available) ok = true;
    else if (fig_media_get(m) && m->available) ok = true;
    if (ok && M && fig_now() < M->opt_until) m->playing = M->opt_playing;
    return ok;
}

static void media_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_media_t m;
    bool has = tile_read_media(&m);

    // Track info card (y=118..204)
    fig_rrect(f, 68.0f, 118.0f, 330.0f, 86.0f, 24.0f, th->surfaceContainer, a);
    const char *title = (has && m.title[0]) ? m.title : "Nothing playing";
    const char *artist = (has && m.artist[0]) ? m.artist : "Tap to open Media";
    draw_centered(&FIG_TYPE_TITLE_SMALL, title, f, 233.0f, 134.0f, 294.0f, th->onSurface, a);
    draw_centered(&FIG_TYPE_BODY_SMALL, artist, f, 233.0f, 169.0f, 286.0f, th->onSurfaceVariant, a);

    // Interactive transport row (y=220..300)
    for (int i = 0; i < 3; i++) {
        const btn_rect_t *b = &TILE_BTNS[i];
        fig_color_t bg = th->surfaceContainerHigh;
        fig_color_t fg = th->onSurface;
        int icon = i == 0 ? FIG_ICON_SKIP_PREVIOUS : FIG_ICON_SKIP_NEXT;
        if (i == 1) {
            bool pl = has && m.playing;
            bg = pl ? th->primary : th->primaryContainer;
            fg = pl ? th->onPrimary : th->onPrimaryContainer;
            icon = pl ? FIG_ICON_PAUSE : FIG_ICON_PLAY;
        }
        fig_rrect(f, b->x, b->y, b->w, b->h, b->r, bg, a);
        fig_icon(f, icon, b->x + b->w * 0.5f, b->y + b->h * 0.5f, i == 1 ? 36 : 26, fg, a);
    }
}

static void media_tile_tap(float x, float y)
{
    for (int i = 0; i < 3; i++) {
        const btn_rect_t *b = &TILE_BTNS[i];
        if (x >= b->x && x <= b->x + b->w && y >= b->y && y <= b->y + b->h) {
            fig_media_t m;
            bool has = tile_read_media(&m);
            fig_media_cmd_t cmd = i == 1
                ? ((has && m.playing) ? FIG_MEDIA_PAUSE : FIG_MEDIA_PLAY)
                : (fig_media_cmd_t)b->id;
            media_ensure();
            if (M && (cmd == FIG_MEDIA_PLAY || cmd == FIG_MEDIA_PAUSE)) {
                M->opt_playing = (cmd == FIG_MEDIA_PLAY);
                M->opt_until = fig_now() + 1.5;
            }
            if (send_media_once(cmd) == FIG_OK) {
                fig_sfx(FIG_SFX_CLICK);
                fig_vibrate(15, 0.35f);
            } else {
                if (M) M->opt_until = 0;
                fig_sfx(FIG_SFX_FAILURE);
            }
            return;
        }
    }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, 160.0f, 110.0f);
    on_open();
}

static const char *media_tile_button(int *icon)
{
    if (icon) *icon = FIG_ICON_MUSIC_NOTE;
    return "Open";
}

static const fig_tile_t MEDIA_TILE = {
    .title = "Media",
    .draw = media_tile_draw,
    .tap = media_tile_tap,
    .button = media_tile_button,
    .rotary = NULL,   // crown volume ONLY inside opened Media app, never on carousel
};

const fig_app_t MEDIA_APP = {
    .id = "media",
    .name = "Media",
    .icon = FIG_ICON_MUSIC_NOTE,
    .seed = 0x1DB954,
    .on_open = on_open,
    .tile = &MEDIA_TILE,
};
