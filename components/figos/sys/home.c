// The home: the root of the stack, a horizontal pager (design/round-shell/nav-model.md §3 and §6): [notifications | watch face | tile | tile …]. On the face a swipe right shows the notifications (left
// of it), a swipe left the tiles (Timer, Weather: one per app with a fig_tile_t, in the order apps register; a tile
// held 0.5 s opens the editor: the tiles as cards, moved, taken out, added); swipe up,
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

#include "arabic.h"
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
    float shut, shutH;                // the gap it leaves: 0 as tall as it was (shutH) … 1 closed
    float sweep;                      // Clear all: s since (0: not now): the cards go one after the other
    double backAt;                    // after Clear all: back to the face then (s, fig_now)
    double holdT;                     // a finger went down on a tile then (0: none, or it moved): the long press
    bool held;                        // the long press fired: its lift is no tap
} P = { .page = FIG_PAGE_FACE, .swipe = -1 };
static bool inited;

#define TILE_ORDER_MAX 20
#define TILE_LIST 240                  // their ids in a line
#define TILES_NS "figos.tiles"
typedef struct {
    char order[TILE_ORDER_MAX][FIG_APP_ID_MAX + 1]; // custom tile order (FSTORE "figos.tiles"/"order")
    int order_n;
    char off[TILE_LIST];                       // comma-separated ids the user switched: hidden, or, of an extra one, shown ("off")
    int editSlot;                              // the tile the editor starts on
} tiles_cfg_t;
static tiles_cfg_t *TC;                        // PSRAM (same 4 B .bss as before)

static const fig_app_t *tile_of(const char *id)
{
    for (int i = 0; i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i);
    return NULL;
}
/// The user switched it from how it comes.
static bool tile_switched(const char *id)
{
    if (!id || !id[0] || !TC || !TC->off[0]) return false;
    size_t len = strlen(id);
    const char *p = TC->off;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t tl = c ? (size_t)(c - p) : strlen(p);
        if (tl == len && !memcmp(p, id, len)) return true;
        if (!c) break;
        p = c + 1;
    }
    return false;
}
static bool tile_enabled(const char *id)
{
    const fig_app_t *a = id ? tile_of(id) : NULL;
    return a && a->tile && a->tile->extra == tile_switched(id);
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
    char buf[TILE_LIST];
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
    char off_clean[TILE_LIST];
    off_clean[0] = 0;
    size_t o = 0;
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
            if (valid && !dup && o + tl + 2 < sizeof off_clean) {
                if (o > 0) off_clean[o++] = ',';
                memcpy(off_clean + o, id, tl);
                o += tl;
                off_clean[o] = 0;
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
    char next[TILE_LIST];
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
        char obuf[TILE_LIST];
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
    P.dragging = false; P.swipe = -1; P.swipeDrag = false; P.holdT = 0; P.sweep = 0;
    go_page(FIG_PAGE_FACE, true);
    fig_spring_snap(&P.zoom, 1); fig_spring_snap(&P.bounce, 1);
    P.pindT = 9; fig_spring_snap(&P.pindA, 0);
}

static bool slides(void);
void fig__home_press(void)
{
    init();
    if (fig__home_page() != FIG_PAGE_FACE || P.dragging) {
        if (slides()) { P.dragging = false; go_page(FIG_PAGE_FACE, false); P.pos.resting = false; return; }   // on its way already: on to the face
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
    const fig_text_layer_t *tx = n->text[0] ? fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, fig_arabic_rtl(n->text, NULL) ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT) : NULL;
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
    const fig_xf_t *f = f0;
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
    if (n->text[0]) fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, n->text, CARD_TW, 2, fig_arabic_rtl(n->text, NULL) ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT), f, CARD_IN, y, th->onSurfaceVariant, a);
}

/// Where a card is that is on its way out (fig_list_t.place): it follows the finger, smaller and dimmer the further it is, as
/// Wear's SwipeToDismiss. The list moves it as a picture, as it moves its rows.
#define SWEEP_ROW 0.045f                                         // Clear all: a card starts this long after the one above it
#define SWEEP_S 0.26f
static void note_place(fig_list_t *L, int i, float *x, float *k, float *a)
{
    if (i < 1) return;
    float dx = 0;
    if (P.sweep > 0) {
        const float t = clamp01((P.sweep - SWEEP_ROW * (float)(i - (L->sl.nvis ? L->sl.vis[0].index : 0))) / SWEEP_S);
        dx = W * t * t;                                          // (away: it speeds up)
    } else if (i == P.swipe) dx = P.swipeDrag ? P.swipeDx : P.swipeX.value;
    if (dx <= 0) return;
    const float p = clamp01(dx / W);
    *x = dx; *k = 1 - 0.16f * p; *a = clamp01(1.08f - 1.08f * p);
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
        if (an == P.swipe) {                                     // (the one that just left: a neighbour of it, where that stands)
            sl_layout(&NL->sl);
            for (int k = 0; k < NL->sl.nvis; k++) {
                const sl_frame_t *v = &NL->sl.vis[k];
                if (v->index == P.swipe || (v->index < P.swipe && v->index != P.swipe - 1)) continue;
                an = v->index; up = v->index < P.swipe; edge = (up ? v->y + v->h : v->y) - NL->sl.over.value;
                if (v->index > P.swipe) break;
            }
        }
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
    NL->draw = note_item; NL->place = note_place;
    fig_list_reset(NL, FIG_LIST_PAD_TOP, 0, false);
    if (keepId) {
        int at = -1;
        for (int i = 1; i < NL->n; i++) if (nid[i] == keepId) at = i;
        if (at > 0) { NL->sl.anchor = at; NL->sl.anchor_edge = edge; NL->sl.anchor_up = up; sl_scroll_by(&NL->sl, 0); }
    }
    sl_layout(&NL->sl);
    notesVer = fig_notes_version();
    P.swipe = -1; P.shut = 0;
}

static void notes_step(float dt, bool showing)
{
    if (fig_notes_version() != notesVer) notes_build(showing && fig__home_page() == FIG_PAGE_NOTES);
    if (!NL) return;
    if (P.swipe >= 0 && (!fig_notes_count() || fig_note_find(P.swipeId) < 0)) {
        P.swipe = -1; P.swipeDrag = false; P.swipeGo = false; P.swipeDx = 0;
    }
    if (P.sweep > 0) {
        P.sweep += dt;
        if (P.sweep > SWEEP_S + SWEEP_ROW * (float)(NL->sl.nvis > 1 ? NL->sl.nvis - 1 : 0)) {
            P.sweep = 0;
            fig_notes_clear();
            P.backAt = fig_now() + 0.4;                          // the empty state shows, then the face by itself
        }
    }
    // a swiped card: off to the right, and the gap it leaves closes behind it; then it's dismissed
    if (P.swipe >= 0 && !P.swipeDrag) {
        fig_spring_step(&P.swipeX, dt);
        if (P.swipeGo && P.swipeX.value > W * 0.55f) {
            P.shut = fminf(1, P.shut + dt / 0.22f);
            const float t = P.shut, s = t * t * (3 - 2 * t);
            NL->h[P.swipe] = (int16_t)lroundf(P.shutH + (-NL->sl.spacing - P.shutH) * s);   // (its spacing too: the next one meets the last)
            sl_scroll_by(&NL->sl, 0);
        }
        if (P.swipeGo ? P.shut >= 1 : !fig_spring_moving(&P.swipeX)) {
            if (P.swipeGo) { fig_note_dismiss(fig_note_find(P.swipeId)); notes_build(true); }
            P.swipe = -1;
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
    if (!fig_notes_count() || !NL || P.sweep > 0) return;
    int i = fig_list_hit(NL, x, y);
    if (i == FIG_LIST_FOOTER) {
        fig_sfx(FIG_SFX_CLICK);
        if (P.sweep <= 0) P.sweep = 0.001f;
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

static fig_list_t *TL;                // PSRAM
static void pick_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx) { app_icon(ctx, f, a, cx, cy, size); }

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

// ----- the tiles' editor (a tile held): the tile shrinks from the whole glass to a round card, its neighbours beside it, "+" after the
// last, the dots under them. Its minus (or a swipe up) takes it out; held, it is carried to another place; a tap grows it back to the page. -----

#define E_Y 248.0f
#define E_R0 130.0f                     // the middle one
#define E_R1 74.0f                      // the next ones
#define E_STEP 228.0f
#define E_SIDE 84.0f                    // carried this far to a side: it changes places with the next one there
#define E_AGAIN 0.7                     // s: held there, once more
#define E_NONE (-1)
#define E_ALL (-2)
typedef struct {
    fig_spring_t pos, up;
    fig_spring_t in;                    // 0: the middle one is the whole glass, 1: a card
    fig_spring_t cx, cy, lift;          // the one carried: how far it is from the middle, and how much it is lifted
    fig_spring_t slide;                 // the one it changed places with: 1 where it was → 0 where it goes
    int at, moved, way, side;           // moved: that one (E_NONE; E_ALL: each from at on), way: it came from there
    float from, x0, y0;
    double downT, next;
    bool paging, pulling, going;        // going: on its way out, thrown up or (shrinks) by its minus
    bool shrinks, carried, eat, out, badge;      // eat: the lift of a hold is no tap. out: growing back to the page. badge: the minus is under the finger
} tedit_t;
static tedit_t *E;
static const fig_screen_t TILE_EDIT, TILE_ADD;
static const char *tile_title(const fig_app_t *a) { return a->tile->title ? a->tile->title : a->name; }

static void e_go(int i)
{
    const int n = ntiles();
    i = i < 0 ? 0 : i > n ? n : i;      // (n: "+")
    if (i != E->at) fig_sfx(FIG_SFX_CLICK);
    E->at = i;
    fig_spring_to(&E->pos, (float)i);
}
static void edit_enter(void)
{
    init();
    if (!TC || !fig__screen_mem(&E, sizeof *E, &TILE_EDIT)) return;
    const int n = ntiles();
    E->at = TC->editSlot < 0 ? 0 : TC->editSlot >= n ? n - 1 : TC->editSlot;
    fig_spring_init(&E->pos, (float)E->at, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f);
    fig_spring_init(&E->up, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
    fig_spring_init(&E->in, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f);
    fig_spring_to(&E->in, 1);
    fig_spring_init(&E->cx, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.3f);
    fig_spring_init(&E->cy, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.3f);
    fig_spring_init(&E->lift, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.004f);
    fig_spring_init(&E->slide, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f);
    E->moved = E_NONE; E->way = E->side = 0; E->downT = 0;
    E->paging = E->pulling = E->going = E->shrinks = E->carried = E->eat = E->out = E->badge = false;
}
static void e_remove(void)
{
    const fig_app_t *app = tile_app(E->at);
    if (!app) return;
    if (!tile_toggle(app->id)) { fig_sfx(FIG_SFX_FAILURE); return; }      // (the last one stays)
    go_page(P.page > npages() - 1 ? npages() - 1 : P.page, true);
    E->moved = E_ALL; E->way = 1;                                           // those after it come up by one
    fig_spring_snap(&E->slide, 1); fig_spring_to(&E->slide, 0);
}
/// The one carried and its neighbour on that side change places.
static void e_swap(int way)
{
    const int was = E->at, to = was + way;
    if (to < 0 || to >= ntiles()) return;
    const int now = tiles_move(tile_app(was)->id, way);
    if (now != to) return;
    E->at = to;
    fig_spring_to(&E->pos, (float)to);
    E->moved = was; E->way = way;
    fig_spring_snap(&E->slide, 1); fig_spring_to(&E->slide, 0);
    fig_sfx(FIG_SFX_CLICK);
}
static void e_drop(void)
{
    if (!E->carried) return;
    E->carried = false; E->side = 0;
    fig_spring_to(&E->cx, 0); fig_spring_to(&E->cy, 0); fig_spring_to(&E->lift, 0);
    fig_sfx(FIG_SFX_CLICK);
}
/// Back to the page: the middle one grows to the whole glass, and the page is there.
static void e_leave(void)
{
    if (E->out) return;
    e_drop();
    fig_spring_to(&E->pos, (float)E->at);
    E->out = true;
    fig_spring_to(&E->in, 0);
}
static void edit_step(float dt)
{
    extern bool fig__nav_down(void);
    if (!E) return;
    fig_spring_step(&E->pos, dt);
    fig_spring_step(&E->up, dt);
    const bool zooms = fig_spring_step(&E->in, dt);
    fig_spring_step(&E->cx, dt); fig_spring_step(&E->cy, dt); fig_spring_step(&E->lift, dt);
    if (!fig_spring_step(&E->slide, dt)) E->moved = E_NONE;
    if (E->downT > 0 && !fig__nav_down()) E->downT = 0;
    if (E->downT > 0 && fig_now() - E->downT >= 0.45 && E->at < ntiles() && !fig_spring_moving(&E->pos)) {       // held: it is lifted
        E->downT = 0; E->eat = E->carried = true; E->side = 0;
        fig_spring_to(&E->lift, 1);
        fig_sfx(FIG_SFX_CLICK);
    }
    if (E->carried && !fig__nav_down()) e_drop();
    if (E->carried) {
        const int side = E->cx.value < -E_SIDE ? -1 : E->cx.value > E_SIDE ? 1 : 0;
        if (side && (side != E->side || fig_now() >= E->next)) { e_swap(side); E->next = fig_now() + E_AGAIN; }
        E->side = side;
    }
    { extern void fig__list_moves(bool on); fig__list_moves(E->paging || E->pulling || E->carried || zooms || E->moved != E_NONE || fig_spring_moving(&E->pos) || fig_spring_moving(&E->up) ||
                                                            fig_spring_moving(&E->cx) || fig_spring_moving(&E->cy) || fig_spring_moving(&E->lift)); }
    if (E->going && E->up.value > 200) {
        E->going = E->shrinks = false;
        fig_spring_snap(&E->up, 0);
        e_remove();
    }
    if (E->out && !zooms) {
        if (E->at < ntiles()) go_page(2 + E->at, true);
        fig_nav_jump(NULL);
    }
}
typedef struct { int i; bool minus; } ecard_t;
/// A card: a tile as small as it stands there, whole, on its disc; "+" after the last. The minus is at its rim, up on the right.
#define E_BADGE 30.0f
static void e_badge_at(float x, float y, float r, float *bx, float *by) { *bx = x + r * 0.72f; *by = y - r * 0.72f; }
static void e_badge(const fig_xf_t *f, float a, float x, float y, float r, float k)
{
    const fig_theme_t *th = fig_theme();
    float bx, by;
    const float br = E_BADGE * r / E_R0 * k;
    e_badge_at(x, y, r, &bx, &by);
    fig_circle(f, bx, by, br, th->onSurface, a);
    fig_rrect(f, bx - br * 0.55f, by - br * 0.12f, br * 1.1f, br * 0.24f, FIG_RADIUS_FULL(br * 0.24f), th->errorDim, a);
}
static void e_face(const ecard_t *c, const fig_xf_t *f, float a, float x, float y, float r)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, x, y, r, th->surfaceContainer, a);
    if (c->i >= ntiles()) {
        const float l = r * 0.62f, w = r * 0.077f;
        fig_rrect(f, x - l / 2, y - w / 2, l, w, FIG_RADIUS_FULL(w), th->onSurface, a);
        fig_rrect(f, x - w / 2, y - l / 2, w, l, FIG_RADIUS_FULL(w), th->onSurface, a);
        return;
    }
    const fig_xf_t g = fig_xf_in(f, (fig_xf_t){ r / C, x - C, y - C });
    FIG_SEM(host_sem_mute(true));       // (a picture of it: nothing in it is read or tapped here)
    tile_draw(c->i, &g, a);
    FIG_SEM(host_sem_mute(false));
    if (c->minus) e_badge(f, a, x, y, r, 1);
}
/// The same as the display moves it, drawn once a motion (gfx.h gfx_sprite): a little smaller than the middle one, for the memory of three.
#define E_D 240
static void e_picture(void *ctx, int x, int y)
{
    const fig_xf_t id = { (float)FIG_W / FIG_REF_W, 0, 0 };
    e_face(ctx, &id, 1, (x + E_D / 2.0f) / id.k, (y + E_D / 2.0f) / id.k, E_D / 2.0f / id.k);
}
static void e_card(const fig_xf_t *f, float a, int i, float x, float y, float r, bool minus, bool over)
{
    const int n = ntiles();
    if (a <= 0.004f || r < 2 || x + r < 0 || x - r > W) return;
    ecard_t c = { i, minus && i < n };
    const float s = r * f->k;
    const uint32_t id = GFX_SPRITE_RICH | (c.minus ? 1u << 30 : 0) | (i < n ? ((uint32_t)(uintptr_t)tile_app(i) >> 3) & 0x3FFFFFFF : 2);
    // (over others it is drawn: a picture is a square, black round its disc)
    if (over || !gfx_live_now() || !gfx_sprite(&E, id, E_D, E_D, e_picture, &c, FIG_X(f, x) - s, FIG_Y(f, y) - s, 2 * s, 2 * s, 0, FIG_H, a)) e_face(&c, f, a, x, y, r);
}
/// Where the card i stands.
static bool e_where(int i, float *x, float *y, float *r)
{
    const float in = E->in.value, pitch = E_STEP + (1 - in) * 160;
    float d = i - E->pos.value;
    if (i == E->moved || (E->moved == E_ALL && i >= E->at)) d += E->way * clamp01(E->slide.value);
    const float m = fminf(fabsf(d), 1);
    *x = C + d * pitch;
    *y = C + (E_Y - C) * in;
    *r = (E_R0 + (C - E_R0) * (1 - in)) * (1 - m) + E_R1 * m;
    return fabsf(d) < 2;
}
static void edit_draw(const fig_xf_t *f, float a)
{
    if (!E) return;
    const fig_theme_t *th = fig_theme();
    const int n = ntiles(), mid = (int)roundf(E->pos.value);
    const float in = clamp01(E->in.value), lift = clamp01(E->lift.value);
    const bool lifted = lift > 0.004f || E->cx.value != 0 || E->cy.value != 0, whole = in > 0.995f;
    float x, y, r;
    for (int i = 0; i <= n; i++) {
        if (!e_where(i, &x, &y, &r)) continue;
        if (i == E->at && lifted) { fig_circle(f, x, y, r, th->surfaceContainer, a * 0.4f); continue; }      // its place
        float ca = a;
        if (i == E->at) {
            const float u = E->up.value;
            if (E->shrinks) r *= 1 - clamp01(u / 200);
            else { y -= u; ca *= 1 - clamp01(u / 220); r *= 1 - 0.18f * clamp01(u / 220); }
        }
        e_card(f, ca, i, x, y, r, whole && !lifted, false);
        if (!whole && in > 0.5f && i < n) e_badge(f, a, x, y, r, in * 2 - 1);                  // (it comes as the cards settle)
    }
    if (lifted && E->at < n) {
        e_where(E->at, &x, &y, &r);
        e_card(f, a, E->at, C + E->cx.value, y + E->cy.value, E_R0 * (1 - 0.15f * lift), false, true);
    }
    if (E->badge && !lifted && whole) {
        float bx, by;
        e_badge_at(C, E_Y, E_R0, &bx, &by);
        fig_circle(f, bx, by, E_BADGE, th->surfaceContainer, a * 0.2f);
    }
    fig_page_indicator(f, a * in, n + 1, fminf(fmaxf(E->pos.value, 0), (float)n));
    const float away = fabsf(E->pos.value - mid), na = a * in * clamp01(1 - away * 2.4f) * (1 - clamp01(E->up.value / 60));
    if (na <= 0.004f || mid < 0 || mid > n) return;
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_LARGE, mid < n ? tile_title(tile_app(mid)) : "Add tiles", 270, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - 135, 52, th->onBackground, na);
}
static bool e_minus(float x, float y)
{
    float bx, by;
    e_badge_at(C, E_Y, E_R0, &bx, &by);
    return E->at < ntiles() && hypotf(x - bx, y - by) < FIG_TARGET_MIN / 2.0f;
}
static void edit_press(float x, float y, bool down)
{
    if (!E) return;
    E->badge = down && !E->out && e_minus(x, y);
    if (!down) return;
    E->x0 = x; E->y0 = y; E->eat = false;
    E->downT = !E->badge && !E->out && !E->going && E->in.target == 1 && E->at < ntiles() && hypotf(x - C, y - E_Y) < E_R0 ? fig_now() : 0;
}
static void edit_tap(float x, float y)
{
    if (!E || E->going || E->out) return;
    E->downT = 0;
    if (E->eat) { E->eat = false; e_drop(); return; }
    if (e_minus(x, y)) {
        if (ntiles() < 2) { fig_sfx(FIG_SFX_FAILURE); return; }          // (the last one stays)
        fig_sfx(FIG_SFX_CLICK);
        E->going = E->shrinks = true; fig_spring_to(&E->up, 260);
        return;
    }
    if (fabsf(y - E_Y) > E_R0) return;
    if (fabsf(x - C) > E_R0) { e_go(E->at + (x > C ? 1 : -1)); return; }
    fig_sfx(FIG_SFX_CLICK);
    if (E->at == ntiles()) { fig_nav_push(&TILE_ADD, FIG_ENTER_PUSH); return; }
    e_leave();                          // the one in the middle: seen
}
static bool edit_drag(int p, int axis, float dx, float dy, float v)
{
    if (!E || E->out) return false;
    E->downT = 0; E->badge = false;
    if (E->carried) {
        fig_spring_snap(&E->cx, dx); fig_spring_snap(&E->cy, dy);
        if (p == FIG_DRAG_END) { E->eat = false; e_drop(); }
        return true;
    }
    if (E->eat || E->going) return true;            // (the drag that carried one, ending)
    if (p == FIG_DRAG_BEGIN) {
        E->pulling = axis == 1 && E->at < ntiles() && hypotf(E->x0 - C, E->y0 - E_Y) < E_R0 + 20;
        E->paging = axis == 0;
        E->from = E->pos.value;
    }
    if (E->paging) {
        float q = E->from - dx / E_STEP, hi = (float)ntiles();
        if (q < 0) q *= 0.35f;
        if (q > hi) q = hi + (q - hi) * 0.35f;
        if (p != FIG_DRAG_END) { fig_spring_snap(&E->pos, q); return true; }
        E->paging = false;
        const int near = (int)floorf(q + 0.5f), was = (int)floorf(E->from + 0.5f);
        const bool flick = !fig_nav_raw_cancel() && fabsf(v) > 350 && fabsf(dx) > 20 && (v < 0) == (dx < 0);
        e_go(flick && near == was ? was + (dx < 0 ? 1 : -1) : near);
        return true;
    }
    if (!E->pulling) return false;
    if (p != FIG_DRAG_END) { fig_spring_snap(&E->up, dy < 0 ? -dy : 0); return true; }
    E->pulling = false;
    if (!fig_nav_raw_cancel() && ntiles() > 1 && (dy < -84 || (dy < -24 && v < -600))) { E->going = true; fig_sfx(FIG_SFX_CLICK); fig_spring_to(&E->up, 260); }
    else fig_spring_to(&E->up, 0);
    return true;
}
static bool edit_claim(float x, float y) { (void)x; (void)y; return E && (E->at > 0 || E->carried); }      // (on the first one a swipe right is back)
static bool edit_rotary(int d)
{
    if (!E || E->going || E->out) return false;
    if (E->carried) { e_swap(d > 0 ? 1 : -1); return true; }
    const int was = E->at;
    e_go(E->at + (d > 0 ? 1 : -1));
    return E->at != was;
}
static bool edit_top_press(void)
{
    if (!E) return false;
    fig_sfx(FIG_SFX_CLICK);
    if (E->at < ntiles()) e_leave(); else fig_nav_back();
    return true;
}
static const fig_screen_t TILE_EDIT = {
    .name = "tile edit", .enter = edit_enter, .step = edit_step, .draw = edit_draw, .press = edit_press, .tap = edit_tap, .drag = edit_drag,
    .swipe_claim = edit_claim, .rotary = edit_rotary, .top_press = edit_top_press,
};

// ----- the tiles not shown: the one tapped is added after the last -----

static const fig_app_t *add_app(int row)
{
    const fig_app_t *list[TILE_ORDER_MAX];
    const int n = tiles_collect(list, TILE_ORDER_MAX, false);
    for (int i = 0; i < n; i++) if (!tile_enabled(list[i]->id) && --row == 0) return list[i];
    return NULL;
}
static void add_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Add tile", w / 2, 32); return; }
    const fig_app_t *app = add_app(i);
    if (!app) {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_LARGE, "Every tile is shown already", w - 48, 2, FIG_TEXT_CENTER);
        if (l) fig_layer(l, f, w / 2 - l->box_w / 2, h / 2 - l->box_h / 2, fig_theme()->onSurfaceVariant, a);
        return;
    }
    const fig_button_t b = { .icon = -1, .draw_avatar = pick_avatar, .ctx = (void *)app, .label = tile_title(app), .kind = FIG_BTN_CONTAINER, .trailing = FIG_TRAIL_NONE };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
static void add_enter(void)
{
    if (!TL) TL = fig_list_alloc();
    if (!TL) return;
    TL->n = 1; TL->h[0] = FIG_LIST_HEADER_H; TL->w[0] = FIG_LIST_HEADER_W; TL->r0[0] = 0;
    while (TL->n < FIG_LIST_MAX && (add_app(TL->n) || TL->n == 1)) { TL->h[TL->n] = 104; TL->w[TL->n] = FIG_ROW_W; TL->r0[TL->n] = FIG_RADIUS_L; TL->n++; }
    TL->draw = add_item;
    fig_list_reset(TL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void add_tap(float x, float y)
{
    const int i = TL ? fig_list_hit(TL, x, y) : -1;
    const fig_app_t *app = i >= 1 ? add_app(i) : NULL;
    if (!app || !E || !tile_toggle(app->id)) return;
    fig_sfx(FIG_SFX_CLICK);
    // after the last of those shown
    int at = -1;
    for (int k = ntiles() - 1; k >= 0; k--) if (tile_app(k) == app) at = k;
    while (at >= 0 && at < ntiles() - 1) { const int to = tiles_move(app->id, 1); if (to <= at) break; at = to; }
    E->at = at < 0 ? 0 : at;
    fig_spring_snap(&E->pos, (float)E->at);
    fig_nav_back();
}
static const fig_screen_t TILE_ADD = { .name = "tile add", .enter = add_enter, .step = mgr_step, .draw = mgr_draw, .press = mgr_press,
                                       .tap = add_tap, .drag = mgr_drag };

// ----- the screen -----

static bool page_has_time(int i) { return i != FIG_PAGE_FACE; }

static float home_time_alpha(void)
{
    float p = P.pos.value;
    int r = (int)roundf(p);
    float d = fabsf(p - r);
    return page_has_time(r) && r >= 0 && r < npages() ? clamp01(1 - d * 4) : 0;
}

static void home_enter(void)
{
    init();
    P.dragging = false; P.swipe = -1; P.swipeDrag = false; P.swipeGo = false;
    P.swipeDx = 0; P.holdT = 0; P.held = false; P.pressed = 0;
}

// ----- its pages as a motion the board shows (board.h board_move, as nav.c's transitions) -----
//
// Two pages side by side (SIDE), or the face over the page it was gone home from (HOME): the page that isn't on the panel
// yet is drawn once, at rest, and the display moves the two. Past the pair's end the next one begins where it ended. The page
// dots are in neither picture: they stay where they are over both, on rows of their own (gfx.h gfx_move_over). Drawn in the
// pages they slid away with them; drawn frame by frame for their sake, both pages whole, paging was the slowest motion there was.
static struct { bool on, tried, fresh, zoom; int lo, to, rested; float last, dt; } MV = { .rested = FIG_PAGE_FACE };
static float dotsIn;                                                 // how much of them the last frame drawn had
static void (*drawAll)(void);
/// Where they are: from this row down, and half as wide (fig_page_indicator: radius C - 10, a band 24 wide, 20 from dot to dot).
static int dots_row(void) { return (int)((FIG_REF_C + 223 * cosf((npages() - 1) * 10 / 223.0f) - 16) * FIG_H / FIG_REF_H) & ~1; }
static float dots_half(void) { return (223 * sinf((npages() - 1) * 10 / 223.0f) + 16) * FIG_W / FIG_REF_W; }
static float move_out(void) { return clamp01(MV.zoom ? 1 - P.zoom.value : MV.lo + 1 - P.pos.value); }
static bool slides(void) { return MV.on && !MV.zoom; }
static void dots_draw(void) { const fig_xf_t id = { 1, 0, 0 }; const float a = clamp01(P.pindA.value); if (a > 0.004f) fig_page_indicator(&id, a, npages(), P.pos.value); }
static void at_rest(int page, void (*draw)(void))                    // the page as it will stand there, without the dots
{
    const __typeof__(P) was = P;
    const float in = dotsIn;
    P.dragging = false;
    fig_spring_snap(&P.pos, page); fig_spring_snap(&P.zoom, 1); fig_spring_snap(&P.bounce, 1);
    fig_spring_snap(&P.pindA, 0);
    draw();
    P = was; dotsIn = in;
}
static void rested_draw(void) { at_rest(MV.rested, drawAll); }
int fig__home_move(bool alone)
{
    init();
    const float p = P.pos.value;
    const bool zoom = fig_spring_moving(&P.zoom) || P.zoom.value < 1, paging = P.dragging || fig_spring_moving(&P.pos);
    const bool way = (zoom != paging) && fig_nav_top() == &FIG_SCREEN_FACE && !fig_nav_moving() && !fig__face_editing();
    const bool in = MV.zoom ? zoom : paging && p >= MV.lo && p <= MV.lo + 1;
    if (MV.on && (!gfx_moving() || !way || !alone || !in)) {
        const int at = (int)roundf(p);
        const bool side = slides();
        MV.on = false; MV.rested = at;
        if (gfx_moving()) {
            if (side && P.pindA.value > 0.004f) { gfx_move_mark(MV.to == at, dots_row(), false, dots_draw); dotsIn = P.pindA.value; }   // (or they were gone for a frame)
            else dotsIn = 0;
            gfx_move_end(MV.to == at);
        }
    }
    if (!way) {
        if (!zoom && !paging) { MV.rested = P.page; MV.tried = false; }
        else MV.tried = true;
        return 0;
    }
    if (!MV.on) {
        if (MV.tried || !board_moves()) { MV.tried = true; return 0; }
        if (!alone || gfx_moving() || fig_spring_moving(&P.bounce)) { MV.tried = true; return 0; }
        if (zoom) { MV.lo = MV.rested; MV.to = FIG_PAGE_FACE; }
        else {
            if (p == MV.rested) return P.dragging ? 2 : 0;       // (a finger that hasn't said which way: the panel has it)
            MV.lo = p > MV.rested ? MV.rested : MV.rested - 1;
            MV.to = p > MV.rested ? MV.rested + 1 : MV.rested - 1;
        }
        if (zoom ? MV.rested == FIG_PAGE_FACE : p < MV.lo || p > MV.lo + 1) { MV.tried = true; return 0; }
        MV.zoom = zoom;
        MV.on = MV.fresh = true; MV.last = move_out(); MV.dt = 0;
        return 1;
    }
    if (slides() && dotsIn > 0 && drawAll) { gfx_move_mark(false, dots_row(), true, rested_draw); dotsIn = 0; }      // (of the last paging, still in the page's own picture)
    const float out = move_out(), speed = P.dragging || MV.dt <= 0 ? 0 : (out - MV.last) / MV.dt;                // (a finger is followed, not foreseen)
    const bool fresh = MV.zoom || MV.to > MV.lo;
    gfx_move(MV.zoom ? BOARD_MOVE_HOME : BOARD_MOVE_SIDE, fresh, out, speed, (float[3]){ 0 });
    if (slides() && P.pindA.value > 0.004f) {
        const float half = dots_half();
        gfx_move_over(fresh, out + speed * 0.008f, (int)(FIG_W / 2 - half), (int)(FIG_W / 2 + half), dots_row(), dots_draw);      // (half a refresh on: the display foresees where the pages are)
    }
    MV.last = out;
    return 2;
}
/// The page it goes to as it will stand there (none past the first and the last: black).
void fig__home_at_rest(void (*draw)(void)) { drawAll = draw; at_rest(MV.to, draw); }

static void home_step(float dt)
{
    init();
    if (MV.on) {
        if (MV.fresh) { MV.fresh = false; dt = fminf(dt, 1 / 60.0f); }   // (drawing the page took its time: not the motion's)
        MV.dt = dt;
    }
    bool moving = fig_spring_step(&P.pos, dt) || P.dragging;
    { extern void fig__list_moves(bool on); fig__list_moves((moving && (MV.tried || !board_moves())) || P.swipeDrag || P.swipe >= 0 || P.sweep > 0); }
    if (MV.on && moving && !P.dragging && fabsf(P.pos.value - P.pos.target) < 1 / W) { fig_spring_snap(&P.pos, P.pos.target); moving = false; }   // under a pixel: it is there
    if (moving) P.pindT = 0; else P.pindT += dt;
    fig_spring_to(&P.pindA, P.dragging || moving || P.pindT < 0.6f ? 1 : 0);
    fig_spring_step(&P.pindA, dt);
    fig_spring_step(&P.zoom, dt);
    if (MV.on && MV.zoom && P.zoom.value > 1 - 1 / W) fig_spring_snap(&P.zoom, 1);
    fig_spring_step(&P.bounce, dt);
    int pg = fig__home_page();
    if (pg > npages() - 1) go_page(npages() - 1, true);
    if (P.holdT > 0 && fig_now() - P.holdT >= 0.5) {            // a tile held: their editor
        P.holdT = 0; P.held = true;
        if (TC) TC->editSlot = pg - 2;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_jump(&TILE_EDIT);               // (it comes by itself: the tile shrinks to its card)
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
    if (!gfx_probing()) dotsIn = ind > 0.004f ? ind : 0;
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
        else if (!fig__home_paging()) P.holdT = fig_now();   // (not on its button: that's a press)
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
            if (pg == FIG_PAGE_NOTES && dx > 0 && !P.dragging && NL && fig_notes_count() && P.swipe < 0 && P.sweep <= 0) {
                int i = fig_list_hit(NL, P.downX, P.downY);
                if (i >= 1 && i < NL->n) {
                    P.swipe = i; P.swipeId = nid[i]; P.swipeDrag = true; P.swipeDx = dx; P.swipeGo = false; P.shut = 0; P.shutH = NL->h[i];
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
            fig_spring_init(&P.swipeX, P.swipeDx, P.swipeGo ? FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL : FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);   // (kept: back with a little bounce)
            P.swipeX.velocity = v;
            fig_spring_to(&P.swipeX, P.swipeGo ? W * 1.1f : 0);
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
        int took = fig__face_rotary(d);                              // the picker's faces, the editor's choices
        if (took < 0) fig__rotary_pass();                            // (none: a list's)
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
