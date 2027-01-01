// The launcher's groups and what a long press on one of its apps offers.
//
// A group is a name and up to GAPPS apps' ids; the launcher (sys/launcher.c) shows it as one icon in the place of its first
// app, and its page (FIG_SCREEN_GROUP) holds them, three a row. An app is in one group at most. An id whose app isn't there now
// (removed from the watch) is kept: it is back in its group when it is installed again. A group with no app left is gone.
// Kept in the apps' store (an installed app can't have this owner's name), as one record: a setting holds 63 bytes on the watch.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fig_os.h"
#include "figos.h"
#include "fig_list.h"
#include "fig_store_int.h"
#include "fig_wasm.h"
#include "groups.h"
#include "recovery.h"
#include "store.h"
#include "voice_ui.h"
#include "widgets.h"

#define C FIG_REF_C
#define OWNER "figos.groups"
#define KEY "groups"
#define VERSION 1
#define GAPPS 16
#define NAME_B 24
typedef struct { char name[NAME_B], id[GAPPS][FIG_APP_ID_MAX + 1]; } group_t;
typedef struct { uint8_t version, n, pad[2]; group_t g[FIG_GROUPS]; } groups_t;
_Static_assert(sizeof(groups_t) <= FSTORE_VALUE_MAX, "one record of the store holds them");

extern bool fig__screen_mem(void *pp, size_t n, const fig_screen_t *s);
extern bool fig__app_optional_set(const fig_app_t *app, bool on);
static groups_t *Gr;                         // PSRAM
uint32_t fig__groups_version;                // bumps when a group or the apps' list changed here

static groups_t *all(void)
{
    if (Gr) return Gr;
    Gr = heap_caps_calloc(1, sizeof *Gr, MALLOC_CAP_SPIRAM);
    if (!Gr) return NULL;
    struct fstore *st = fig__store();
    if (!st || fstore_get(st, OWNER, KEY, Gr, sizeof *Gr) != (int)sizeof *Gr || Gr->version != VERSION || Gr->n > FIG_GROUPS) memset(Gr, 0, sizeof *Gr);
    Gr->version = VERSION;
    for (int i = 0; i < Gr->n; i++) {
        Gr->g[i].name[NAME_B - 1] = 0;
        for (int k = 0; k < GAPPS; k++) Gr->g[i].id[k][FIG_APP_ID_MAX] = 0;
    }
    return Gr;
}
static bool save(void)
{
    fig__groups_version++;
    fstore_op_t op = { FSTORE_PUT, KEY, Gr, sizeof *Gr };
    struct fstore *st = fig__store();
    const bool ok = st && fstore_commit(st, OWNER, 8192, &op, 1) == FIG_OK;
    if (!ok) ESP_LOGW("groups", "not saved: they last till a restart");
    return ok;
}

static const fig_app_t *app_by_id(const char *id)
{
    for (int i = 0; id[0] && i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return fig_app_at(i)->on_open ? fig_app_at(i) : NULL;
    return NULL;
}
int fig__group_count(void) { const groups_t *g = all(); return g ? g->n : 0; }
const char *fig__group_name(int g) { return Gr && g >= 0 && g < Gr->n ? Gr->g[g].name : ""; }
int fig__group_of(const fig_app_t *app)
{
    const groups_t *t = all();
    for (int i = 0; t && app && i < t->n; i++) for (int k = 0; k < GAPPS; k++) if (!strcmp(t->g[i].id[k], app->id)) return i;
    return -1;
}
const fig_app_t *fig__group_app(int g, int k)
{
    if (!Gr || g < 0 || g >= Gr->n) return NULL;
    for (int i = 0; i < GAPPS; i++) { const fig_app_t *a = app_by_id(Gr->g[g].id[i]); if (a && k-- == 0) return a; }
    return NULL;
}
int fig__group_apps(int g) { int n = 0; while (fig__group_app(g, n)) n++; return n; }

static void drop_group(int g)
{
    memmove(Gr->g + g, Gr->g + g + 1, sizeof(group_t) * (size_t)(Gr->n - g - 1));
    memset(&Gr->g[--Gr->n], 0, sizeof(group_t));
}
/// Out of its group, and the group with it when that was its last.
static void take_out(const fig_app_t *app)
{
    const int g = fig__group_of(app);
    if (g < 0) return;
    int left = 0;
    for (int k = 0; k < GAPPS; k++) { if (!strcmp(Gr->g[g].id[k], app->id)) memset(Gr->g[g].id[k], 0, sizeof Gr->g[g].id[k]); left += Gr->g[g].id[k][0] != 0; }
    if (!left) drop_group(g);
}
static int room(int g) { for (int k = 0; k < GAPPS; k++) if (!Gr->g[g].id[k][0]) return k; return -1; }
static void put_in(const fig_app_t *app, int g)
{
    const int k = room(g);
    if (k >= 0) snprintf(Gr->g[g].id[k], sizeof Gr->g[g].id[k], "%s", app->id);
}
/// A name as a group keeps it: no half of a letter at its end.
static void name_set(group_t *g, const char *name)
{
    size_t n = strlen(name);
    if (n >= NAME_B) { n = NAME_B - 1; while (n && ((uint8_t)name[n] & 0xC0) == 0x80) n--; }
    memset(g->name, 0, sizeof g->name);
    memcpy(g->name, name, n);
}

// ----- a group's icon: a disc with its first four apps on it -----

void fig__group_icon(const fig_xf_t *f, float a, int g, float cx, float cy, float d, float dim)
{
    const fig_color_t c = fig_theme()->surfaceContainerHigh;
    fig_circle(f, cx, cy, d / 2, fig_color_dim(c, dim), a);
    const int n = fig__group_apps(g);
    const float s = d * (n == 1 ? 0.56f : 0.36f), o = d * 0.195f;
    for (int k = 0; k < 4 && k < n; k++) {
        const fig_app_t *app = fig__group_app(g, k);
        const float x = n == 1 ? cx : cx + (k & 1 ? o : -o), y = n <= 2 ? cy : cy + (k & 2 ? o : -o);
        fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
        fig_app_icon_dim(f, a, app, x, y, s, dim);
        fig__set_theme(NULL);
    }
}

// ----- what both pages are: a list -----

#define ROWS 24
typedef struct { fig_list_t L; fig_button_t b[ROWS]; char sub[ROWS][24]; int what[ROWS]; char head[32]; } page_t;
static void page_lay(page_t *P, int n, fig_item_fn draw)
{
    P->L.n = n; P->L.draw = draw; P->L.ctx = P;
    P->L.h[0] = FIG_LIST_HEADER_H; P->L.w[0] = FIG_LIST_HEADER_W; P->L.r0[0] = 0;
    for (int i = 1; i < n; i++) { P->L.w[i] = FIG_ROW_W; P->L.r0[i] = FIG_RADIUS_L; if (P->what[i] >= 0) P->L.h[i] = (int16_t)fig_button_height(&P->b[i], FIG_ROW_W); }
    fig_list_reset(&P->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

// ----- a long press on an app: what can be done with it -----

enum { M_OPEN, M_ADD, M_OUT, M_ABOUT, M_REMOVE, M_NEW, M_TYPE, M_GROUP = 32, M_NAME = 64 };
static page_t *Mn;
static const fig_app_t *of;                  // whose (NULL: Settings)
static float ofX, ofY, ofR;                  // its icon, where the app grows from
static bool leave;                           // done: back to where it was held, once nothing moves
static const char *const NAMES[] = { "Favourites", "Games", "Health", "Media", "Tools", "Work" };
extern const fig_screen_t FIG_SCREEN_ABOUT;
static const fig_screen_t MENU;

static bool optional(const fig_app_t *app) { return app && app->optional; }
static bool removable(const fig_app_t *app) { return app && (fig__wasm_is(app) || optional(app)); }

static void menu_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    page_t *P = L->ctx;
    if (i == 0) fig_layer(fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, P->head, (int)w, 1, FIG_TEXT_CENTER), f, 0, 32, fig_theme()->onBackground, a);
    else fig_button_draw(f, a, &P->b[i], 0, 0, w, h, r, 1, pressed);
}
static int row(page_t *P, int n, int what, int icon, const char *label, const char *sub)
{
    if (n >= ROWS) return n;
    snprintf(P->sub[n], sizeof P->sub[n], "%s", sub ? sub : "");
    P->b[n] = (fig_button_t){ .icon = icon, .label = label, .sub = P->sub[n][0] ? P->sub[n] : NULL };
    P->what[n] = what;
    return n + 1;
}
static void names_page(void)
{
    int n = 1;
    snprintf(Mn->head, sizeof Mn->head, "New group");
    for (int i = 0; i < (int)(sizeof NAMES / sizeof NAMES[0]); i++) {
        bool had = false;
        for (int g = 0; g < fig__group_count(); g++) had |= !strcmp(fig__group_name(g), NAMES[i]);
        if (!had) n = row(Mn, n, M_NAME + i, FIG_ICON_APPS, NAMES[i], NULL);
    }
    n = row(Mn, n, M_TYPE, FIG_ICON_KEYBOARD, "Another name", NULL);
    page_lay(Mn, n, menu_item);
}
static void groups_page(void)
{
    int n = 1;
    snprintf(Mn->head, sizeof Mn->head, "Add to");
    for (int g = 0; g < fig__group_count(); g++) {
        char s[24];
        const int k = fig__group_apps(g);
        snprintf(s, sizeof s, room(g) < 0 ? "Full" : k == 1 ? "1 app" : "%d apps", k);
        n = row(Mn, n, M_GROUP + g, FIG_ICON_APPS, fig__group_name(g), s);
    }
    if (fig__group_count() < FIG_GROUPS) n = row(Mn, n, M_NEW, FIG_ICON_ADD, "New group", NULL);
    page_lay(Mn, n, menu_item);
}
static void menu_enter(void)
{
    leave = false;
    if (!fig__screen_mem(&Mn, sizeof *Mn, &MENU)) return;
    int n = 1;
    snprintf(Mn->head, sizeof Mn->head, "%s", of ? of->name : "Settings");
    n = row(Mn, n, M_OPEN, FIG_ICON_OPEN_IN_NEW, "Open", NULL);
    if (of && fig__group_of(of) >= 0) n = row(Mn, n, M_OUT, FIG_ICON_REMOVE, "Remove from group", fig__group_name(fig__group_of(of)));
    else if (of) n = row(Mn, n, M_ADD, FIG_ICON_ADD, "Add to group", NULL);
    n = row(Mn, n, M_ABOUT, FIG_ICON_INFO, "About", NULL);
    if (removable(of)) n = row(Mn, n, M_REMOVE, FIG_ICON_CLOSE, "Uninstall", NULL);
    page_lay(Mn, n, menu_item);
}
static void menu_step(float dt)
{
    if (!Mn) return;
    fig_list_step(&Mn->L, dt);
    if (leave && fig_nav_top() == &MENU && !fig_nav_moving()) { leave = false; fig_nav_back(); }
}
static void said(const char *done) { leave = true; fig_confirm_show(true, done, NULL); }
static void add_to(int g)
{
    if (!of) return;
    take_out(of);
    put_in(of, g);
    save();
    char s[40];
    snprintf(s, sizeof s, "In %s", fig__group_name(g));
    said(s);
}
static void new_group(const char *name)
{
    if (!Gr || !of || Gr->n >= FIG_GROUPS) return;
    for (int g = 0; g < Gr->n; g++) if (!strcmp(Gr->g[g].name, name) && room(g) >= 0) { add_to(g); return; }   // (that one, not two alike)
    take_out(of);
    name_set(&Gr->g[Gr->n++], name);
    add_to(Gr->n - 1);
}
static void remove_yes(void *ctx)
{
    (void)ctx;
    const fig_app_t *app = of;
    if (!removable(app)) return;
    char id[FIG_APP_ID_MAX + 1];
    snprintf(id, sizeof id, "%s", app->id);
    of = NULL;
    bool ok;
    if (fig__wasm_is(app)) { const char *why = fig__wasm_uninstall(id); ok = !why; if (why) ESP_LOGW("groups", "%s: %s", id, why); }
    else ok = fig__app_optional_set(app, false);
    fig__groups_version++;
    leave = true;
    fig_confirm_show(ok, ok ? "Uninstalled" : "It couldn't be removed", NULL);
}
static void menu_tap(float x, float y)
{
    const int i = Mn && !leave ? fig_list_hit(&Mn->L, x, y) : -1;
    if (i < 1 || i >= Mn->L.n) return;
    const int k = Mn->what[i];
    if (k >= M_GROUP && k < M_NAME && room(k - M_GROUP) < 0) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_sfx(FIG_SFX_CLICK);
    if (k == M_OPEN) {                                       // (back from it is where it was held, not here)
        extern void fig__nav_pop_now(void);
        fig__nav_pop_now();
        fig_nav_open_from(ofX, ofY, ofR);
        if (of) of->on_open(); else fig_nav_push(&FIG_SCREEN_SETTINGS, FIG_ENTER_PUSH);
        fig_nav_open_from(0, 0, 0);
    }
    else if (k == M_ADD) { if (fig__group_count()) groups_page(); else names_page(); }
    else if (k == M_OUT) { take_out(of); save(); said("Removed"); }
    else if (k == M_ABOUT) { extern void fig__app_page(const fig_app_t *app); if (of) fig__app_page(of); else fig_nav_push(&FIG_SCREEN_ABOUT, FIG_ENTER_PUSH); }
    else if (k == M_REMOVE) {
        char t[48];
        snprintf(t, sizeof t, "Uninstall %.30s?", of->name);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = t, .on_confirm = remove_yes,
                                       .text = optional(of) ? "What it saved stays on the watch." : "What it saved goes with it." });
    }
    else if (k == M_NEW) names_page();
    else if (k == M_TYPE) fig__type_words("Group's name", "Save", new_group);
    else if (k >= M_NAME) new_group(NAMES[k - M_NAME]);
    else add_to(k - M_GROUP);
}
static void menu_draw(const fig_xf_t *f, float a) { if (Mn) fig_list_draw(&Mn->L, f, a); }
static void menu_press(float x, float y, bool d) { if (Mn) fig_list_press(&Mn->L, x, y, d); }
static bool menu_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return Mn ? fig_list_drag(&Mn->L, p, axis, dy) : false; }
static const fig_screen_t MENU = { .name = "app menu", .enter = menu_enter, .step = menu_step, .draw = menu_draw, .press = menu_press,
                                   .tap = menu_tap, .drag = menu_drag };

void fig__app_menu(const fig_app_t *app, float cx, float cy, float r)
{
    extern void fig__nav_touch_taken(void);
    if (fig_nav_moving() || fig_dialog_any()) return;
    all();
    of = app; ofX = cx; ofY = cy; ofR = r;
    fig_sfx(FIG_SFX_CLICK);
    fig__nav_touch_taken();                                  // (the long press's own lift is no tap)
    fig_nav_open_from(cx, cy, r);
    fig_nav_push(&MENU, FIG_ENTER_PUSH);
    fig_nav_open_from(0, 0, 0);
}

// ----- a group's page -----

#define ICON 112.0f
#define STEP_X 130.0f
enum { G_RENAME = 1, G_UNGROUP };            // (an icons' row: −1)
static page_t *Gp;
static int shown;                            // which group
static char shownName[NAME_B];               // (another may have its number once one went)
static uint32_t shownAt;                     // fig__groups_version as the page was laid out
static int held = -1;                        // the app under the finger
static double heldAt;
const fig_screen_t FIG_SCREEN_GROUP;

static float col_x(int c, int n) { return FIG_ROW_W / 2 + (c - (n - 1) / 2.0f) * STEP_X; }
static int in_row(int r, int n) { const int left = n - r * 3; return left < 3 ? left : 3; }
static void group_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    page_t *P = L->ctx;
    if (i == 0 || P->what[i] >= 0) { menu_item(L, i, f, a, w, h, r, pressed); return; }
    const int n = in_row(i - 1, fig__group_apps(shown));
    for (int c = 0; c < n; c++) {
        const int k = (i - 1) * 3 + c;
        const fig_app_t *app = fig__group_app(shown, k);
        if (!app) continue;
        fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
        fig_app_icon(f, a, app, col_x(c, n), h / 2, ICON);
        fig__set_theme(NULL);
        if (pressed && held == k) fig_circle(f, col_x(c, n), h / 2, ICON / 2, fig_theme()->onSurface, a * FIG_STATE_PRESSED);
    }
}
static void group_lay(void)
{
    const int rows = (fig__group_apps(shown) + 2) / 3;
    int n = 1;
    snprintf(Gp->head, sizeof Gp->head, "%s", fig__group_name(shown));
    for (int r = 0; r < rows; r++, n++) { Gp->what[n] = -1; Gp->L.h[n] = 120; }
    n = row(Gp, n, G_RENAME, FIG_ICON_EDIT, "Rename", NULL);
    n = row(Gp, n, G_UNGROUP, FIG_ICON_GRID, "Ungroup", NULL);
    shownAt = fig__groups_version;
    snprintf(shownName, sizeof shownName, "%s", fig__group_name(shown));
    page_lay(Gp, n, group_item);
}
static void group_enter(void) { held = -1; if (fig__screen_mem(&Gp, sizeof *Gp, &FIG_SCREEN_GROUP)) group_lay(); }
/// The app at a point of the page (−1: none), and where its icon is now.
static int group_at(float x, float y, float *cx, float *cy, float *cr)
{
    extern bool fig__list_row(fig_list_t *L, int i, float box[4]);
    const int i = Gp ? fig_list_hit(&Gp->L, x, y) : -1;
    float b[4];
    if (i < 1 || Gp->what[i] >= 0 || !fig__list_row(&Gp->L, i, b)) return -1;
    const float s = b[2] / FIG_ROW_W;
    const int n = in_row(i - 1, fig__group_apps(shown));
    for (int c = 0; c < n; c++) {
        *cx = b[0] + col_x(c, n) * s; *cy = b[1] + b[3] / 2; *cr = ICON / 2 * s;
        if (hypotf(x - *cx, y - *cy) <= *cr + 6) return (i - 1) * 3 + c;
    }
    return -1;
}
static float heldX, heldY;
static void group_step(float dt)
{
    if (!Gp) return;
    if (shownAt != fig__groups_version && fig_nav_top() == &FIG_SCREEN_GROUP && !fig_nav_moving()) {
        shown = -1;
        for (int g = 0; g < fig__group_count(); g++) if (!strcmp(fig__group_name(g), shownName)) shown = g;
        if (!fig__group_apps(shown)) { fig_nav_back(); return; }
        group_lay();
    }
    fig_list_step(&Gp->L, dt);
    if (Gp->L.pressed < 1) held = -1;
    float x, y, r;
    if (held >= 0 && fig_now() - heldAt >= FIG_HOLD_S && group_at(heldX, heldY, &x, &y, &r) == held) {
        const fig_app_t *app = fig__group_app(shown, held);
        held = Gp->L.pressed = -1;
        if (app) fig__app_menu(app, x, y, r);
    }
}
static void group_draw(const fig_xf_t *f, float a) { if (Gp) fig_list_draw(&Gp->L, f, a); }
static void group_press(float x, float y, bool d)
{
    if (!Gp) return;
    float cx, cy, r;
    fig_list_press(&Gp->L, x, y, d);
    held = d && Gp->L.pressed >= 1 ? group_at(x, y, &cx, &cy, &r) : -1;
    heldX = x; heldY = y; heldAt = fig_now();
    if (held < 0 && Gp->L.pressed >= 1 && Gp->what[Gp->L.pressed] < 0) Gp->L.pressed = -1;
}
static void renamed(const char *name)
{
    if (!Gr || shown < 0 || shown >= Gr->n) return;
    for (int g = 0; g < Gr->n; g++) if (g != shown && !strcmp(Gr->g[g].name, name)) { fig_sfx(FIG_SFX_FAILURE); return; }
    name_set(&Gr->g[shown], name);
    snprintf(shownName, sizeof shownName, "%s", Gr->g[shown].name);
    save();
}
static void ungroup(void *ctx)
{
    (void)ctx;
    if (!Gr || shown < 0 || shown >= Gr->n) return;
    drop_group(shown);
    save();                                                  // (the page goes: group_step)
}
static void group_tap(float x, float y)
{
    float cx, cy, r;
    const int k = group_at(x, y, &cx, &cy, &r), i = Gp ? fig_list_hit(&Gp->L, x, y) : -1;
    if (k >= 0) {
        const fig_app_t *app = fig__group_app(shown, k);
        if (!app) return;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_open_from(cx, cy, r);
        app->on_open();
        fig_nav_open_from(0, 0, 0);
    }
    else if (i >= 1 && Gp->what[i] == G_RENAME) { fig_sfx(FIG_SFX_CLICK); fig__type_words("Group's name", "Save", renamed); }
    else if (i >= 1 && Gp->what[i] == G_UNGROUP) {
        fig_sfx(FIG_SFX_CLICK);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_GRID, .title = "Ungroup these apps?", .text = "They go back among the others.", .on_confirm = ungroup });
    }
}
static bool group_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return Gp ? fig_list_drag(&Gp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_GROUP = { .name = "group", .enter = group_enter, .step = group_step, .draw = group_draw, .press = group_press,
                                        .tap = group_tap, .drag = group_drag };

void fig__group_open(int g, float cx, float cy, float r)
{
    shown = g;
    fig_nav_open_from(cx, cy, r);
    fig_nav_push(&FIG_SCREEN_GROUP, FIG_ENTER_PUSH);
    fig_nav_open_from(0, 0, 0);
}
