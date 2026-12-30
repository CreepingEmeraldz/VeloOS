// The store: apps, games and faces from the site IDK Companion points at, and the watch's own updates. The phone fetches
// and checks everything and sends it over (R1S, R1U: core/companion.h); here is the choosing and how far it is. The list's
// memory is taken when the store opens and given back when it goes.
#include "shop.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "figos.h"

#define C FIG_REF_C
#define ROWS (CP_STORE_MAX + 6)

enum { K_HEAD = -1, K_UPDATE = -2, K_PART = -3, K_OWN = -10 };    // a row that isn't an item of the store; K_OWN − i: the
                                         // watch's own optional app i (fig_app_t.optional: in the firmware already)
typedef struct {
    fig_list_t L;
    int8_t what[ROWS];                   // the item, or K_…
    const char *part[ROWS];
    uint32_t v, uv;
    cp_store_item_t it;                  // the page's
    const fig_app_t *own;                // or the watch's own app the page is about
} ui_t;
static ui_t *U;
static uint32_t told;                    // the update the user has been told about (a hash of its version; kept)

static const fig_screen_t MAIN, PAGE, OWN, UPDATE;

extern const fig_app_t *fig__app_optional(int i, bool *on);
extern bool fig__app_optional_set(const fig_app_t *app, bool on);
static bool own_on(const fig_app_t *app) { bool on = false; const fig_app_t *a; for (int i = 0; (a = fig__app_optional(i, &on)); i++) if (a == app) return on; return false; }

static bool update_now(cp_update_t *u) { cp_update(u); return u->state >= CP_UP_AVAILABLE && u->version[0]; }
static int icon_of(const cp_store_item_t *t) { return t->flags & CP_APP_FACE ? FIG_ICON_WATCH : t->flags & CP_APP_GAME ? FIG_ICON_TROPHY : FIG_ICON_APPS; }
static bool coming(const char *id, int *pct)
{
    char now[16];
    cp_state_t s = cp_store_got(NULL, pct, now);
    return (s == CP_WORKING || s == CP_SENDING) && !strcmp(now, id);
}
static const char *state_words(const cp_store_item_t *t, char *b, size_t n)
{
    int pct = 0;
    if (coming(t->id, &pct)) snprintf(b, n, pct ? "Installing %d%%" : "Getting it", pct);
    else if (t->flags & CP_APP_UPDATE) snprintf(b, n, "Update, %u KB", t->kb);
    else if (t->flags & CP_APP_INSTALLED) snprintf(b, n, "Installed");
    else snprintf(b, n, "%u KB", t->kb);
    return b;
}

// ----- the list -----

static void own_row(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, const fig_app_t *app, bool on)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    fig_app_icon(f, a, app, 24 + 30, h / 2, 60);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, app->name, w - 130, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 100, h / 2 - 18 - l->box_h / 2, th->onSurface, a);
    l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, on ? "Installed" : "On the watch already", w - 130, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 100, h / 2 + 20 - l->box_h / 2, th->onSurfaceVariant, a);
}

static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    int k = U->what[i];
    char b[48];
    if (k == K_HEAD) { fig_list_header(f, a, "Store", w / 2, 32); return; }
    if (k == K_PART) { fig_list_subheader(f, a, U->part[i], 28, h / 2); return; }
    if (k == K_UPDATE) {
        cp_update_t u;
        update_now(&u);
        if (u.state == CP_UP_FETCHING) snprintf(b, sizeof b, "Downloading %d%%", u.pct);
        else if (u.state == CP_UP_INSTALLING) snprintf(b, sizeof b, "Installing %d%%", u.pct);
        else snprintf(b, sizeof b, "Version %s", u.version);
        const fig_theme_t *th = fig_theme();
        fig_rrect(f, 0, 0, w, h, r, th->primaryContainer, a);
        if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onPrimaryContainer, a * FIG_STATE_PRESSED);
        fig_icon(f, FIG_ICON_REFRESH, 28 + FIG_ICON_SIZE_M / 2, h / 2, FIG_ICON_SIZE_M, th->onPrimaryContainer, a);
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, "Watch update", w - 110, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, 76, h / 2 - 18 - l->box_h / 2, th->onPrimaryContainer, a);
        l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, b, w - 110, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, 76, h / 2 + 20 - l->box_h / 2, th->onPrimaryContainer, a);
        return;
    }
    if (k <= K_OWN) {
        bool on;
        const fig_app_t *app = fig__app_optional(K_OWN - k, &on);
        if (app) own_row(f, a, w, h, r, pressed, app, on);
        return;
    }
    cp_store_item_t t;
    if (!cp_store_item(k, &t)) return;
    fig__phone_row(f, a, w, h, r, pressed, icon_of(&t), t.name, state_words(&t, b, sizeof b));
}
static void add(int what, const char *part)
{
    fig_list_t *L = &U->L;
    if (L->n >= ROWS) return;
    int i = L->n++;
    U->what[i] = (int8_t)what; U->part[i] = part;
    L->h[i] = what == K_HEAD ? FIG_LIST_HEADER_H : what == K_PART ? 64 : FIG_PHONE_ROW_H;
    L->w[i] = what == K_HEAD ? FIG_LIST_HEADER_W : FIG_ROW_W;
    L->r0[i] = what == K_HEAD || what == K_PART ? 0 : FIG_RADIUS_L;
}
/// The store's items by kind, what has an update first.
static void build(bool top)
{
    static const char *const PART[] = { "Updates", "Apps", "Games", "Watch faces" };
    int n = 0, was = U->L.n;
    cp_update_t u;
    cp_store(NULL, &n, &U->v);
    U->L.n = 0;
    U->L.draw = row;
    add(K_HEAD, NULL);
    bool up = update_now(&u);
    U->uv = u.v;
    if (up) add(K_UPDATE, NULL);
    for (int p = 0; p < 4; p++) {
        bool named = false;
        for (int i = 0; i < n; i++) {
            cp_store_item_t t;
            if (!cp_store_item(i, &t)) continue;
            int of = t.flags & CP_APP_UPDATE ? 0 : t.flags & CP_APP_FACE ? 3 : t.flags & CP_APP_GAME ? 2 : 1;
            if (of != p) continue;
            if (!named) add(K_PART, PART[p]);
            named = true;
            add(i, NULL);
        }
        bool on;
        for (int i = 0; p == 1 && fig__app_optional(i, &on); i++) { if (!named) add(K_PART, PART[p]); named = true; add(K_OWN - i, NULL); }
    }
    if (top || U->L.n != was) fig_list_reset(&U->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static bool shelf(void) { int n = 0; cp_update_t u; bool on; return cp_store(NULL, &n, NULL) == CP_DONE && (n > 0 || update_now(&u) || fig__app_optional(0, &on)); }
static void ask(void) { cp_store_ask(); cp_update_cmd(CP_UP_CHECK); }
static void enter(void)
{
    if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM);
    if (!U) return;
    ask();
    build(true);
}
static void step(float dt)
{
    if (!U) return;
    uint32_t v;
    cp_update_t u;
    cp_store(NULL, NULL, &v);
    cp_update(&u);
    if (v != U->v || u.v != U->uv) build(false);
    if (shelf()) fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (shelf()) { fig_list_draw(&U->L, f, a); return; }
    cp_err_t e;
    cp_state_t s = cp_store(&e, NULL, NULL);
    if (s == CP_WORKING) fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Opening the store", f, C, 290, fig_theme()->onSurface, a);
    else if (s == CP_DONE) fig__phone_page(f, a, FIG_ICON_APPS, "Nothing here yet", "What is put on the store's site shows here");
    else fig__phone_page(f, a, e == CP_ERR_OFFLINE ? FIG_ICON_SMARTPHONE : FIG_ICON_CLOUD, cp_err_title(e), cp_err_text(e));
}
static bool waiting(void) { return cp_store(NULL, NULL, NULL) == CP_WORKING; }
static void moving(const fig_xf_t *f, float a) { if (waiting()) fig_loading(f, a, C, 200, FIG_LOADING_M, false); }
static bool box(int b[4]) { return waiting() && fig_loading_box(C, 200, FIG_LOADING_M, b); }
static void press(float x, float y, bool d) { if (U && shelf()) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && shelf() && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    int i = U && shelf() ? fig_list_hit(&U->L, x, y) : -1, k = i > 0 ? U->what[i] : K_HEAD;
    if (k == K_HEAD || k == K_PART) return;
    fig_sfx(FIG_SFX_CLICK);
    bool on;
    if (k == K_UPDATE) fig_nav_push(&UPDATE, FIG_ENTER_PUSH);
    else if (k <= K_OWN) { if ((U->own = fig__app_optional(K_OWN - k, &on))) fig_nav_push(&OWN, FIG_ENTER_PUSH); }
    else if (cp_store_item(k, &U->it)) fig_nav_push(&PAGE, FIG_ENTER_PUSH);
}
static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    *tonal = false;
    cp_state_t s = cp_store(NULL, NULL, NULL);
    return s == CP_FAILED ? "Try again" : NULL;
}
static const fig_screen_t MAIN = { .name = "shop", .app = &SHOP_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving, .moving_box = box,
                                   .press = press, .tap = tap, .drag = drag, .edge_action = edge, .edge_tap = ask };

// ----- an item's page, and the watch's own update: words in the middle, how far round the rim -----

static void ring(const fig_xf_t *f, float a, int pct)
{
    const fig_theme_t *th = fig_theme();
    const float r = 221 * f->k, w = FIG_STROKE_RING * f->k, x = FIG_X(f, C), y = FIG_Y(f, C);
    fig_gfx_arc(x, y, r, w, 0, 2 * FIG_PI, th->surfaceContainer, a);
    if (pct > 0) fig_gfx_arc(x, y, r, w, -FIG_PI / 2, -FIG_PI / 2 + 2 * FIG_PI * (float)pct / 100, th->primary, a);
}
static void words(const fig_xf_t *f, float a, int icon, const char *title, const char *sub, const char *text)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, C, 104, 38, th->primaryContainer, a);
    fig_icon(f, icon, C, 104, FIG_ICON_SIZE_M, th->onPrimaryContainer, a);
    fig__phone_line(&FIG_TYPE_TITLE_LARGE, title, f, C, 172, 380, th->onSurface, a);
    fig__phone_line(&FIG_TYPE_BODY_MEDIUM, sub, f, C, 210, 390, th->primary, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, text, 370, 3, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - l->box_w / 2, 236, th->onSurfaceVariant, a);
}

static void p_step(float dt)
{
    (void)dt;
    cp_store_item_t t;                   // (its flags change as it installs)
    for (int i = 0; U && cp_store_item(i, &t); i++) if (!strcmp(t.id, U->it.id)) U->it = t;
}
static void p_draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    char b[48], id[16];
    cp_err_t e;
    int pct;
    bool on = coming(U->it.id, &pct);
    if (on) ring(f, a, pct);
    bool bad = cp_store_got(&e, NULL, id) == CP_FAILED && !strcmp(id, U->it.id);
    bool face = U->it.flags & CP_APP_FACE, here = U->it.flags & CP_APP_INSTALLED && !(U->it.flags & CP_APP_UPDATE);
    words(f, a, icon_of(&U->it), U->it.name, bad ? cp_err_title(e) : state_words(&U->it, b, sizeof b),
          bad ? cp_err_text(e) : on ? "Keep the phone near" : here && face ? "Hold the watch face to pick it" : U->it.about);
}
static const fig_app_t *app_of(const char *id) { for (int i = 0; i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i); return NULL; }
static const char *p_edge(int *icon, bool *tonal)
{
    (void)icon;
    *tonal = false;
    if (!U || coming(U->it.id, NULL)) return NULL;
    if (U->it.flags & CP_APP_UPDATE) return "Update";
    if (!(U->it.flags & CP_APP_INSTALLED)) return "Install";
    *tonal = true;
    const fig_app_t *app = app_of(U->it.id);
    return !(U->it.flags & CP_APP_FACE) && app && app->on_open ? "Open" : NULL;
}
static void p_edge_tap(void)
{
    if (!U) return;
    if (U->it.flags & CP_APP_INSTALLED && !(U->it.flags & CP_APP_UPDATE)) {
        const fig_app_t *app = app_of(U->it.id);
        if (app && app->on_open) { fig_nav_jump(NULL); app->on_open(); }
        return;
    }
    int rc = cp_store_get(U->it.id);
    if (rc == FIG_ERR_BUSY) fig_confirm_show(false, "One at a time", &SHOP_APP);
}
static const fig_screen_t PAGE = { .name = "shop-page", .app = &SHOP_APP, .step = p_step, .draw = p_draw, .edge_action = p_edge, .edge_tap = p_edge_tap };

// ----- one of the watch's own apps: got at once, with no phone; removing it keeps what it has -----

static bool downRemove;
static void o_draw(const fig_xf_t *f, float a)
{
    if (!U || !U->own) return;
    const fig_theme_t *th = fig_theme();
    const bool on = own_on(U->own);
    fig_app_icon(f, a, U->own, C, 104, 84);
    fig__phone_line(&FIG_TYPE_TITLE_LARGE, U->own->name, f, C, 180, 380, th->onSurface, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, on ? "Removing it keeps what it has saved" : "Comes with the watch: no download", 350, 2, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - l->box_w / 2, on ? 204 : 220, th->onSurfaceVariant, a);
    if (on) fig__phone_action(f, a, "Remove", downRemove);
}
static void o_press(float x, float y, bool d) { downRemove = d && U && U->own && own_on(U->own) && fig__phone_action_hit(x, y); }
static void o_tap(float x, float y)
{
    if (!U || !U->own || !own_on(U->own) || !fig__phone_action_hit(x, y)) return;
    fig_sfx(FIG_SFX_CLICK);
    fig__app_optional_set(U->own, false);
}
static const char *o_edge(int *icon, bool *tonal) { (void)icon; *tonal = false; return U && U->own ? own_on(U->own) ? "Open" : "Install" : NULL; }
static void o_edge_tap(void)
{
    if (!U || !U->own) return;
    const fig_app_t *app = U->own;
    if (own_on(app)) { fig_nav_jump(NULL); app->on_open(); return; }
    if (fig__app_optional_set(app, true)) fig_confirm_show(true, "Installed", &SHOP_APP);
    else fig_confirm_show(false, "No room for more apps", &SHOP_APP);
}
static const fig_screen_t OWN = { .name = "shop-own", .app = &SHOP_APP, .draw = o_draw, .press = o_press, .tap = o_tap, .edge_action = o_edge, .edge_tap = o_edge_tap };

static void u_draw(const fig_xf_t *f, float a)
{
    cp_update_t u;
    char b[48];
    if (!update_now(&u)) { fig__phone_page(f, a, FIG_ICON_CHECK, "Up to date", "New versions show here"); return; }
    bool on = u.state == CP_UP_FETCHING || u.state == CP_UP_INSTALLING;
    if (on) ring(f, a, u.pct);
    if (u.state == CP_UP_FETCHING) snprintf(b, sizeof b, "Downloading %d%%", u.pct);
    else if (u.state == CP_UP_INSTALLING) snprintf(b, sizeof b, "Installing %d%%", u.pct);
    else if (u.state == CP_UP_FAILED) snprintf(b, sizeof b, "%s", cp_err_title(u.err));
    else snprintf(b, sizeof b, "Watch update");
    words(f, a, FIG_ICON_REFRESH, u.version, b, u.state == CP_UP_FAILED ? cp_err_text(u.err) : u.state == CP_UP_INSTALLING ? "Keep the phone near. The watch restarts when it's done." : u.notes);
}
static void install_yes(void *ctx) { (void)ctx; if (cp_update_cmd(CP_UP_INSTALL) != FIG_OK) fig_confirm_show(false, cp_err_title(CP_ERR_OFFLINE), &SHOP_APP); }
static const char *u_edge(int *icon, bool *tonal)
{
    (void)icon;
    *tonal = false;
    cp_update_t u;
    if (!update_now(&u)) return NULL;
    return u.state == CP_UP_AVAILABLE || u.state == CP_UP_READY ? "Install" : u.state == CP_UP_FAILED ? "Try again" : NULL;
}
static void u_edge_tap(void)
{
    fig_alert_open(&(fig_alert_t){ .app = &SHOP_APP, .icon = FIG_ICON_REFRESH, .title = "Update the watch?",
                                   .text = "It takes about 3 minutes, with the phone near, and restarts.", .on_confirm = install_yes });
}
static void u_step(float dt)
{
    (void)dt;
    cp_update_t u;
    cp_update(&u);
    fig_screen_keep_on(&SHOP_APP, u.state == CP_UP_INSTALLING);
}
static const fig_screen_t UPDATE = { .name = "shop-update", .app = &SHOP_APP, .step = u_step, .draw = u_draw, .edge_action = u_edge, .edge_tap = u_edge_tap };

// ----- the app -----

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void open_update(void *ctx) { (void)ctx; fig_nav_push(&UPDATE, FIG_ENTER_PUSH); }
static uint32_t hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h | 1; }
static void on_frame(float dt)
{
    (void)dt;
    static uint32_t seen;
    cp_update_t u;
    cp_update(&u);
    if (u.v != seen) {                   // a new version is ready: said once
        seen = u.v;
        if ((u.state == CP_UP_READY || u.state == CP_UP_AVAILABLE) && u.version[0] && hash(u.version) != told) {
            told = hash(u.version);
            fig_store_put(&SHOP_APP, "told", &told, sizeof told);
            if (!fig_nav_on_stack(&MAIN)) { char t[48]; snprintf(t, sizeof t, "Version %s", u.version); fig_notify(&SHOP_APP, "Watch update", t, open_update, NULL); }
        }
    }
    if (!U || fig_nav_on_stack(&MAIN) || fig_nav_moving()) return;
    heap_caps_free(U);
    U = NULL;
    if (cp_store_got(NULL, NULL, NULL) != CP_WORKING) cp_store_free();
}
static void on_start(void) { int n; fig_store_get(&SHOP_APP, "told", &told, sizeof told, &n); }
static int badge(void) { cp_update_t u; return update_now(&u) && u.state != CP_UP_INSTALLING; }

// a bag
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(SHOP_APP.seed);
    const float r = d / 2;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy - 0.24f * r), 0.22f * r * f->k, 0.10f * r * f->k, -FIG_PI, 0, th->onPrimary, a);
    fig_rrect(f, cx - 0.48f * r, cy - 0.24f * r, 0.96f * r, 0.76f * r, 0.18f * r, th->onPrimary, a);
    fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), 0.20f * r * f->k, 0.09f * r * f->k, 0.1f * FIG_PI, 0.9f * FIG_PI, th->primary, a);
}

const fig_app_t SHOP_APP = { .id = "shop", .name = "Store", .icon = FIG_ICON_APPS, .draw_icon = draw_icon, .seed = 0x9BC2E5,
                             .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .badge = badge };
