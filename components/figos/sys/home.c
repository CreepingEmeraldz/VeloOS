// The home: the root of the stack, a horizontal pager (design/round-shell/nav-model.md §3 and §6): [notifications | watch face | tile | tile …]. On the face a swipe right shows the notifications (left
// of it), a swipe left the tiles (Timer, Weather: one per app with a fig_tile_t, in the order apps register; a tile
// held 0.5 s lists the apps, and the one picked takes that page: its tile, or its icon when it has none); swipe up,
// on the face or any tile: the app list; swipe down on the face: quick settings. The pager follows the finger with rubber-banding past its ends and settles
// on spring (1, 400); a fling over 600 px/s goes one page. The page indicator shows at 6 o'clock while paging and for
// 0.6 s after (the face's bottom arc fades out under it). Home from another page zooms the face in (1.08 → 1, the home
// motion's zoom); home on the face nudges it (0.94 → 1).
//
// The notifications list (Wear's notification cards: the app's icon and name, the time, the title, the text) is a
// TransformingLazyColumn with "Clear all" as its EdgeButton at the end; a tap opens the app (Wear OS push), or the whole
// text of a phone's; a swipe right on a card dismisses it (left is the face); empty: a bell and "No notifications". A notification arriving
// while the list shows keeps the card you're looking at where it is (the new one goes above it). The face shows a
// tertiary dot at 9 o'clock while some are unread.
#include "sem.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "fig_os.h"
#include "curved_text.h"
#include "esp_heap_caps.h"
#include "fig_home.h"
#include "fig_notify.h"
#include "figos.h"
#include "fig_list.h"
#include "fig_store_int.h"
#include "net.h"
#include "settings.h"
#include "shapes.h"
#include "store.h"
#include "widgets.h"

#define C 233.0f
#define W ((float)FIG_REF_W)   // (the 466 reference space: fig_gfx.h)
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

extern const fig_screen_t FIG_SCREEN_FACE;

// ----- the pager's state -----

#define EDGE_S 112.0f                 // EdgeButton Small (56 dp): "Clear all", the tiles' buttons

static struct {
    fig_spring_t pos;                     // the page, fractional while it moves
    int page;                         // where it goes
    bool dragging;
    float d0;                         // the page where a drag began
    float pindT;                      // s since the pager last moved (the indicator stays 0.6 s)
    fig_spring_t pindA;                   // the page indicator's alpha
    fig_spring_t zoom, bounce;            // home from another page (0 → 1), home on the face (0.94 → 1)
    float downX, downY;               // where the finger went down (a card's swipe)
    int pressed;                      // 1: the page's EdgeButton
    // a notification card swiped right
    int swipe;                        // its list item (−1: none)
    uint32_t swipeId;
    float swipeDx;
    bool swipeDrag, swipeGo;
    fig_spring_t swipeX;
    double backAt;                    // after Clear all: back to the face then (s, fig_now)
    double holdT;                     // a finger went down on a tile then (0: none, or it moved): the long press
    bool held;                        // the long press fired: its lift is no tap
} P = { .page = FIG_PAGE_FACE, .swipe = -1 };
static bool inited;

#define TILE_SLOTS 8                  // the pages whose app the user may choose; later ones keep their own
#define TILE_ORDER_MAX 16
#define TILES_NS "figos.tiles"
typedef struct {
    char slot[TILE_SLOTS][FIG_APP_ID_MAX + 1]; // settings "tile.N", the app chosen for page N ("": its own)
    char order[TILE_ORDER_MAX][FIG_APP_ID_MAX + 1]; // custom tile order (FSTORE "figos.tiles"/"order")
    int order_n;
    char off[128];                             // comma-separated disabled tile app IDs (FSTORE "figos.tiles"/"off")
    int editSlot;                              // slot index edited in TILE_EDIT / TILE_APP (saves 4 B .bss)
    int editPressed;                           // 1:< 2:Hide 3:> 4:+Add 5:Done
} tiles_cfg_t;
static tiles_cfg_t *TC;                        // PSRAM (same 4 B .bss as before)

static bool tile_enabled(const char *id)
{
    if (!id || !id[0] || !TC || !TC->off[0]) return true;
    size_t len = strlen(id);
    const char *p = TC->off;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t tl = c ? (size_t)(c - p) : strlen(p);
        if (tl == len && !memcmp(p, id, len)) return false;
        if (!c) break;
        p = c + 1;
    }
    return true;
}

static void tiles_save_off(void)
{
    struct fstore *st = fig__store();
    if (!st || !TC) return;
    fstore_op_t op = { TC->off[0] ? FSTORE_PUT : FSTORE_DEL, "off", TC->off, (uint32_t)strlen(TC->off) };
    fstore_commit(st, TILES_NS, 4096, &op, 1);
}

static void tiles_save_order(void)
{
    struct fstore *st = fig__store();
    if (!st || !TC) return;
    char buf[192];
    size_t o = 0;
    buf[0] = 0;
    for (int i = 0; i < TC->order_n; i++) {
        size_t len = strlen(TC->order[i]);
        if (!len || o + len + 2 >= sizeof buf) continue;
        if (o > 0) buf[o++] = ',';
        memcpy(buf + o, TC->order[i], len);
        o += len;
        buf[o] = 0;
    }
    fstore_op_t op = { buf[0] ? FSTORE_PUT : FSTORE_DEL, "order", buf, (uint32_t)o };
    fstore_commit(st, TILES_NS, 4096, &op, 1);
}

static int tiles_collect(const fig_app_t **out, int max_n, bool visible_only)
{
    int n = 0;
    if (TC && TC->order_n > 0) {
        for (int k = 0; k < TC->order_n && n < max_n; k++) {
            const char *id = TC->order[k];
            if (!id[0]) continue;
            for (int i = 0; i < fig_app_count(); i++) {
                const fig_app_t *a = fig_app_at(i);
                if (!a->tile || !a->tile->draw || strcmp(a->id, id)) continue;
                if (visible_only && !tile_enabled(a->id)) break;
                bool dup = false;
                for (int j = 0; j < n; j++) if (out[j] == a) { dup = true; break; }
                if (!dup) out[n++] = a;
                break;
            }
        }
    }
    for (int i = 0; i < fig_app_count() && n < max_n; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a->tile || !a->tile->draw) continue;
        if (visible_only && !tile_enabled(a->id)) continue;
        bool dup = false;
        for (int j = 0; j < n; j++) if (out[j] == a) { dup = true; break; }
        if (!dup) out[n++] = a;
    }
    return n;
}

static int ntiles(void)
{
    const fig_app_t *list[TILE_ORDER_MAX];
    return tiles_collect(list, TILE_ORDER_MAX, true);
}

static void tiles_normalize(void)
{
    if (!TC) return;
    // 1. Deduplicate TC->order[] and drop unknown/non-tile IDs
    char norm[TILE_ORDER_MAX][FIG_APP_ID_MAX + 1];
    int nn = 0;
    for (int k = 0; k < TC->order_n && nn < TILE_ORDER_MAX; k++) {
        const char *id = TC->order[k];
        if (!id[0]) continue;
        bool valid = false;
        for (int i = 0; i < fig_app_count(); i++) {
            const fig_app_t *a = fig_app_at(i);
            if (a->tile && a->tile->draw && !strcmp(a->id, id)) { valid = true; break; }
        }
        if (!valid) continue;
        bool dup = false;
        for (int j = 0; j < nn; j++) if (!strcmp(norm[j], id)) { dup = true; break; }
        if (!dup) snprintf(norm[nn++], sizeof norm[0], "%s", id);
    }
    // Append any newly registered tile apps exactly once
    for (int i = 0; i < fig_app_count() && nn < TILE_ORDER_MAX; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a->tile || !a->tile->draw) continue;
        bool dup = false;
        for (int j = 0; j < nn; j++) if (!strcmp(norm[j], a->id)) { dup = true; break; }
        if (!dup) snprintf(norm[nn++], sizeof norm[0], "%s", a->id);
    }
    TC->order_n = nn;
    memcpy(TC->order, norm, (size_t)nn * sizeof norm[0]);

    // 2. Deduplicate TC->off and drop unknown IDs; never leave 0 visible tiles
    char off_clean[128];
    off_clean[0] = 0;
    size_t o = 0;
    int off_n = 0;
    const char *p = TC->off;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t tl = c ? (size_t)(c - p) : strlen(p);
        if (tl > 0 && tl <= FIG_APP_ID_MAX) {
            char id[FIG_APP_ID_MAX + 1];
            memcpy(id, p, tl);
            id[tl] = 0;
            bool valid = false;
            for (int i = 0; i < nn; i++) if (!strcmp(TC->order[i], id)) { valid = true; break; }
            bool dup = false;
            if (valid && off_clean[0]) {
                const char *q = off_clean;
                while (*q) {
                    const char *qc = strchr(q, ',');
                    size_t ql = qc ? (size_t)(qc - q) : strlen(q);
                    if (ql == tl && !memcmp(q, id, tl)) { dup = true; break; }
                    if (!qc) break;
                    q = qc + 1;
                }
            }
            if (valid && !dup && off_n < nn - 1 && o + tl + 2 < sizeof off_clean) {
                if (o > 0) off_clean[o++] = ',';
                memcpy(off_clean + o, id, tl);
                o += tl;
                off_clean[o] = 0;
                off_n++;
            }
        }
        if (!c) break;
        p = c + 1;
    }
    memcpy(TC->off, off_clean, sizeof TC->off);
}

static bool tile_toggle(const char *id)
{
    if (!TC || !id || !id[0]) return false;
    tiles_normalize();
    bool was_on = tile_enabled(id);
    if (was_on && ntiles() <= 1) return false;   // never allow 0 visible tiles
    char next[128];
    next[0] = 0;
    size_t len = strlen(id), o = 0;
    bool was_off = false;
    const char *p = TC->off;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t tl = c ? (size_t)(c - p) : strlen(p);
        if (tl == len && !memcmp(p, id, len)) {
            was_off = true;
        } else if (tl > 0 && o + tl + 2 < sizeof next) {
            if (o > 0) next[o++] = ',';
            memcpy(next + o, p, tl);
            o += tl;
            next[o] = 0;
        }
        if (!c) break;
        p = c + 1;
    }
    if (!was_off && o + len + 2 < sizeof next) {
        if (o > 0) next[o++] = ',';
        memcpy(next + o, id, len);
        o += len;
        next[o] = 0;
    }
    memcpy(TC->off, next, sizeof TC->off);
    tiles_normalize();
    tiles_save_off();
    return true;
}

static int tiles_move(const char *id, int dir)
{
    if (!TC || !id || !id[0] || (dir != -1 && dir != 1)) return -1;
    tiles_normalize();
    const fig_app_t *all[TILE_ORDER_MAX];
    int na = tiles_collect(all, TILE_ORDER_MAX, false);
    int cur = -1;
    for (int i = 0; i < na; i++) if (!strcmp(all[i]->id, id)) { cur = i; break; }
    if (cur < 0) return -1;
    int target = -1;
    for (int i = cur + dir; i >= 0 && i < na; i += dir) {
        if (tile_enabled(all[i]->id)) { target = i; break; }
    }
    if (target >= 0) {
        const fig_app_t *tmp = all[cur];
        all[cur] = all[target];
        all[target] = tmp;
        TC->order_n = na;
        for (int i = 0; i < na; i++) snprintf(TC->order[i], sizeof TC->order[i], "%s", all[i]->id);
        tiles_normalize();
        tiles_save_order();
    }
    const fig_app_t *vis[TILE_ORDER_MAX];
    int nv = tiles_collect(vis, TILE_ORDER_MAX, true);
    for (int i = 0; i < nv; i++) if (!strcmp(vis[i]->id, id)) return i;
    return 0;
}

static void tiles_load(void)
{
    if (!TC) TC = heap_caps_calloc(1, sizeof *TC, MALLOC_CAP_SPIRAM);
    if (!TC) return;
    TC->off[0] = 0;
    TC->order_n = 0;
    struct fstore *st = fig__store();
    if (st) {
        int n = fstore_get(st, TILES_NS, "off", TC->off, (int)sizeof TC->off - 1);
        if (n > 0) TC->off[n] = 0;
        else TC->off[0] = 0;
        char obuf[192];
        int on = fstore_get(st, TILES_NS, "order", obuf, (int)sizeof obuf - 1);
        if (on > 0) {
            obuf[on] = 0;
            const char *p = obuf;
            while (*p && TC->order_n < TILE_ORDER_MAX) {
                const char *c = strchr(p, ',');
                size_t tl = c ? (size_t)(c - p) : strlen(p);
                if (tl > 0 && tl <= FIG_APP_ID_MAX) {
                    memcpy(TC->order[TC->order_n], p, tl);
                    TC->order[TC->order_n][tl] = 0;
                    TC->order_n++;
                }
                if (!c) break;
                p = c + 1;
            }
        }
    }
    tiles_normalize();
}
static const fig_app_t *tile_app(int k)
{
    // Always serve from the single deduplicated canonical list (never legacy TC->slot overrides)
    const fig_app_t *list[TILE_ORDER_MAX];
    int n = tiles_collect(list, TILE_ORDER_MAX, true);
    return (k >= 0 && k < n) ? list[k] : NULL;
}
static int npages(void) { return 2 + ntiles(); }
int fig__home_tiles(void) { return ntiles(); }

static void init(void)
{
    if (inited) return;
    inited = true;
    tiles_load();
    fig_spring_init(&P.pos, FIG_PAGE_FACE, (fig_spring_spec_t){ 400, 1 }, 0.0005f);    // the face pager: spring (1, 400)
    fig_spring_init(&P.pindA, 0, (fig_spring_spec_t){ 400, 1 }, 0.002f);
    fig_spring_init(&P.zoom, 1, FIG_SPRING_WEAR_STANDARD_SLOW_SPATIAL, 0.0005f);     // the home motion's zoom (1, 260)
    fig_spring_init(&P.bounce, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.0005f);
    fig_spring_init(&P.swipeX, 0, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.3f);
    P.pindT = 9;
}

int fig__home_page(void) { init(); return (int)roundf(P.pos.value); }
bool fig__home_paging(void) { init(); return P.dragging || fig_spring_moving(&P.pos); }

static void go_page(int i, bool now)
{
    if (i < 0) i = 0;
    if (i > npages() - 1) i = npages() - 1;
    if (!now && i != P.page) P.pindT = 0;
    P.page = i;
    fig_spring_to(&P.pos, i);
    if (now) fig_spring_snap(&P.pos, i);
    if (i == FIG_PAGE_NOTES) fig_notes_seen();
}

void fig__home_reset(void)
{
    init();
    fig__face_leave();
    P.dragging = false; P.swipe = -1; P.swipeDrag = false; P.holdT = 0;
    go_page(FIG_PAGE_FACE, true);
    fig_spring_snap(&P.zoom, 1); fig_spring_snap(&P.bounce, 1);
    P.pindT = 9; fig_spring_snap(&P.pindA, 0);
}

void fig__home_press(void)
{
    init();
    if (fig__home_page() != FIG_PAGE_FACE || P.dragging) {
        fig__home_reset();
        fig_spring_snap(&P.zoom, 0); fig_spring_to(&P.zoom, 1);
        return;
    }
    fig_spring_snap(&P.bounce, 0.94f); fig_spring_to(&P.bounce, 1);
}

// ----- the watch face: face.c (the faces, their complications, the picker and the editor) -----

// ----- the notifications list -----

static fig_list_t *NL;                // PSRAM
static uint32_t *nid;                 // FIG_LIST_MAX: each item's notification id (0: the header or the spacer)
static uint32_t notesVer = (uint32_t)-1;

#define CARD_IN 28.0f                 // the card's side padding (14 dp)
#define CARD_TW (FIG_ROW_W - 2 * CARD_IN)   // its text's width

static float card_height(const fig_note_t *n)
{
    const fig_text_layer_t *ti = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, n->title, CARD_TW, 2, FIG_TEXT_LEFT);
    const fig_text_layer_t *tx = n->text[0] ? fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, FIG_TEXT_LEFT) : NULL;
    return 24 + 36 + 8 + (ti ? ti->box_h : 34) + (tx ? 4 + tx->box_h : 0) + 24;
}

static void app_icon(const fig_app_t *app, const fig_xf_t *f, float a, float cx, float cy, float size)
{
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    fig_app_icon(f, a, app, cx, cy, size);
    fig__set_theme(NULL);
}

static void note_item(fig_list_t *L, int i, const fig_xf_t *f0, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f0, a, "Notifications", w / 2, 32); return; }
    int k = fig_note_find(nid[i]);
    const fig_note_t *n = fig_note_at(k);
    if (!n) return;
    fig_xf_t g = *f0;
    if (i == P.swipe) {                                          // swiped right: it follows the finger and fades
        float dx = P.swipeDrag ? P.swipeDx : P.swipeX.value;
        g = fig_xf_in(f0, (fig_xf_t){ 1, dx, 0 });
        a *= clamp01(1 - fabsf(dx) / W);
    }
    const fig_xf_t *f = &g;
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    // the header row: the app's icon and name, the time on the right
    app_icon(n->app, f, a, CARD_IN + 18, 24 + 18, 36);
    char when[16];
    fig_note_when(n, when, sizeof when);
    const fig_text_layer_t *wl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, when, 0, 1, FIG_TEXT_LEFT);
    float ww = wl ? wl->box_w : 0;
    if (wl) fig_layer(wl, f, w - CARD_IN - ww, 24 + 18 - wl->box_h / 2, th->onSurfaceVariant, a);
    const fig_text_layer_t *an = fig_text_layer(&FIG_TYPE_TITLE_SMALL, n->app ? n->app->name : "System", w - 2 * CARD_IN - 46 - ww - 12, 1, FIG_TEXT_LEFT);
    if (an) fig_layer(an, f, CARD_IN + 46, 24 + 18 - an->box_h / 2, th->onSurface, a);
    // the title and the text
    float y = 24 + 36 + 8;
    const fig_text_layer_t *ti = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, n->title, CARD_TW, 2, FIG_TEXT_LEFT);
    if (ti) { fig_layer(ti, f, CARD_IN, y, th->onSurface, a); y += ti->box_h + 4; }
    if (n->text[0]) fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, FIG_TEXT_LEFT), f, CARD_IN, y, th->onSurfaceVariant, a);
}

/// Lays the list out again from the kept notifications. keep: the card at the anchor stays where it is (a new one
/// above it doesn't push it down), else from the top.
static void notes_build(bool keep)
{
    if (!NL) NL = fig_list_alloc();
    if (!nid) nid = heap_caps_calloc(FIG_LIST_MAX, sizeof *nid, MALLOC_CAP_SPIRAM);
    if (!NL || !nid) return;
    // what to keep: the card at the anchor (or, with the header there, the first card under it) and its slot's edge
    uint32_t keepId = 0; float edge = 0; bool up = false;
    if (keep && NL->n > 1) {
        int an = NL->sl.anchor;
        edge = NL->sl.anchor_edge; up = NL->sl.anchor_up;
        if (an == 0 && !up) { an = 1; edge += NL->h[0] + NL->sl.spacing; }
        if (an >= 1 && an < NL->n) keepId = nid[an];
    }
    int n = fig_notes_count();
    NL->n = 0;
    nid[0] = 0; NL->h[0] = FIG_LIST_HEADER_H; NL->w[0] = FIG_LIST_HEADER_W; NL->r0[0] = 0; NL->n = 1;
    for (int i = 0; i < n && NL->n < FIG_LIST_MAX - 1; i++) {
        const fig_note_t *no = fig_note_at(i);
        int it = NL->n++;
        nid[it] = no->id; NL->h[it] = (int16_t)card_height(no); NL->w[it] = FIG_ROW_W; NL->r0[it] = FIG_RADIUS_L;
    }
    fig_list_footer(NL, -1, "Clear all", true);                 // the list's action: its footer (EdgeButton)
    NL->draw = note_item;
    fig_list_reset(NL, FIG_LIST_PAD_TOP, 0, false);
    if (keepId) {
        int at = -1;
        for (int i = 1; i < NL->n; i++) if (nid[i] == keepId) at = i;
        if (at > 0) { NL->sl.anchor = at; NL->sl.anchor_edge = edge; NL->sl.anchor_up = up; sl_scroll_by(&NL->sl, 0); }
    }
    sl_layout(&NL->sl);
    notesVer = fig_notes_version();
    P.swipe = -1;
}

static void notes_step(float dt, bool showing)
{
    if (fig_notes_version() != notesVer) notes_build(showing && fig__home_page() == FIG_PAGE_NOTES);
    if (!NL) return;
    if (P.swipe >= 0 && (!fig_notes_count() || fig_note_find(P.swipeId) < 0)) {
        P.swipe = -1; P.swipeDrag = false; P.swipeGo = false; P.swipeDx = 0;
    }
    // a swiped card: off to the right, then it's dismissed (the list closes up)
    if (P.swipe >= 0 && !P.swipeDrag) {
        fig_spring_step(&P.swipeX, dt);
        if (!fig_spring_moving(&P.swipeX)) {
            if (P.swipeGo) { int k = fig_note_find(P.swipeId); P.swipe = -1; fig_note_dismiss(k); notes_build(true); }
            else P.swipe = -1;
        }
    }
    fig_list_step(NL, dt);
}

static void notes_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!fig_notes_count() || !NL) {
        fig_icon(f, FIG_ICON_NOTIFICATIONS, C, 198, 56, th->onSurfaceVariant, a);
        fig_text_c(&FIG_TYPE_BODY_LARGE, "No notifications", f, C, 242, th->onSurfaceVariant, a);
        return;
    }
    fig_list_draw(NL, f, a);
}

static void notes_tap(float x, float y)
{
    if (!fig_notes_count() || !NL) return;
    int i = fig_list_hit(NL, x, y);
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        fig_notes_clear();
        P.backAt = fig_now() + 0.4;                              // the empty state shows, then the face by itself
        return;
    }
    if (i < 1 || i >= NL->n) return;
    int k = fig_note_find(nid[i]);
    if (k < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_note_open(k);                                            // its app (pushed over the home), and it's gone; or its whole text
}

// ----- tiles: the Wear tile's primary layout (title slot, main slot, EdgeButton) -----

static const char *tile_button(const fig_app_t *app, int *icon)
{
    *icon = -1;
    return app->tile && app->tile->button ? app->tile->button(icon) : NULL;
}

static void tile_draw(int k, const fig_xf_t *f, float a)
{
    const fig_app_t *app = tile_app(k);
    if (!app) return;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    if (app->tile) {
        FIG_SEM({ char nm[40]; snprintf(nm, sizeof nm, "the tile of %s", app->id); host_sem_box_push(nm, FIG_X(f, 0), FIG_Y(f, 110), FIG_X(f, FIG_REF_W), FIG_Y(f, 340)); });
        app->tile->draw(f, a);
        FIG_SEM(host_sem_box_pop());
    } else app_icon(app, f, a, C, 225, 160);                    // an app with no tile, chosen for the page: its icon (a tap opens it)
    // the title slot: the app's icon (40 px) and the title, centred under TimeText
    const char *title = app->tile && app->tile->title ? app->tile->title : app->name;
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, title, 0, 1, FIG_TEXT_LEFT);
    float tw = tl ? tl->box_w : 0, x0 = C - (40 + 10 + tw) / 2;
    app_icon(app, f, a, x0 + 20, 78, 40);
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    if (tl) fig_layer(tl, f, x0 + 50, 78 - tl->box_h / 2, th->onSurface, a);
    int icon;
    const char *label = tile_button(app, &icon);
    if (label) fig_edge_button(f, a, EDGE_S, icon, label, false, P.pressed == 1);
    fig__set_theme(NULL);
}

static void tile_tap(int k, float x, float y)
{
    const fig_app_t *app = tile_app(k);
    if (!app) return;
    int icon;
    const char *label = tile_button(app, &icon);
    // the app's handlers make their own click; the OS's defaults (its on_open) make one here
    if (label && fig_edge_button_hit(EDGE_S, x, y)) {
        if (app->tile->on_button) app->tile->on_button();
        else if (app->on_open) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, FIG_REF_H - EDGE_S / 2, 56); app->on_open(); }
        return;
    }
    if (app->tile && app->tile->tap) app->tile->tap(x, y);
    else if (app->on_open) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(C, C, 120); app->on_open(); }
}

// ----- a tile's app: a tile held lists the apps the launcher lists; the one picked takes that page (settings "tile.N") -----

static fig_list_t *TL;                // PSRAM

static const fig_app_t *pick_app(int row)
{
    for (int i = 0; i < fig_app_count(); i++) if (fig_app_at(i)->on_open && --row == 0) return fig_app_at(i);
    return NULL;
}
static void pick_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx) { app_icon(ctx, f, a, cx, cy, size); }
static fig_button_t pick_row(const fig_app_t *app)
{
    bool cur = app && TC && app == tile_app(TC->editSlot);
    return (fig_button_t){ .icon = -1, .draw_avatar = pick_avatar, .ctx = (void *)app, .label = app ? app->name : "Timer",
                           .kind = cur ? FIG_BTN_TONAL : FIG_BTN_CONTAINER, .trailing = cur ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
}
static void pick_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, "Tile", w / 2, 32); return; }
    const fig_app_t *app = pick_app(i);
    if (!app) return;
    fig_button_t b = pick_row(app);
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void pick_enter(void)
{
    if (!TL) TL = fig_list_alloc();
    if (!TL) return;
    fig_button_t b = pick_row(NULL);
    TL->n = 1; TL->h[0] = FIG_LIST_HEADER_H; TL->w[0] = FIG_LIST_HEADER_W; TL->r0[0] = 0;
    for (int i = 0; i < fig_app_count() && TL->n < FIG_LIST_MAX; i++) {
        if (!fig_app_at(i)->on_open) continue;
        TL->h[TL->n] = (int16_t)fig_button_height(&b, FIG_ROW_W); TL->w[TL->n] = FIG_ROW_W; TL->r0[TL->n] = FIG_RADIUS_L; TL->n++;
    }
    TL->draw = pick_item;
    fig_list_reset(TL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void pick_step(float dt) { if (TL) fig_list_step(TL, dt); }
static void pick_draw(const fig_xf_t *f, float a) { if (TL) fig_list_draw(TL, f, a); }
static void pick_press(float x, float y, bool down) { if (TL) { fig_list_press(TL, x, y, down); if (TL->pressed == 0) TL->pressed = -1; } }
static void pick_tap(float x, float y)
{
    int i = TL ? fig_list_hit(TL, x, y) : -1;
    const fig_app_t *app = i >= 1 ? pick_app(i) : NULL;
    if (!app) return;
    char key[16];
    snprintf(key, sizeof key, "tile.%d", TC ? TC->editSlot : 0);
    fig_sfx(FIG_SFX_CLICK);
    settings_set(key, app->id);
    tiles_load();
    fig_nav_back();
}
static bool pick_drag(int phase, int axis, float dx, float dy, float v) { return TL ? fig_list_drag(TL, phase, axis, dy) : false; }
static const fig_screen_t TILE_APP = { .name = "tile app", .time = true, .enter = pick_enter, .step = pick_step, .draw = pick_draw,
                                       .press = pick_press, .tap = pick_tap, .drag = pick_drag };

// ----- Settings › Display › Tiles: enable or hide home live tiles (reuses TL and TC, 0 B .bss) -----
static const fig_app_t *mgr_app(int row)
{
    const fig_app_t *list[TILE_ORDER_MAX];
    int n = tiles_collect(list, TILE_ORDER_MAX, false);
    return (row >= 1 && row <= n) ? list[row - 1] : NULL;
}
static fig_button_t mgr_row(const fig_app_t *app)
{
    bool on = app && tile_enabled(app->id);
    return (fig_button_t){
        .icon = -1, .draw_avatar = pick_avatar, .ctx = (void *)app,
        .label = app ? app->name : "Tile",
        .kind = on ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
        .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF,
    };
}
static void mgr_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Tiles", w / 2, 32); return; }
    const fig_app_t *app = mgr_app(i);
    if (!app) return;
    fig_button_t b = mgr_row(app);
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void mgr_enter(void)
{
    init();
    if (!TL) TL = fig_list_alloc();
    if (!TL) return;
    fig_button_t b = mgr_row(NULL);
    TL->n = 1; TL->h[0] = FIG_LIST_HEADER_H; TL->w[0] = FIG_LIST_HEADER_W; TL->r0[0] = 0;
    for (int i = 0; i < fig_app_count() && TL->n < FIG_LIST_MAX; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a->tile || !a->tile->draw) continue;
        TL->h[TL->n] = (int16_t)fig_button_height(&b, FIG_ROW_W);
        TL->w[TL->n] = FIG_ROW_W;
        TL->r0[TL->n] = FIG_RADIUS_L;
        TL->n++;
    }
    TL->draw = mgr_item;
    fig_list_reset(TL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void mgr_step(float dt) { if (TL) fig_list_step(TL, dt); }
static void mgr_draw(const fig_xf_t *f, float a) { if (TL) fig_list_draw(TL, f, a); }
static void mgr_press(float x, float y, bool down) { if (TL) { fig_list_press(TL, x, y, down); if (TL->pressed == 0) TL->pressed = -1; } }
static void mgr_tap(float x, float y)
{
    int i = TL ? fig_list_hit(TL, x, y) : -1;
    const fig_app_t *app = i >= 1 ? mgr_app(i) : NULL;
    if (!app) return;
    if (!tile_toggle(app->id)) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_sfx(FIG_SFX_CLICK);
    if (fig__home_page() > npages() - 1) go_page(npages() - 1, true);
}
static bool mgr_drag(int phase, int axis, float dx, float dy, float v) { return TL ? fig_list_drag(TL, phase, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_TILES = { .name = "tiles", .time = true, .enter = mgr_enter, .step = mgr_step, .draw = mgr_draw,
                                        .press = mgr_press, .tap = mgr_tap, .drag = mgr_drag };

// ----- Wear OS Long-Press Tile Edit Mode (PSRAM TC only, 0 B .bss) -----
static int edit_hit(float x, float y)
{
    if (y >= 236 && y <= 296) {
        if (x >= 56 && x <= 160) return 1;   // <
        if (x >= 172 && x <= 294) return 2;  // Hide
        if (x >= 306 && x <= 410) return 3;  // >
    }
    if (y >= 310 && y <= 366) {
        if (x >= 86 && x <= 224) return 4;   // + Add
        if (x >= 242 && x <= 380) return 5;  // Done
    }
    return 0;
}
static void edit_enter(void)
{
    init();
    if (!TC) return;
    int nt = ntiles();
    if (TC->editSlot >= nt) TC->editSlot = nt > 0 ? nt - 1 : 0;
    if (TC->editSlot < 0) TC->editSlot = 0;
    TC->editPressed = 0;
}
static void edit_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    int nt = ntiles();
    if (!TC || nt <= 0) return;
    if (TC->editSlot >= nt) TC->editSlot = nt - 1;
    const fig_app_t *app = tile_app(TC->editSlot);
    if (!app) return;
    const char *title = app->tile && app->tile->title ? app->tile->title : app->name;

    // Framed Wear OS card preview
    fig_rrect(f, 71.0f, 82.0f, 324.0f, 140.0f, 30.0f, th->outlineVariant, a);
    fig_rrect(f, 73.0f, 84.0f, 320.0f, 136.0f, 28.0f, th->surfaceContainer, a);
    app_icon(app, f, a, C, 126.0f, 52.0f);
    fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, title, f, C, 172.0f, th->onSurface, a);
    char pos[24];
    snprintf(pos, sizeof pos, "%d / %d", TC->editSlot + 1, nt);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, pos, f, C, 202.0f, th->onSurfaceVariant, a);

    // Row 1: < | Hide | >
    bool can_l = TC->editSlot > 0, can_r = TC->editSlot < nt - 1, can_h = nt > 1;
    int pr = TC->editPressed;
    fig_rrect(f, 56.0f, 236.0f, 104.0f, 60.0f, 30.0f, can_l ? (pr == 1 ? th->primaryContainer : th->surfaceContainerHigh) : th->surfaceContainer, a * (can_l ? 1.0f : 0.45f));
    fig_text_mid(&FIG_TYPE_TITLE_LARGE, "<", f, 108.0f, 266.0f, can_l ? th->onSurface : th->outline, a * (can_l ? 1.0f : 0.5f));

    fig_rrect(f, 172.0f, 236.0f, 122.0f, 60.0f, 30.0f, can_h ? (pr == 2 ? th->errorContainer : th->surfaceContainerHigh) : th->surfaceContainer, a * (can_h ? 1.0f : 0.45f));
    fig_text_mid(&FIG_TYPE_LABEL_LARGE, "Hide", f, 233.0f, 266.0f, can_h ? th->onSurface : th->outline, a * (can_h ? 1.0f : 0.5f));

    fig_rrect(f, 306.0f, 236.0f, 104.0f, 60.0f, 30.0f, can_r ? (pr == 3 ? th->primaryContainer : th->surfaceContainerHigh) : th->surfaceContainer, a * (can_r ? 1.0f : 0.45f));
    fig_text_mid(&FIG_TYPE_TITLE_LARGE, ">", f, 358.0f, 266.0f, can_r ? th->onSurface : th->outline, a * (can_r ? 1.0f : 0.5f));

    // Row 2: + Add | Done
    fig_rrect(f, 86.0f, 310.0f, 138.0f, 56.0f, 28.0f, pr == 4 ? th->surfaceContainer : th->surfaceContainerHigh, a);
    fig_text_mid(&FIG_TYPE_LABEL_LARGE, "+ Add", f, 155.0f, 338.0f, th->onSurface, a);

    fig_rrect(f, 242.0f, 310.0f, 138.0f, 56.0f, 28.0f, th->primaryContainer, a);
    fig_text_mid(&FIG_TYPE_LABEL_LARGE, "Done", f, 311.0f, 338.0f, th->onPrimaryContainer, a);
}
static void edit_press(float x, float y, bool down)
{
    if (!TC) return;
    TC->editPressed = down ? edit_hit(x, y) : 0;
}
static void edit_tap(float x, float y)
{
    if (!TC) return;
    int nt = ntiles();
    const fig_app_t *app = tile_app(TC->editSlot);
    int hit = edit_hit(x, y);
    if (hit == 1 && app && TC->editSlot > 0) {
        int next = tiles_move(app->id, -1);
        if (next >= 0) { TC->editSlot = next; go_page(2 + TC->editSlot, true); }
        fig_sfx(FIG_SFX_CLICK);
    } else if (hit == 3 && app && TC->editSlot < nt - 1) {
        int next = tiles_move(app->id, +1);
        if (next >= 0) { TC->editSlot = next; go_page(2 + TC->editSlot, true); }
        fig_sfx(FIG_SFX_CLICK);
    } else if (hit == 2 && app) {
        if (tile_toggle(app->id)) {
            int rem = ntiles();
            if (TC->editSlot >= rem) TC->editSlot = rem > 0 ? rem - 1 : 0;
            go_page(2 + TC->editSlot, true);
            fig_sfx(FIG_SFX_CLICK);
        } else {
            fig_sfx(FIG_SFX_FAILURE);
        }
    } else if (hit == 4) {
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&FIG_SCREEN_TILES, FIG_ENTER_PUSH);
    } else if (hit == 5) {
        go_page(2 + TC->editSlot, true);
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_back();
    }
}
static bool edit_top_press(void)
{
    if (TC) go_page(2 + TC->editSlot, true);
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
    return true;
}
static const fig_screen_t TILE_EDIT = {
    .name = "tile edit", .time = true, .enter = edit_enter, .draw = edit_draw,
    .press = edit_press, .tap = edit_tap, .top_press = edit_top_press,
};

// ----- the screen -----

static bool page_has_time(int i) { return i != FIG_PAGE_FACE; }

static float home_time_alpha(void)
{
    float p = P.pos.value;
    int r = (int)roundf(p);
    float d = fabsf(p - r);
    return page_has_time(r) ? clamp01(1 - d * 4) : 0;
}

static void home_enter(void)
{
    init();
    P.dragging = false; P.swipe = -1; P.swipeDrag = false; P.swipeGo = false;
    P.swipeDx = 0; P.holdT = 0; P.held = false; P.pressed = 0;
}

static void home_step(float dt)
{
    init();
    bool moving = fig_spring_step(&P.pos, dt) || P.dragging;
    if (moving) P.pindT = 0; else P.pindT += dt;
    fig_spring_to(&P.pindA, P.dragging || moving || P.pindT < 0.6f ? 1 : 0);
    fig_spring_step(&P.pindA, dt);
    fig_spring_step(&P.zoom, dt);
    fig_spring_step(&P.bounce, dt);
    int pg = fig__home_page();
    if (pg > npages() - 1) go_page(npages() - 1, true);
    if (P.holdT > 0 && fig_now() - P.holdT >= 0.6) {            // a tile held (~600 ms): Wear OS Tile Edit Mode
        P.holdT = 0; P.held = true;
        if (TC) TC->editSlot = pg - 2;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&TILE_EDIT, FIG_ENTER_PUSH);
    }
    fig__face_step(dt, fig_nav_top() == &FIG_SCREEN_FACE && !fig_nav_moving() && pg == FIG_PAGE_FACE && !moving);
    bool notesVisible = fabsf(P.pos.value - FIG_PAGE_NOTES) < 1;
    notes_step(dt, notesVisible);
    if (pg == FIG_PAGE_NOTES && !moving) fig_notes_seen();
    if (pg != FIG_PAGE_NOTES || !fig_notes_count()) fig_nav_scroll_away(0);   // only the list scrolls TimeText away
    if (P.backAt > 0 && fig_now() >= P.backAt) {
        P.backAt = 0;
        if (fig_nav_depth() == 1 && fig__home_page() == FIG_PAGE_NOTES && !fig_notes_count()) go_page(FIG_PAGE_FACE, false);
    }
}

static void draw_page(int i, const fig_xf_t *f, float a, float arcA)
{
    (void)arcA;
    if (i == FIG_PAGE_NOTES) notes_draw(f, a);
    else if (i == FIG_PAGE_FACE) fig__face_draw(f, a);
    else tile_draw(i - 2, f, a);
}

static void home_draw(const fig_xf_t *f, float a)
{
    float p = P.pos.value, ind = clamp01(P.pindA.value);
    int n = npages();
    for (int i = 0; i < n; i++) {
        float d = i - p;
        if (fabsf(d) >= 1) continue;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, d * W, 0 });
        float pa = a;
        if (i == FIG_PAGE_FACE && (fig_spring_moving(&P.zoom) || fig_spring_moving(&P.bounce) || P.zoom.value < 1)) {
            // home: the face zooms in from 1.08 and comes up from black; on the face, the nudge
            float z = clamp01(P.zoom.value);
            g = fig_xf_in(&g, (fig_xf_t){ P.bounce.value * (1.08f - 0.08f * z), 0, 0 });
            pa *= clamp01(z * 1.4f);
        }
        draw_page(i, &g, pa, 1 - ind);
    }
    if (ind > 0.004f) fig_page_indicator(f, a * ind, n, p);
}

static void home_press(float x, float y, bool down)
{
    if (down) { P.downX = x; P.downY = y; P.held = false; }
    int pg = fig__home_page();
    P.pressed = 0; P.holdT = 0;
    if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) {
        fig_list_press(NL, x, y, down);
        if (NL->pressed == 0) NL->pressed = -1;
    } else if (pg == FIG_PAGE_FACE && !fig__home_paging()) {
        fig__face_press(x, y, down);
    } else if (pg >= 2 && down) {
        const fig_app_t *app = tile_app(pg - 2);
        int icon;
        if (app && tile_button(app, &icon) && fig_edge_button_hit(EDGE_S, x, y)) P.pressed = 1;
        else if (pg - 2 < TILE_SLOTS && !fig__home_paging()) P.holdT = fig_now();   // (not on its button: that's a press)
    }
}

static void home_tap(float x, float y)
{
    if (P.held) { P.held = false; return; }                     // the long press's own lift
    if (fig__home_paging()) return;
    int pg = fig__home_page();
    if (pg == FIG_PAGE_NOTES) notes_tap(x, y);
    else if (pg == FIG_PAGE_FACE) fig__face_tap(x, y);
    else tile_tap(pg - 2, x, y);
}

static float rubber(float over) { return 0.12f * (1 - expf(-over / 0.12f)); }

static bool home_drag(int phase, int axis, float dx, float dy, float v)
{
    int pg = fig__home_page();
    if (pg == FIG_PAGE_FACE && fig__face_editing()) return fig__face_drag(phase, axis, dx, dy, v);   // the picker, the editor
    if (phase == FIG_DRAG_BEGIN) {
        if (pg == FIG_PAGE_FACE) fig__face_press(0, 0, false);  // a drag is no long press
        P.pressed = 0; P.holdT = 0;
        if (axis == 0) {
            // on the notifications, a swipe right on a card dismisses it (there is no page left of them)
            if (pg == FIG_PAGE_NOTES && dx > 0 && !P.dragging && NL && fig_notes_count() && P.swipe < 0) {
                int i = fig_list_hit(NL, P.downX, P.downY);
                if (i >= 1 && i < NL->n) {
                    P.swipe = i; P.swipeId = nid[i]; P.swipeDrag = true; P.swipeDx = dx; P.swipeGo = false;
                    return true;
                }
            }
            P.dragging = true; P.d0 = P.pos.value; P.backAt = 0;
            fig_spring_snap(&P.pos, P.pos.value);
            return true;
        }
        if (pg == FIG_PAGE_FACE) {
            if (dy > 0) fig_nav_grab(FIG_GRAB_SHEET, &FIG_SCREEN_QS, C, 0);
            else fig_nav_grab(FIG_GRAB_RISE, &FIG_SCREEN_LAUNCHER, C, FIG_REF_H);
            return false;
        }
        if (pg >= 2 && dy < 0) {   // on a tile too: up is the app list from every page but the notifications
            fig_nav_grab(FIG_GRAB_RISE, &FIG_SCREEN_LAUNCHER, C, FIG_REF_H);
            return false;
        }
        if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) return fig_list_drag(NL, phase, axis, dy);
        return false;
    }
    if (P.swipeDrag) {
        P.swipeDx = dx > 0 ? dx : 0;
        if (phase == FIG_DRAG_END) {
            P.swipeDrag = false;
            P.swipeGo = P.swipeDx > 92 || v > 450;
            fig_spring_init(&P.swipeX, P.swipeDx, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.3f);
            P.swipeX.velocity = v;
            fig_spring_to(&P.swipeX, P.swipeGo ? W : 0);
            if (P.swipeGo) fig_sfx(FIG_SFX_CLICK);
        }
        return true;
    }
    if (P.dragging) {
        float last = npages() - 1, q = P.d0 - dx / W;
        if (q < 0) q = -rubber(-q);
        if (q > last) q = last + rubber(q - last);
        if (phase == FIG_DRAG_MOVE) { fig_spring_snap(&P.pos, q); return true; }
        P.dragging = false;
        int from = (int)roundf(P.d0), target = (int)roundf(q);
        if (fabsf(v) > 600) target = v < 0 ? (int)floorf(q) + 1 : (int)ceilf(q) - 1;
        if (target < from - 1) target = from - 1;
        if (target > from + 1) target = from + 1;
        P.pos.velocity = -v / W;
        go_page(target, false);
        P.pos.resting = false;
        return true;
    }
    if (pg == FIG_PAGE_NOTES && NL && fig_notes_count()) return fig_list_drag(NL, phase, axis, dy);
    return false;
}

/// The knob on the home (as a Galaxy Watch's bezel): clockwise pages right, face → tiles one a detent; anticlockwise
/// pages left, to the notifications. On the notifications it moves through the cards, the newest at the top: clockwise
/// up toward them and, from the top, back to the face; anticlockwise down to older ones. The picker and the editor:
/// their own lists.
static bool home_rotary(int d)
{
    extern void fig__rotary_pass(void);
    if (fig__face_editing()) {
        int took = fig__face_rotary(d);                              // the editor's palettes
        if (took < 0) fig__rotary_pass();                            // the picker's or the editor's list
        return took > 0;
    }
    if (P.dragging) return true;
    int page = P.page;
    if (page == FIG_PAGE_NOTES && NL && NL->n > 0) {
        scaling_list_t *l = &NL->sl;
        if (d < 0 && !l->at_bottom) { sl_step_items(l, -d); NL->idle = 0; return true; }
        if (d > 0 && !l->at_top) { sl_step_items(l, -d); NL->idle = 0; return true; }
        if (d < 0) return false;                             // the oldest: a bump
    }
    if (page >= 2) {
        const fig_app_t *ta = tile_app(page - 2);
        if (ta && ta->tile && ta->tile->rotary && ta->tile->rotary(d)) return true;
    }
    int to = page + (d > 0 ? 1 : -1);
    if (to < 0 || to > npages() - 1) return false;
    go_page(to, false);
    fig_sfx(FIG_SFX_CLICK);
    { extern void fig__rotary_place(float v); fig__rotary_place(npages() > 1 ? to / (float)(npages() - 1) : 0); }
    return true;
}

/// The top button over the picker or the editor: puts it away (the face stays).
static bool home_top_press(void)
{
    if (!fig__face_editing()) return false;
    fig_sfx(FIG_SFX_CLICK);
    fig__face_leave();
    return true;
}

/// The face's ring (fig_face_ring) as the screen's moving part: the whole glass, so that os.c looks whether the rest is
/// still. The face draws it itself (face.c app_draws).
static void home_moving(const fig_xf_t *f, float a) { (void)f; (void)a; }
static bool home_moving_box(int b[4])
{
    int r;
    if (P.pos.value != FIG_PAGE_FACE || fig__home_paging() || fig_spring_moving(&P.zoom) || fig_spring_moving(&P.bounce) || P.zoom.value < 1 ||
        P.pindA.value > 0.004f || !gfx_ring_ok() || !fig__face_ring(&r, b)) return false;
    b[0] = b[1] = 0; b[2] = FIG_REF_W; b[3] = FIG_REF_H;
    return true;
}

const fig_screen_t FIG_SCREEN_FACE = { .name = "face", .time = true, .time_alpha = home_time_alpha, .enter = home_enter,
                                       .step = home_step, .draw = home_draw, .draw_moving = home_moving, .moving_box = home_moving_box,
                                       .press = home_press, .tap = home_tap,
                                       .drag = home_drag, .swipe = FIG_SWIPE_CONTENT, .top_press = home_top_press, .rotary = home_rotary,
                                       .edge_action = fig__face_edge, .edge_tap = fig__face_edge_tap };
