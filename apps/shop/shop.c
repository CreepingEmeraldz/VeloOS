// The store: apps, games and faces from the site IDK Companion points at, and the watch's own updates. The phone fetches
// and checks everything and sends it over (R1S, R1U: core/companion.h); here is the choosing and how far it is. A
// category is picked in the top bar's blind, a search shows what it finds on a page of its own, and an app's page has its
// icon, its pictures and what it does. The lists' memory is taken when the store opens and given back when it goes.
// The watch's own optional apps (fig_app_t.optional) stand among them: they are in the firmware, so getting one needs no phone.
#include "shop.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/sys/voice_ui.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "figos.h"

#define C FIG_REF_C
#define OWN_MAX 8
#define ROWS (CP_STORE_MAX + OWN_MAX + 10)
#define ONE 40                           // a search's bytes
#define PARTS 6                          // paragraphs of an app's description

enum { K_HEAD = -1, K_UPDATE = -2, K_PART = -3, K_FIND = -4, K_NONE = -5, K_OWN = -10 };    // a row that isn't an item of the
                                         // store; K_OWN − i: the watch's own optional app i
// Where an app stands. The phone gives an app's (cp_store_item_t.flags, bits 4…6); games and faces by their kind.
enum { CAT_ALL, CAT_OWN, CAT_WORK, CAT_HEALTH, CAT_FAITH, CAT_TOOLS, CAT_APPS, CAT_GAMES, CAT_FACES, CAT_MINE, CATS };
static const struct { const char *name; int icon; } CAT[CATS] = {
    { "All", FIG_ICON_APPS }, { "Essentials", FIG_ICON_WATCH }, { "Productivity", FIG_ICON_TIMELAPSE }, { "Health", FIG_ICON_HEART },
    { "Faith", FIG_ICON_CLEAR_NIGHT }, { "Tools", FIG_ICON_STRAIGHTEN }, { "More apps", FIG_ICON_APPS }, { "Games", FIG_ICON_TROPHY },
    { "Watch faces", FIG_ICON_WATCH }, { "Installed", FIG_ICON_CHECK },
};
typedef struct {
    fig_list_t L;
    int8_t what[ROWS];                   // the item, or K_…
    const char *part[ROWS];
} view_t;
enum { P_HERO, P_ACT, P_REMOVE, P_SHOT, P_TEXT, P_FACT };
typedef struct {
    view_t v[2];                         // the store; what a search found
    uint32_t ver, uv;
    int cat;
    char q[ONE];                         // what is looked for
    fig_list_t P;                        // the page
    uint8_t row[2 + 15 + PARTS + 3], arg[2 + 15 + PARTS + 3];
    char *words;                         // its description, cut into paragraphs
    int item;                            // the page's place in the store's list (its icon)
    int shots, nwords;
    uint32_t pver;
    bool phere;
    cp_store_item_t it;                  // the page's
    const fig_app_t *own;                // or the watch's own app the page is about
} ui_t;
static ui_t *U;
static uint32_t told;                    // the update the user has been told about (a hash of its version; kept)

static const fig_screen_t MAIN, FOUND, PAGE, UPDATE;

extern const fig_app_t *fig__app_optional(int i, bool *on);
extern bool fig__app_optional_set(const fig_app_t *app, bool on);
static bool own_on(const fig_app_t *app) { bool on = false; const fig_app_t *a; for (int i = 0; (a = fig__app_optional(i, &on)); i++) if (a == app) return on; return false; }
/// What the watch's own apps are, in the store's words.
static const struct { const char *id, *line, *more; } ABOUT[] = {
    { "music", "Find a song and play it on your phone", "Say or type a song and your phone's player starts it.\n\nThe queue is here with its covers, and so are your last searches." },
    { "calendar", "Your phone's events, day by day", "The month at a glance and the day's events under it.\n\nA tile and a value for the watch face show what comes next." },
    { "camera", "See and press your phone's camera", "What the phone's camera sees, on your wrist.\n\nPhotos with a timer, videos, zoom, the light and the front camera." },
    { "memo", "Say it or type it: a note is kept", "Notes by voice or on the keyboard, kept on the watch.\n\nYour phone turns what you say into words." },
    { "whatsapp", "Your chats, read and answered here", "The chats that reached your phone, with their last messages.\n\nAnswer by voice, on the keyboard or with a ready reply. WhatsApp stays on your phone." },
};
static const char *own_line(const fig_app_t *app, bool more)
{
    for (size_t i = 0; i < sizeof ABOUT / sizeof ABOUT[0]; i++) if (!strcmp(ABOUT[i].id, app->id)) return more ? ABOUT[i].more : ABOUT[i].line;
    return "";
}

static bool update_now(cp_update_t *u) { cp_update(u); return u->state >= CP_UP_AVAILABLE && u->version[0]; }
static int icon_of(const cp_store_item_t *t) { return t->flags & CP_APP_FACE ? FIG_ICON_WATCH : t->flags & CP_APP_GAME ? FIG_ICON_TROPHY : FIG_ICON_APPS; }
static int cat_of(const cp_store_item_t *t)
{
    static const uint8_t C_OF[8] = { CAT_APPS, CAT_WORK, CAT_HEALTH, CAT_FAITH, CAT_TOOLS, CAT_APPS, CAT_APPS, CAT_APPS };
    return t->flags & CP_APP_FACE ? CAT_FACES : t->flags & CP_APP_GAME ? CAT_GAMES : C_OF[CP_APP_CAT(t->flags)];
}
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
    else snprintf(b, n, "%s", t->about[0] ? t->about : CAT[cat_of(t)].name);
    return b;
}
/// q somewhere in s, whichever the case of its letters.
static bool holds(const char *s, const char *q)
{
    for (; *s; s++) {
        int i = 0;
        while (q[i] && tolower((uint8_t)s[i]) == tolower((uint8_t)q[i])) i++;
        if (!q[i]) return true;
    }
    return false;
}

// ----- the lists -----

/// An app: its icon round (the watch's own app's, or the store's picture px, or a glyph till that comes), its name, a line.
static void app_row(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, const fig_app_t *app, int k, int icon, const char *name, const char *sub)
{
    const fig_theme_t *th = fig_theme();
    const float cx = 20 + 36;
    int pw = 0, ph = 0; uint32_t v = 0;
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    const uint16_t *px = app ? NULL : cp_pic(CP_PIC_ICON, k, &pw, &ph, &v);
    if (app) fig_app_icon(f, a, app, cx, h / 2, 72);
    else if (px) fig__phone_image(f, a, px, pw, ph, v, cx - 36, h / 2 - 36, 72, 72, 36);
    else { fig_circle(f, cx, h / 2, 36, th->surfaceContainerHigh, a); fig_icon(f, icon, cx, h / 2, FIG_ICON_SIZE_M, th->primary, a); }
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_LABEL_MEDIUM, name, w - 136, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 108, h / 2 - 18 - l->box_h / 2, th->onSurface, a);
    l = fig_text_layer(&FIG_TYPE_LABEL_SMALL, sub, w - 136, 1, FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, 108, h / 2 + 20 - l->box_h / 2, th->onSurfaceVariant, a);
}

static void row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const view_t *V = L == &U->v[1].L ? &U->v[1] : &U->v[0];
    const fig_theme_t *th = fig_theme();
    int k = V->what[i];
    char b[64];
    if (k == K_HEAD) { fig__phone_line(&FIG_TYPE_TITLE_MEDIUM, V->part[i], f, w / 2, h / 2 + 8, w, th->onSurface, a); return; }
    if (k == K_PART) { fig_list_subheader(f, a, V->part[i], 28, h / 2); return; }
    if (k == K_NONE) { fig__phone_line(&FIG_TYPE_BODY_MEDIUM, V->part[i], f, w / 2, h / 2, w - 40, th->onSurfaceVariant, a); return; }
    if (k == K_FIND) { fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_KEYBOARD, "Search", NULL); return; }
    if (k == K_UPDATE) {
        cp_update_t u;
        update_now(&u);
        if (u.state == CP_UP_FETCHING) snprintf(b, sizeof b, "Downloading %d%%", u.pct);
        else if (u.state == CP_UP_INSTALLING) snprintf(b, sizeof b, "Installing %d%%", u.pct);
        else snprintf(b, sizeof b, "Version %s", u.version);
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
        if (app) app_row(f, a, w, h, r, pressed, app, 0, 0, app->name, on ? "Installed" : own_line(app, false));
        return;
    }
    cp_store_item_t t;
    if (!cp_store_item(k, &t)) return;
    app_row(f, a, w, h, r, pressed, NULL, k, icon_of(&t), t.name, state_words(&t, b, sizeof b));
}
static void add(view_t *V, int what, const char *part)
{
    fig_list_t *L = &V->L;
    if (L->n >= ROWS) return;
    int i = L->n++;
    const bool plain = what == K_HEAD || what == K_PART || what == K_NONE;
    V->what[i] = (int8_t)what; V->part[i] = part;
    L->h[i] = what == K_HEAD ? FIG_LIST_HEADER_H : plain ? 64 : what == K_FIND ? 96 : FIG_PHONE_ROW_H;
    L->w[i] = what == K_HEAD ? FIG_LIST_HEADER_W : FIG_ROW_W;
    L->r0[i] = plain ? 0 : FIG_RADIUS_L;
}
/// The rows of a category (or, by words, of all of them) under its name. How many.
static int section(view_t *V, int cat, const char *q)
{
    int n = 0, got = 0;
    cp_store(NULL, &n, NULL);
    const fig_app_t *app;
    bool on;
    if (cat == CAT_OWN || cat == CAT_MINE)
        for (int i = 0; (app = fig__app_optional(i, &on)); i++) {
            if (cat == CAT_MINE ? !on : q && !holds(app->name, q) && !holds(own_line(app, false), q)) continue;
            if (!got++ && !q) add(V, K_PART, CAT[cat].name);
            add(V, K_OWN - i, NULL);
        }
    for (int i = 0; i < n; i++) {
        cp_store_item_t t;
        if (!cp_store_item(i, &t)) continue;
        const int of = cat_of(&t);
        if (cat == CAT_MINE ? !(t.flags & CP_APP_INSTALLED) : of != cat) continue;
        if (q && !holds(t.name, q) && !holds(t.about, q) && !holds(CAT[of].name, q)) continue;
        if (!got++ && !q) add(V, K_PART, CAT[cat].name);
        add(V, i, NULL);
    }
    return got;
}
/// The store's items by category, what has an update first.
static void build(bool top)
{
    int n = 0;
    cp_update_t u;
    cp_store(NULL, &n, &U->ver);
    const bool up = update_now(&u);
    U->uv = u.v;
    for (int k = 0; k < 2; k++) {
        view_t *V = &U->v[k];
        const int was = V->L.n;
        V->L.n = 0;
        V->L.draw = row;
        add(V, K_HEAD, k ? U->q : U->cat == CAT_ALL ? "Store" : CAT[U->cat].name);
        int got = 0;
        if (k) for (int c = CAT_OWN; c <= CAT_FACES; c++) got += section(V, c, U->q);
        else if (U->cat == CAT_ALL) {
            add(V, K_FIND, NULL);
            if (up) add(V, K_UPDATE, NULL);
            bool named = false;
            for (int i = 0; i < n; i++) {
                cp_store_item_t t;
                if (!cp_store_item(i, &t) || !(t.flags & CP_APP_UPDATE)) continue;
                if (!named) add(V, K_PART, "Updates");
                named = true;
                add(V, i, NULL);
            }
            for (int c = CAT_OWN; c <= CAT_FACES; c++) got += section(V, c, NULL);
        } else if ((got = section(V, U->cat, NULL))) {        // (its name is the header already)
            V->L.n--;
            for (int i = 1; i < V->L.n; i++) { V->what[i] = V->what[i + 1]; V->part[i] = V->part[i + 1]; V->L.h[i] = V->L.h[i + 1]; V->L.w[i] = V->L.w[i + 1]; V->L.r0[i] = V->L.r0[i + 1]; }
        }
        if (!got) add(V, K_NONE, k ? "Nothing found" : "Nothing here yet");
        if (top || V->L.n != was) fig_list_reset(&V->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
    }
}
static bool shelf(void) { int n = 0; cp_update_t u; bool on; return cp_store(NULL, &n, NULL) == CP_DONE && (n > 0 || update_now(&u) || fig__app_optional(0, &on)); }
static void ask(void) { cp_store_ask(); cp_update_cmd(CP_UP_CHECK); }
static void enter(void)
{
    if (!U) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM);
    if (!U) return;
    U->cat = CAT_ALL;
    ask();
    build(true);
}
static view_t *view(void) { return &U->v[fig_nav_current() == &FOUND]; }
static void step(float dt)
{
    if (!U) return;
    uint32_t v;
    cp_update_t u;
    cp_store(NULL, NULL, &v);
    cp_update(&u);
    if (v != U->ver || u.v != U->uv) build(false);
    if (shelf()) fig_list_step(&view()->L, dt);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (shelf()) { fig_list_draw(&view()->L, f, a); return; }
    cp_err_t e;
    cp_state_t s = cp_store(&e, NULL, NULL);
    if (s == CP_WORKING) fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Opening the store", f, C, 290, fig_theme()->onSurface, a);
    else if (s == CP_DONE) fig__phone_page(f, a, FIG_ICON_APPS, "Nothing here yet", "What is put on the store's site shows here");
    else fig__phone_page(f, a, e == CP_ERR_OFFLINE ? FIG_ICON_SMARTPHONE : FIG_ICON_CLOUD, cp_err_title(e), cp_err_text(e));
}
static bool waiting(void) { return cp_store(NULL, NULL, NULL) == CP_WORKING; }
static void moving(const fig_xf_t *f, float a) { if (waiting()) fig_loading(f, a, C, 200, FIG_LOADING_M, false); }
static bool box(int b[4]) { return waiting() && fig_loading_box(C, 200, FIG_LOADING_M, b); }
static void press(float x, float y, bool d) { if (U && shelf()) fig_list_press(&view()->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && shelf() && fig_list_drag(&view()->L, p, axis, dy); }
static void find(const char *s)
{
    if (!U) return;
    while (*s == ' ') s++;
    size_t n = strlen(s);
    if (n > ONE - 1) { n = ONE - 1; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    while (n && s[n - 1] == ' ') n--;
    if (!n) return;
    memmove(U->q, s, n); U->q[n] = 0;
    build(true);
    if (fig_nav_top() != &FOUND) fig_nav_push(&FOUND, FIG_ENTER_PUSH);
}
static void page_open(void);
static void tap(float x, float y)
{
    view_t *V = U ? view() : NULL;
    int i = V && shelf() ? fig_list_hit(&V->L, x, y) : -1, k = i > 0 ? V->what[i] : K_HEAD;
    if (k == K_HEAD || k == K_PART || k == K_NONE) return;
    fig_sfx(FIG_SFX_CLICK);
    bool on;
    if (k == K_UPDATE) fig_nav_push(&UPDATE, FIG_ENTER_PUSH);
    else if (k == K_FIND) fig__type_words("An app, a game", "Search", find);
    else if (k <= K_OWN) { if ((U->own = fig__app_optional(K_OWN - k, &on))) page_open(); }
    else if (cp_store_item(k, &U->it)) { U->own = NULL; U->item = k; page_open(); }
}
static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    *tonal = false;
    cp_state_t s = cp_store(NULL, NULL, NULL);
    return s == CP_FAILED ? "Try again" : NULL;
}
// the categories: the top bar's blind
/// The i-th category that has something in it.
static int cat_at(int i)
{
    int n = 0;
    bool has[CATS] = { [CAT_ALL] = true }, on;
    cp_store_item_t t;
    for (int k = 0; fig__app_optional(k, &on); k++) { has[CAT_OWN] = true; if (on) has[CAT_MINE] = true; }
    cp_store(NULL, &n, NULL);
    for (int k = 0; k < n; k++) if (cp_store_item(k, &t)) { has[cat_of(&t)] = true; if (t.flags & CP_APP_INSTALLED) has[CAT_MINE] = true; }
    for (int c = 0; c < CATS; c++) if (has[c] && i-- == 0) return c;
    return -1;
}
static int cat_count(void) { int n = 0; while (cat_at(n) >= 0) n++; return n; }
static void cat_item(int i, fig_menu_item_t *o) { if ((i = cat_at(i)) < 0) return; o->label = CAT[i].name; o->icon = CAT[i].icon; o->checked = U && U->cat == i; o->apart = i == CAT_MINE; }
static void cat_pick(int i) { if (U && (i = cat_at(i)) >= 0) { U->cat = i; build(true); } }
static const fig_menu_t CATEGORIES = { .app = &SHOP_APP, .title = "Categories", .count = cat_count, .item = cat_item, .pick = cat_pick };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    if (!U || !shelf()) return NULL;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = CAT[U->cat].icon, .label = U->cat == CAT_ALL ? "Categories" : CAT[U->cat].name, .menu = &CATEGORIES } } };
    return &b;
}
static const fig_screen_t MAIN = { .name = "shop", .app = &SHOP_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving, .moving_box = box,
                                   .press = press, .tap = tap, .drag = drag, .edge_action = edge, .edge_tap = ask, .top_bar = bar };
static const fig_screen_t FOUND = { .name = "shop-found", .app = &SHOP_APP, .step = step, .draw = draw, .press = press, .tap = tap, .drag = drag };

// ----- an app's page: its icon and name, the button that gets it, its pictures, what it does -----

static const fig_app_t *app_of(const char *id) { for (int i = 0; i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i); return NULL; }
static bool page_here(void) { return U->own ? own_on(U->own) : U->it.flags & CP_APP_INSTALLED && !(U->it.flags & CP_APP_UPDATE); }
/// What its button says now. NULL: it does nothing (an installed face is picked by holding the face).
static const char *page_act(char *b, size_t n)
{
    int pct = 0;
    if (U->own) return own_on(U->own) ? "Open" : "Get";
    if (coming(U->it.id, &pct)) { snprintf(b, n, pct ? "Installing %d%%" : "Getting it", pct); return b; }
    if (U->it.flags & CP_APP_UPDATE) return "Update";
    if (!(U->it.flags & CP_APP_INSTALLED)) return "Get";
    const fig_app_t *app = app_of(U->it.id);
    return !(U->it.flags & CP_APP_FACE) && app && app->on_open ? "Open" : NULL;
}
static void p_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    const fig_theme_t *th = fig_theme();
    char b[64], id[16];
    const int k = U->row[i], n = U->arg[i];
    if (k == P_HERO) {
        cp_err_t e;
        const bool bad = !U->own && cp_store_got(&e, NULL, id) == CP_FAILED && !strcmp(id, U->it.id);
        if (U->own) fig_app_icon(f, a, U->own, w / 2, 54, 108);
        else {
            int pw = 0, ph = 0; uint32_t v = 0;
            const uint16_t *px = cp_pic(CP_PIC_ICON, U->item, &pw, &ph, &v);
            if (px) fig__phone_image(f, a, px, pw, ph, v, w / 2 - 54, 0, 108, 108, 54);
            else { fig_circle(f, w / 2, 54, 54, th->surfaceContainerHigh, a); fig_icon(f, icon_of(&U->it), w / 2, 54, FIG_ICON_SIZE_L, th->primary, a); }
        }
        fig__phone_line(&FIG_TYPE_TITLE_LARGE, U->own ? U->own->name : U->it.name, f, w / 2, 140, w, th->onSurface, a);
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, bad ? cp_err_text(e) : page_here() && !U->own && U->it.flags & CP_APP_FACE ? "Hold the watch face to pick it"
                                                   : U->own ? own_line(U->own, false) : U->it.about, w, 2, FIG_TEXT_CENTER);
        if (l) fig_layer(l, f, w / 2 - l->box_w / 2, 164, bad ? th->error : th->onSurfaceVariant, a);
    } else if (k == P_ACT) {
        const char *s = page_act(b, sizeof b);
        int pct = 0;
        if (!s) s = "On your watch";
        const bool going = !U->own && coming(U->it.id, &pct), on = page_here();
        fig_rrect(f, 0, 0, w, h, r, going || on ? th->primaryContainer : th->primary, a);
        if (going && pct > 0) fig_rrect(f, 0, 0, fmaxf(2 * r, w * (float)pct / 100), h, r, fig_color_mix(th->primaryContainer, th->primary, 0.35f), a);
        if (pressed && !going) fig_rrect(f, 0, 0, w, h, r, th->onPrimary, a * FIG_STATE_PRESSED);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, s, f, w / 2, h / 2, going || on ? th->onPrimaryContainer : th->onPrimary, a);
    } else if (k == P_REMOVE) {
        const fig_button_t o = { .icon = -1, .label = "Remove", .sub = "What it saved stays", .kind = FIG_BTN_CONTAINER };
        fig_button_draw(f, a, &o, 0, 0, w, h, r, 1, pressed);
    } else if (k == P_SHOT) {
        int pw = 0, ph = 0; uint32_t v = 0;
        const uint16_t *px = cp_pic(CP_PIC_SHOT, n, &pw, &ph, &v);
        if (px) fig__phone_image(f, a, px, pw, ph, v, 0, 0, w, h, h / 2);
        else fig_circle(f, w / 2, h / 2, h / 2, th->surfaceContainer, a);
    } else if (k == P_TEXT) {
        const char *s = U->words;
        for (int p = 0; p < n; p++) s += strlen(s) + 1;
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, s, w, 12, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, 0, (h - l->box_h) / 2, th->onSurface, a);
    } else {
        if (n == 0) snprintf(b, sizeof b, "%s", U->own ? CAT[CAT_OWN].name : CAT[cat_of(&U->it)].name);
        else if (U->own) snprintf(b, sizeof b, "Comes with VeloOS");
        else snprintf(b, sizeof b, "%u KB", U->it.kb);
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, n ? "Size" : "Category", f, w / 2, h / 2 - 18, th->onSurfaceVariant, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, b, f, w / 2, h / 2 + 18, th->onSurface, a);
    }
}
static void p_add(int k, int arg, float w, float h, float r)
{
    fig_list_t *L = &U->P;
    const int i = L->n++;
    U->row[i] = (uint8_t)k; U->arg[i] = (uint8_t)arg;
    L->w[i] = w; L->h[i] = h; L->r0[i] = r;
}
static void p_build(bool top)
{
    fig_list_t *L = &U->P;
    const int was = L->n;
    const char *text = "";
    if (U->own) { text = own_line(U->own, true); U->shots = 0; }
    else cp_store_more(&text, &U->shots);
    if (!text[0] || !strcmp(text, " ")) text = U->own ? "" : U->it.about;
    heap_caps_free(U->words);
    U->nwords = 0;
    const size_t n = strlen(text);
    if (n && (U->words = heap_caps_malloc(n + 2, MALLOC_CAP_SPIRAM))) {   // its paragraphs, a 0 after each
        char *o = U->words;
        for (const char *s = text; *s && U->nwords < PARTS; U->nwords++) {
            while (*s == '\n') s++;
            while (*s && !(s[0] == '\n' && s[1] == '\n')) *o++ = *s++;
            *o++ = 0;
            while (*s == '\n') s++;
        }
    } else U->words = NULL;
    U->phere = page_here();
    cp_store(NULL, NULL, &U->pver);
    L->n = 0; L->draw = p_row;
    p_add(P_HERO, 0, 360, 226, 0);
    p_add(P_ACT, 0, 300, 96, 48);
    if (U->own && U->phere) p_add(P_REMOVE, 0, FIG_ROW_W, 104, FIG_RADIUS_L);
    for (int i = 0; i < U->shots && i < 15; i++) p_add(P_SHOT, i, 300, 300, 150);
    const char *s = U->words;
    for (int i = 0; i < U->nwords; i++, s += strlen(s) + 1) {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, s, 372, 12, FIG_TEXT_LEFT);
        p_add(P_TEXT, i, 372, (l ? l->box_h : 40) + 16, 0);
    }
    p_add(P_FACT, 0, 320, 84, 0);
    p_add(P_FACT, 1, 320, 84, 0);
    if (top || L->n != was) fig_list_reset(L, 44, FIG_LIST_PAD_BOTTOM, false);
}
static void page_open(void)
{
    if (!U->own) cp_store_about(U->it.id);
    p_build(true);
    fig_nav_push(&PAGE, FIG_ENTER_PUSH);
}
static void p_step(float dt)
{
    if (!U) return;
    uint32_t v;
    cp_store(NULL, NULL, &v);
    if (v != U->pver || U->phere != page_here()) {
        cp_store_item_t t;               // (its flags change as it installs)
        for (int i = 0; !U->own && cp_store_item(i, &t); i++) if (!strcmp(t.id, U->it.id)) U->it = t;
        p_build(false);
    }
    fig_list_step(&U->P, dt);
}
static void p_draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->P, f, a); }
static void p_press(float x, float y, bool d) { if (U) fig_list_press(&U->P, x, y, d); }
static bool p_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && fig_list_drag(&U->P, p, axis, dy); }
static void p_tap(float x, float y)
{
    const int i = U ? fig_list_hit(&U->P, x, y) : -1, k = i < 0 ? P_HERO : U->row[i];
    if (k == P_REMOVE) { fig_sfx(FIG_SFX_CLICK); fig__app_optional_set(U->own, false); return; }
    char b[32];
    if (k != P_ACT || !page_act(b, sizeof b) || (!U->own && coming(U->it.id, NULL))) return;
    fig_sfx(FIG_SFX_CLICK);
    if (page_here()) {
        const fig_app_t *app = U->own ? U->own : app_of(U->it.id);
        if (app && app->on_open) { fig_nav_jump(NULL); app->on_open(); }
    } else if (U->own) {
        if (fig__app_optional_set(U->own, true)) fig_confirm_show(true, "Installed", &SHOP_APP);
        else fig_confirm_show(false, "No room for more apps", &SHOP_APP);
    } else if (cp_store_get(U->it.id) == FIG_ERR_BUSY) fig_confirm_show(false, "One at a time", &SHOP_APP);
}
static const fig_screen_t PAGE = { .name = "shop-page", .app = &SHOP_APP, .step = p_step, .draw = p_draw, .press = p_press, .tap = p_tap, .drag = p_drag };

// ----- the watch's own update: words in the middle, how far round the rim -----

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
    heap_caps_free(U->words);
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
