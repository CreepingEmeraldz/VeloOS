// Wear OS-style Dialer & Favorites (PSRAM-only state, 4 B .bss on ARM).
// Keypad dials via companion R1D (board_dial); Favorites load from R1D sync and persist in FSTORE.
#include "dialer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/figos/core/arabic.h"
#include "../../components/figos/core/board.h"
#include "esp_heap_caps.h"
#include "fig_list.h"
#include "fig_store.h"
#include "figos.h"

#define NUM_MAX 20
#define FAV_MAX 12

typedef struct {
    float x, y, w, h, r;
    char ch;      // '0'..'9','*','#','+' or 0 for Call/Back
    uint8_t kind; // 0 char, 1 Call, 2 Backspace
} dkey_t;

typedef struct {
    fig_list_t L;
    dkey_t keys[15];
    int nkeys;
    int down_key;
    char num[NUM_MAX + 1];
    int len;
    board_contact_t favs[FAV_MAX];
    int nfavs;
    bool favs_loaded;
    char status[36];
    double status_until;
} dialer_ui_t;

static dialer_ui_t *D;
static void load_favs_store(void);

static void build_keys(void)
{
    if (!D) return;
    static const char PAD[12] = { '1', '2', '3', '4', '5', '6', '7', '8', '9', '*', '0', '#' };
    int k = 0;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 3; c++) {
            D->keys[k++] = (dkey_t){ 107.0f + c * 86.0f, 98.0f + r * 46.0f, 80.0f, 42.0f, 20.0f, PAD[r * 3 + c], 0 };
        }
    }
    // Action row (y=286..332, clean ~22 px gap above native Favorites edge button)
    D->keys[k++] = (dkey_t){ 107.0f, 286.0f,  58.0f, 46.0f, 23.0f, '+', 0 };
    D->keys[k++] = (dkey_t){ 171.0f, 286.0f, 124.0f, 46.0f, 23.0f,   0, 1 };
    D->keys[k++] = (dkey_t){ 301.0f, 286.0f,  58.0f, 46.0f, 23.0f,   0, 2 };
    D->nkeys = k;
}

static void dialer_ensure(void)
{
    if (!D) {
        D = heap_caps_calloc(1, sizeof *D, MALLOC_CAP_SPIRAM);
        if (D) {
            D->down_key = -1;
            build_keys();
        }
    }
    if (D && !D->favs_loaded) {
        D->favs_loaded = true;
        int got = board_contacts_get(D->favs, FAV_MAX);
        if (got > 0) D->nfavs = got;
        else load_favs_store();
    }
}

static void set_status(const char *msg)
{
    if (!D) return;
    snprintf(D->status, sizeof D->status, "%s", msg ? msg : "");
    D->status_until = fig_now() + 2.0;
}

static void draw_centered(const fig_text_style_t *st, const char *s, const fig_xf_t *f,
                          float cx, float cy, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, max_w, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w * 0.5f, cy - l->box_h * 0.5f, c, a);
}

static int hit_key(float x, float y)
{
    if (!D) return -1;
    for (int i = 0; i < D->nkeys; i++) {
        const dkey_t *k = &D->keys[i];
        if (x >= k->x && x <= k->x + k->w && y >= k->y && y <= k->y + k->h) return i;
    }
    return -1;
}

static void save_favs_store(void)
{
    if (!D || D->nfavs <= 0) return;
    char buf[768];
    int o = 0;
    for (int i = 0; i < D->nfavs && o < (int)sizeof buf - 2; i++) {
        int n = snprintf(buf + o, sizeof buf - (size_t)o, "%s\t%s\n", D->favs[i].name, D->favs[i].number);
        if (n <= 0 || o + n >= (int)sizeof buf) break;
        o += n;
    }
    if (o > 0) fig_store_put(&DIALER_APP, "favs", buf, o);
}

static void load_favs_store(void)
{
    if (!D) return;
    char buf[768];
    int n = 0;
    if (fig_store_get(&DIALER_APP, "favs", buf, (int)sizeof buf - 1, &n) != FIG_OK || n <= 0) return;
    buf[n] = 0;
    D->nfavs = 0;
    char *p = buf;
    while (*p && D->nfavs < FAV_MAX) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        char *tab = strchr(p, '\t');
        if (tab && tab != p && tab[1]) {
            *tab = 0;
            snprintf(D->favs[D->nfavs].name, sizeof D->favs[0].name, "%s", p);
            snprintf(D->favs[D->nfavs].number, sizeof D->favs[0].number, "%s", tab + 1);
            D->nfavs++;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

static void do_dial(const char *number, const char *label)
{
    if (!D || !number || !number[0]) return;
    int rc = board_dial(number);
    if (rc == FIG_OK) {
        if (label && label[0]) {
            char msg[36];
            snprintf(msg, sizeof msg, "Calling %s", label);
            set_status(msg);
        } else {
            set_status("Calling...");
        }
        fig_sfx(FIG_SFX_START);
        fig_vibrate(25, 0.45f);
    } else {
        set_status("Phone offline");
        fig_sfx(FIG_SFX_FAILURE);
    }
}

// ----- Favorites screen -----
static void fav_item_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    dialer_ui_t *u = L->ctx;
    const fig_theme_t *th = fig_theme();
    if (i == 0) {
        fig_list_header(f, a, "Favorites", w * 0.5f, 32.0f);
        return;
    }
    if (u->nfavs == 0) {
        const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM,
                                                    "No favorites yet\nConnect companion to sync",
                                                    w - 40.0f, 3, FIG_TEXT_CENTER);
        if (nl) fig_layer(nl, f, (w - nl->box_w) * 0.5f, (h - nl->box_h) * 0.5f, th->onSurfaceVariant, a);
        return;
    }
    const board_contact_t *c = &u->favs[i - 1];
    fig_color_t bg = pressed ? fig_color_mix(th->surfaceContainer, fig_hex(0xFFFFFFu), 0.14f) : th->surfaceContainer;
    fig_rrect(f, 0, 0, w, h, r, bg, a);

    fig_icon(f, FIG_ICON_SMARTPHONE, 38.0f, h * 0.5f, 22, fig_hex(0x34A853u), a);
    float tx = 66.0f, tw = w - 88.0f;
    bool ar_n = fig_arabic_has(c->name, c->name + strlen(c->name));
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, c->name, tw, 1,
                                                ar_n ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    if (tl) {
        float x = ar_n ? (tx + tw - tl->box_w) : tx;
        fig_layer(tl, f, x, 18.0f, th->onSurface, a);
    }
    const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_BODY_SMALL, c->number, tw, 1, FIG_TEXT_LEFT);
    if (nl) fig_layer(nl, f, tx, 54.0f, th->onSurfaceVariant, a);
}

static void favs_enter(void)
{
    dialer_ensure();
    if (!D) return;
    int got = board_contacts_get(D->favs, FAV_MAX);
    if (got > 0) {
        D->nfavs = got;
        save_favs_store();
    } else {
        load_favs_store();
        board_contacts_req_sync();
    }
    D->L.n = 1 + (D->nfavs > 0 ? D->nfavs : 1);
    D->L.draw = fav_item_draw;
    D->L.ctx = D;
    D->L.h[0] = FIG_LIST_HEADER_H;
    D->L.w[0] = FIG_LIST_HEADER_W;
    D->L.r0[0] = 0;
    for (int i = 1; i < D->L.n; i++) {
        D->L.w[i] = D->nfavs == 0 ? 340 : FIG_ROW_W;
        D->L.h[i] = D->nfavs == 0 ? 116 : 92;
        D->L.r0[i] = D->nfavs == 0 ? 0 : FIG_RADIUS_L;
    }
    fig_list_reset(&D->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void favs_step(float dt) { if (D) fig_list_step(&D->L, dt); }
static void favs_draw(const fig_xf_t *f, float a) { if (D) fig_list_draw(&D->L, f, a); }
static bool favs_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return D && fig_list_drag(&D->L, p, axis, dy);
}
static void favs_press(float x, float y, bool down)
{
    if (D && D->nfavs > 0) fig_list_press(&D->L, x, y, down);
}
static void favs_tap(float x, float y)
{
    if (!D || D->nfavs == 0) return;
    int i = fig_list_hit(&D->L, x, y);
    if (i >= 1 && i <= D->nfavs) {
        const board_contact_t *c = &D->favs[i - 1];
        snprintf(D->num, sizeof D->num, "%s", c->number);
        D->len = (int)strlen(D->num);
        do_dial(c->number, c->name);
        fig_nav_back();
    }
}

static const fig_screen_t DIALER_FAVS = {
    .name = "dialer-favs",
    .app = &DIALER_APP,
    .time = true,
    .enter = favs_enter,
    .step = favs_step,
    .draw = favs_draw,
    .drag = favs_drag,
    .press = favs_press,
    .tap = favs_tap,
};

// ----- Main Keypad screen -----
static const char *main_edge_action(int *icon, bool *tonal)
{
    if (icon) *icon = FIG_ICON_GROUPS;
    if (tonal) *tonal = true;
    return "Favorites";
}

static void main_edge_tap(void)
{
    fig_nav_push(&DIALER_FAVS, FIG_ENTER_PUSH);
}

static void main_enter(void)
{
    dialer_ensure();
    if (!D) return;
    D->down_key = -1;
}

static void main_step(float dt)
{
    (void)dt;
    if (D && D->status[0] && fig_now() >= D->status_until) D->status[0] = 0;
}

static void main_draw(const fig_xf_t *f, float a)
{
    if (!D) return;
    const fig_theme_t *th = fig_theme();

    // Top number display pill
    fig_rrect(f, 95.0f, 52.0f, 276.0f, 40.0f, 20.0f, th->surfaceContainer, a);
    if (D->status[0]) {
        draw_centered(&FIG_TYPE_BODY_SMALL, D->status, f, 233.0f, 72.0f, 248.0f, th->primary, a);
    } else if (D->len > 0) {
        draw_centered(&FIG_TYPE_TITLE_MEDIUM, D->num, f, 233.0f, 72.0f, 248.0f, th->onSurface, a);
    } else {
        draw_centered(&FIG_TYPE_BODY_SMALL, "Enter number", f, 233.0f, 72.0f, 248.0f, th->onSurfaceVariant, a);
    }

    // Keys
    for (int i = 0; i < D->nkeys; i++) {
        const dkey_t *k = &D->keys[i];
        bool pressed = (D->down_key == i);
        fig_color_t bg = th->surfaceContainerHigh;
        fig_color_t fg = th->onSurface;
        if (k->kind == 1) {
            if (D->len > 0) { bg = fig_hex(0x1E8E3Eu); fg = fig_hex(0xFFFFFFu); }
            else { bg = th->surfaceContainer; fg = th->onSurfaceVariant; }
        }
        if (pressed) bg = fig_color_mix(bg, fig_hex(0xFFFFFFu), 0.18f);
        fig_rrect(f, k->x, k->y, k->w, k->h, k->r, bg, a);

        if (k->kind == 0) {
            char s[2] = { k->ch, 0 };
            draw_centered(&FIG_TYPE_TITLE_SMALL, s, f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, k->w, fg, a);
        } else if (k->kind == 1) {
            draw_centered(&FIG_TYPE_BODY_SMALL, "Call", f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, k->w, fg, a);
        } else {
            fig_icon(f, FIG_ICON_BACKSPACE, k->x + k->w * 0.5f, k->y + k->h * 0.5f, 22, fg, a);
        }
    }
}

static void main_press(float x, float y, bool down)
{
    if (!D) return;
    D->down_key = down ? hit_key(x, y) : -1;
}

static void main_tap(float x, float y)
{
    if (!D) return;
    int i = hit_key(x, y);
    if (i < 0) return;
    const dkey_t *k = &D->keys[i];
    if (k->kind == 0) {
        if (D->len < NUM_MAX) {
            D->num[D->len++] = k->ch;
            D->num[D->len] = 0;
            D->status[0] = 0;
            fig_sfx(FIG_SFX_CLICK);
        }
    } else if (k->kind == 1) {
        if (D->len > 0) do_dial(D->num, NULL);
    } else if (k->kind == 2) {
        if (D->len > 0) {
            D->num[--D->len] = 0;
            D->status[0] = 0;
            fig_sfx(FIG_SFX_CLICK);
        }
    }
}

static const fig_screen_t DIALER_MAIN = {
    .name = "dialer",
    .app = &DIALER_APP,
    .time = true,
    .enter = main_enter,
    .step = main_step,
    .draw = main_draw,
    .press = main_press,
    .tap = main_tap,
    .edge_action = main_edge_action,
    .edge_tap = main_edge_tap,
};

static void on_open(void) { fig_nav_push(&DIALER_MAIN, FIG_ENTER_PUSH); }

// ----- Wear OS Live Quick Dial Tile (0 B .bss, y=110..340, top 3 synced Favorites) -----
static int tile_get_favs(board_contact_t out[3])
{
    int n = board_contacts_get(out, 3);
    if (n > 0) return n;
    dialer_ensure();
    if (D && D->nfavs > 0) {
        n = D->nfavs < 3 ? D->nfavs : 3;
        memcpy(out, D->favs, (size_t)n * sizeof *out);
        return n;
    }
    return 0;
}

static void dialer_tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    board_contact_t fav[3];
    int n = tile_get_favs(fav);
    if (n == 0) {
        fig_rrect(f, 68.0f, 168.0f, 330.0f, 108.0f, 24.0f, th->surfaceContainer, a);
        const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM,
                                                    "No favorites synced\nTap Keypad to dial",
                                                    290.0f, 3, FIG_TEXT_CENTER);
        if (nl) fig_layer(nl, f, FIG_REF_C - nl->box_w * 0.5f, 222.0f - nl->box_h * 0.5f, th->onSurfaceVariant, a);
        return;
    }
    for (int i = 0; i < n; i++) {
        float y = 118.0f + i * 74.0f;
        fig_rrect(f, 68.0f, y, 330.0f, 68.0f, 24.0f, th->surfaceContainer, a);
        fig_icon(f, FIG_ICON_SMARTPHONE, 100.0f, y + 34.0f, 22, fig_hex(0x34A853u), a);
        const float tx = 128.0f, tw = 248.0f;
        bool ar = fig_arabic_has(fav[i].name, fav[i].name + strlen(fav[i].name));
        const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, fav[i].name, tw, 1,
                                                    ar ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
        if (tl) {
            float x = ar ? (tx + tw - tl->box_w) : tx;
            fig_layer(tl, f, x, y + 6.0f, th->onSurface, a);
        }
        const fig_text_layer_t *nl = fig_text_layer(&FIG_TYPE_LABEL_SMALL, fav[i].number, tw, 1, FIG_TEXT_LEFT);
        if (nl) fig_layer(nl, f, tx, y + 35.0f, th->onSurfaceVariant, a);
    }
}

static void dialer_tile_tap(float x, float y)
{
    board_contact_t fav[3];
    int n = tile_get_favs(fav);
    if (x >= 68.0f && x <= 398.0f) {
        for (int i = 0; i < n; i++) {
            float ry = 118.0f + i * 74.0f;
            if (y >= ry && y <= ry + 68.0f) {
                int rc = board_dial(fav[i].number);
                if (rc == FIG_OK) {
                    fig_sfx(FIG_SFX_START);
                    fig_vibrate(25, 0.45f);
                } else {
                    fig_sfx(FIG_SFX_FAILURE);
                }
                return;
            }
        }
    }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120.0f);
    on_open();
}

static const char *dialer_tile_button(int *icon)
{
    if (icon) *icon = FIG_ICON_SMARTPHONE;
    return "Keypad";
}

static const fig_tile_t DIALER_TILE = {
    .title = "Quick dial",
    .draw = dialer_tile_draw,
    .tap = dialer_tile_tap,
    .button = dialer_tile_button,
};

// Crisp dedicated green Wear OS Phone icon (0 B .bss, 0 B font cost)
static void dialer_draw_icon(const fig_xf_t *f, float a, float cx, float cy, float size)
{
    const float r = size * 0.5f;
    fig_circle(f, cx, cy, r, fig_hex(0x34A853u), a);
    // Stylized white handset silhouette (earpiece + bridge + mouthpiece)
    fig_color_t w = fig_hex(0xFFFFFFu);
    fig_rrect(f, cx - r * 0.42f, cy - r * 0.44f, r * 0.28f, r * 0.34f, r * 0.12f, w, a);
    fig_rrect(f, cx - r * 0.34f, cy - r * 0.18f, r * 0.20f, r * 0.46f, r * 0.08f, w, a);
    fig_rrect(f, cx - r * 0.34f, cy + r * 0.16f, r * 0.72f, r * 0.20f, r * 0.09f, w, a);
    fig_rrect(f, cx + r * 0.12f, cy + r * 0.10f, r * 0.32f, r * 0.30f, r * 0.12f, w, a);
}

const fig_app_t DIALER_APP = {
    .id = "dialer",
    .name = "Phone",
    .icon = FIG_ICON_SMARTPHONE,
    .draw_icon = dialer_draw_icon,
    .seed = 0x34A853,
    .on_open = on_open,
    .tile = &DIALER_TILE,
};
