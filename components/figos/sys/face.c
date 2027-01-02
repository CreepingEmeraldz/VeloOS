// The watch faces (design/os/face-model.md): four faces after the Pixel Device 4
// defaults (Modular, the default; Bold; Companion, the face with an app's hero, offered only when an app has one; Card,
// after "Reveal"), typed complication data from registered providers, the renderers that fit any data into its slot,
// the digit roll on the minute, the wake motion, the ongoing-activity chip at 6 o'clock, the face picker (long press)
// and the slot editor with its provider list.
//
// Cost (design/os/performance.md): a face is drawn from state only, so the frame loop's probe skips every frame
// between minutes. What changes the frame: the minute (the digit roll: the time's box), a value (its slot), a running
// countdown's slot (once a second), the ongoing chip's turning ring (64 × 64 px a frame), the hero while it animates
// (its box), the picker and the editor while they move.
#include "sem.h"
#include "fig_os.h"
#include "fig_wasm.h"
#include "phone_ui.h"
#include "wall.h"
#include "face.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../core/lz.h"
#include "esp_heap_caps.h"
#include "fig_store.h"
#include "esp_log.h"
#include "fig_home.h"
#include "fig_notify.h"
#include "figos.h"
#include "fig_list.h"
#include "shapes.h"
#include "widgets.h"
#include "fig_dialog.h"
#include "fig_clock.h"
#include "recovery.h"
#include "fig_wasm.h"

extern const fig_screen_t FIG_SCREEN_FACE;

#define C 233.0f
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// ===== the face colour (one per face: the date chip, arcs, icons, Bold's numerals; the rest near-white on black) =====
// Tones of the seed (material-color-utilities HCT, as faces.js applyColour): accent 80/40, bold 90/34, chip 24/14,
// onChip 92/14, track 24/8, disk 12/6, disk2 17/8, ink 96/6, dim 70/8 (tone/chroma); generated with the prototype's MCU.
// The warm ones' track and discs are plain grey (chroma 0): a red or orange hue reads brown at those tones.
// seed: the shipped scheme the system's screens take with it (fig__face_seed).
enum { FC_ACCENT, FC_BOLD, FC_CHIP, FC_ONCHIP, FC_TRACK, FC_DISK, FC_DISK2, FC_INK, FC_DIM, FC_N };
static const struct { const char *name; uint32_t seed, c[FC_N]; } PALS[] = {
    { "lavender", 0x8858f8, { 0xd0bcff, 0xe9ddff, 0x3c3747, 0xeee4fb, 0x3b3840, 0x211f24, 0x2b2931, 0xf8f2fa, 0xafa9b4 } },
    { "sky", 0x9bc2e5, { 0x90cdff, 0xcce5ff, 0x2e3b46, 0xdceaf9, 0x343a40, 0x1c2024, 0x252b30, 0xf1f4f9, 0xa6acb3 } },
    { "amber", 0xf3ae07, { 0xf2be61, 0xffdea9, 0x443721, 0xfbe5c6, 0x393939, 0x1f1f1f, 0x2a2a2a, 0xfdf2e5, 0xb6a999 } },
    { "coral", 0xfa674f, { 0xffb4a6, 0xffdad4, 0x4c332f, 0xffe2dd, 0x393939, 0x1f1f1f, 0x2a2a2a, 0xfff0ee, 0xbca7a3 } },
    { "mint", 0x8ad7a7, { 0x8ad7a7, 0xb2f1c7, 0x2c3d32, 0xd9eddd, 0x333b35, 0x1b211d, 0x242c26, 0xf0f5ee, 0xa5ada5 } },
    { "rose", 0xffb0cf, { 0xffb0cf, 0xffd9e5, 0x49333b, 0xffe0ea, 0x393939, 0x1f1f1f, 0x2a2a2a, 0xfff0f3, 0xb9a7ac } },
};
#define NCOL ((int)(sizeof PALS / sizeof PALS[0]))
static fig_color_t FC[FC_N], ERR, TER;

/// The palettes a face offers in the editor: a colour each, the one picked (−1: not read from the settings yet), and
/// whether it's still to be saved (as the editor goes).
#define NPAL 8
typedef struct { int np, pal; bool save; fig_color_t sw[NPAL]; } pal_t;

// ===== providers: the apps' (fig_app_t.complications), the system's, and the old calls' (shims) =====

typedef struct { const fig_comp_provider_t *p; const fig_app_t *app; } reg_t;
#define MAXPROV 32
static reg_t *reg;                 // [MAXPROV], PSRAM
static int nreg = -1, regApps = -1;
static uint32_t regVer;                // bumps when the registry is rebuilt (assignments are resolved again)

// sys.battery: the battery as short text ("82%") or a ranged value; the bolt while charging; error at ≤ 15 %
extern const fig_screen_t FIG_SCREEN_BATTERY;
static bool battery_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    bool usb = false, charging = false;
    int b = board_battery(&usb, &charging);
    if (!(board_caps() & BOARD_CAP_BATTERY)) { d->type = FIG_COMP_EMPTY; return true; }   // no battery: the slot goes
    if (b < 0) return false;
    if (b > 100) b = 100;
    snprintf(d->text, sizeof d->text, "%d%%", b);
    d->icon = charging ? FIG_ICON_BOLT : FIG_ICON_BATTERY;
    d->value = (float)b; d->min = 0; d->max = 100;
    d->tint = b <= 15 && !charging ? FIG_TINT_ERROR : FIG_TINT_NORMAL;
    snprintf(d->desc, sizeof d->desc, "Battery %d%%%s", b, charging ? ", charging" : "");
    (void)type;
    return true;
}
static void battery_tap(void) { fig_nav_push(&FIG_SCREEN_BATTERY, FIG_ENTER_PUSH); }
static const fig_comp_provider_t SYS_BATTERY = { .id = "sys.battery", .name = "Battery",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT) | FIG_COMP_T(FIG_COMP_RANGED_VALUE), .get = battery_get, .on_tap = battery_tap };

// sys.date: the day of the month under its weekday
extern const fig_screen_t FIG_SCREEN_DATETIME;
static bool date_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    static const char DAYS[7][4] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    time_t t = time(NULL);
    struct tm tm;
    if (t < FIG_CLOCK_MIN) return false;
    localtime_r(&t, &tm);
    snprintf(d->text, sizeof d->text, "%d", tm.tm_mday);
    snprintf(d->title, sizeof d->title, "%s", DAYS[tm.tm_wday]);
    snprintf(d->desc, sizeof d->desc, "%s %d", d->title, tm.tm_mday);
    return true;
}
static void date_tap(void) { fig_nav_push(&FIG_SCREEN_DATETIME, FIG_ENTER_PUSH); }
static const fig_comp_provider_t SYS_DATE = { .id = "sys.date", .name = "Date", .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT),
    .get = date_get, .on_tap = date_tap };

// app shortcuts (API 1.6, Wear's "App shortcut"): for each app with artwork (fig_app_t.icon_image), "<app>.app", a
// SMALL_IMAGE of its icon; a tap opens it (the provider has no on_tap: the app's on_open, grown out of the slot). An app
// with a provider of its own by that id (Heart rate: the last reading) has that in the shortcut's place
#define NSHORT 8
static struct short_s { const fig_app_t *app; char id[32]; fig_comp_provider_t p; } *shorts;   // [NSHORT], PSRAM
static int nshort;
static void short_draw(const fig_xf_t *f, float a, float cx, float cy, float d, const void *ctx)
{
    const fig_app_t *app; memcpy(&app, ctx, sizeof app);
    fig_app_icon(f, a, app, cx, cy, d);
}
static bool short_fill(int i, fig_comp_data_t *d)
{
    d->type = FIG_COMP_SMALL_IMAGE; d->draw_image = short_draw;
    memcpy(d->image_ctx, &shorts[i].app, sizeof shorts[i].app);
    snprintf(d->desc, sizeof d->desc, "%s", shorts[i].app->name);
    return true;
}
#define SHORT_GET(n) static bool short_get##n(fig_comp_type_t t, fig_comp_data_t *d) { (void)t; return short_fill(n, d); }
SHORT_GET(0) SHORT_GET(1) SHORT_GET(2) SHORT_GET(3) SHORT_GET(4) SHORT_GET(5) SHORT_GET(6) SHORT_GET(7)
static bool (*const SHORT_GETS[NSHORT])(fig_comp_type_t, fig_comp_data_t *) = { short_get0, short_get1, short_get2, short_get3,
                                                                                 short_get4, short_get5, short_get6, short_get7 };
static bool own_short(const fig_app_t *a)
{
    size_t n = strlen(a->id);
    for (int k = 0; a->complications && a->complications[k]; k++) {
        const char *id = a->complications[k]->id;
        if (!strncmp(id, a->id, n) && !strcmp(id + n, ".app")) return true;
    }
    return false;
}
static void shorts_build(void)
{
    if (!shorts) shorts = heap_caps_calloc(NSHORT, sizeof *shorts, MALLOC_CAP_SPIRAM);
    nshort = 0;
    for (int i = 0; shorts && i < fig_app_count() && nshort < NSHORT; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a->icon_image || !a->on_open || own_short(a)) continue;
        struct short_s *e = &shorts[nshort];
        e->app = a;
        snprintf(e->id, sizeof e->id, "%s.app", a->id);
        e->p = (fig_comp_provider_t){ .id = e->id, .name = a->name,
                                      .types = FIG_COMP_T(FIG_COMP_SMALL_IMAGE), .get = SHORT_GETS[nshort] };
        nshort++;
    }
}

static void reg_build(void)
{
    if (!reg) reg = heap_caps_calloc(MAXPROV, sizeof *reg, MALLOC_CAP_SPIRAM);
    if (!reg) { nreg = 0; return; }
    if (nreg >= 0 && regApps == fig_app_count()) return;
    nreg = 0;
    reg[nreg++] = (reg_t){ &SYS_BATTERY, NULL };
    for (int i = 0; i < fig_app_count(); i++) {
        const fig_app_t *a = fig_app_at(i);
        for (int k = 0; a->complications && a->complications[k] && nreg < MAXPROV; k++) reg[nreg++] = (reg_t){ a->complications[k], a };
    }
    shorts_build();
    if (nreg < MAXPROV) reg[nreg++] = (reg_t){ &SYS_DATE, NULL };
    for (int i = 0; i < nshort && nreg < MAXPROV; i++) reg[nreg++] = (reg_t){ &shorts[i].p, shorts[i].app };
    {
        int want = 2 + nshort;
        for (int i = 0; i < fig_app_count(); i++) for (int k = 0; fig_app_at(i)->complications && fig_app_at(i)->complications[k]; k++) want++;
        static bool told;
        if (want > MAXPROV && !told) { told = true; ESP_LOGW("figos", "%d complication providers, %d kept (MAXPROV)", want, MAXPROV); }
    }
    regApps = fig_app_count();
    regVer++;
}
static int reg_find(const char *id)
{
    reg_build();
    for (int i = 0; id && i < nreg; i++) if (!strcmp(reg[i].p->id, id)) return i;
    return -1;
}

// heroes: apps with one (the old call's too)
static const fig_face_hero_t *hero_of(const fig_app_t *a) { return a ? a->hero : NULL; }
static const fig_app_t *hero_app(const char *id)
{
    for (int i = 0; i < fig_app_count(); i++) { const fig_app_t *a = fig_app_at(i); if (hero_of(a) && (!id || !strcmp(a->id, id))) return a; }
    return NULL;
}

// ===== the faces: their layout (face-model.md §2; faces.js FACES) =====

enum { SH_CIRCLE, SH_INLINE, SH_CHIP };
typedef struct {
    const char *id, *label;
    uint8_t shape;
    float x, y, d;                 // centre; diameter (circle) or the widest it may be (inline, chip)
    uint8_t order[3];              // the types it shows, in order (the first the provider also gives wins)
    const char *def[3];            // default providers, the first one there wins (Wear's default policy)
} slot_t;
typedef struct {
    const char *code, *name;
    int n;
    slot_t s[3];
    bool hero;                     // its hero box: (135, 214) 196 × 146, the caption under it at y 362
} face_t;
enum { F_MODULAR, F_BOLD, F_COMPANION, F_CARD, F_MINIMAL, F_ANALOG, NFACES };
#define RV FIG_COMP_RANGED_VALUE
#define ST FIG_COMP_SHORT_TEXT
#define SI FIG_COMP_SMALL_IMAGE
static const face_t FACES[NFACES] = {
    { "md", "Modular", 3, {
        { "l", "Left", SH_CIRCLE, 118, 306, 92, { RV, ST, SI }, { "sys.battery" } },
        { "b", "Middle", SH_CIRCLE, 233, 306, 92, { ST, SI, RV }, { "stopwatch.time" } },
        { "r", "Right", SH_CIRCLE, 348, 306, 92, { RV, ST, SI }, { "timer.left", "stopwatch.time" } } } },
    { "bd", "Bold", 1, { { "m", "Middle", SH_INLINE, 0, 227, 150, { ST, RV, SI }, { "sys.battery" } } } },
    { "co", "Companion", 2, {
        { "l", "Left", SH_CIRCLE, 76, 300, 88, { RV, ST, SI }, { "sys.battery" } },
        { "r", "Right", SH_CIRCLE, 390, 300, 88, { RV, ST, SI }, { "timer.left", "stopwatch.time" } } }, true },
    { "cd", "Card", 3, {
        { "c", "In the card", SH_CHIP, 233, 262, 200, { ST, RV, SI }, { "sys.battery" } },
        { "l", "Left", SH_CIRCLE, 140, 362, 84, { ST, SI, RV }, { "stopwatch.time" } },
        { "r", "Right", SH_CIRCLE, 326, 362, 84, { RV, ST, SI }, { "timer.left", "stopwatch.time" } } } },
    { "mn", "Minimal", 1, {
        { "b", "Bottom", SH_CIRCLE, 233, 344, 84, { RV, ST, SI }, { "sys.battery" } } } },
    { "an", "Classic", 1, {
        { "b", "Bottom", SH_CIRCLE, 233, 336, 80, { RV, ST, SI }, { "sys.battery" } } } },
};
/// A face's styles: how it is laid out or drawn, the first its own (the editor's first page; settings "fsty.CODE").
#define NSTY 5
static const char *const STYLES[NFACES][NSTY] = {
    { "Classic", "Minute ring", "Accent" }, { "Stacked", "Two tone", "Minute ring" }, { "Classic" },
    { "Card", "Capsule", "Outline" }, { "Center", "Top", "Bottom" }, { "Lines", "Numbers", "Dots", "Bare", "Picture" },
};
static int style_of(int fi);
/// How the time is written, on any face with digits (the editor's Time page; settings "flk.CODE").
enum { LK_CLASSIC, LK_DOTS, LK_OUTLINE, LK_DIGITAL, LK_STRIPES, LK_ARABIC, NLOOK };
static const char *const LOOKS[NLOOK] = { "Classic", "Dots", "Outline", "Digital", "Stripes", "Arabic" };
static int look_of(int fi);
/// A slot of one of the OS's faces where its style has it: Minimal with its time low has its slot over it.
static const slot_t *slot_of(int fi, int si)
{
    static const slot_t OVER = { "b", "Top", SH_CIRCLE, 233, 116, 84, { RV, ST, SI }, { "sys.battery" } };
    return fi == F_MINIMAL && style_of(fi) == 2 ? &OVER : &FACES[fi].s[si];
}
// The faces apps draw (fig_app_t.face_draw) have slots too, placed as they draw them (fig_face_slot): a row each for the
// ones drawn lately, after the OS's (the picker shows three at once)
#define NAPPF 4
#define NROWS (NFACES + NAPPF)
typedef struct {
    char id[24];                   // its app's, "": free
    uint32_t used;
    int hi;                        // slots in the drawing now
    pal_t p;                       // its palettes (fig_face_palette)
    bool palAsked;                 // it asked in the drawing now
    char def[3][32];
    face_t f;
} appf_t;
static appf_t *AF;                 // [NAPPF], PSRAM
static const face_t *face_at(int row) { return row < NFACES ? &FACES[row] : &AF[row - NFACES].f; }
static const slot_t *slot_in(int row, int si) { return row < NFACES ? slot_of(row, si) : &face_at(row)->s[si]; }
static int app_row(const fig_app_t *a)     // its row, −1: it has drawn no slot
{
    for (int i = 0; a && AF && i < NAPPF; i++) if (AF[i].id[0] && !strcmp(AF[i].id, a->id)) return NFACES + i;
    return -1;
}
// the OS's faces' colours: PALS as the panel shows them, and which each face has
static struct { fig_color_t c[NCOL][FC_N]; pal_t p[NFACES]; int8_t sty[NFACES], look[NFACES]; bool stySave[NFACES], lookSave[NFACES]; } *OP;      // PSRAM
static void app_pal_key(char *k, size_t n, const char *id) { snprintf(k, n, "fp.%.12s", id); }
static void pal_key(char *k, size_t n, int row)
{
    if (row < NFACES) snprintf(k, n, "fc.%s.col", FACES[row].code);
    else app_pal_key(k, n, AF[row - NFACES].id);
}
/// The colour of one of the OS's faces (PALS): the one picked for it, else the setting fc.col, else the first.
static int colour_of(int fi)
{
    pal_t *p = &OP->p[fi < 0 || fi >= NFACES ? 0 : fi];
    if (p->pal < 0) {
        char k[16], b[16] = "";
        pal_key(k, sizeof k, (int)(p - OP->p));
        if (!settings_get(k, b, sizeof b) || !b[0]) settings_get("fc.col", b, sizeof b);
        p->pal = 0;
        for (int i = 0; i < NCOL; i++) if (!strcmp(b, PALS[i].name)) p->pal = i;
    }
    return p->pal;
}
static void sty_key(char *k, size_t n, int fi) { snprintf(k, n, "fsty.%s", FACES[fi].code); }
static int styles_in(int fi) { int n = 0; while (fi >= 0 && fi < NFACES && n < NSTY && STYLES[fi][n]) n++; return n; }
static void look_key(char *k, size_t n, int fi) { snprintf(k, n, "flk.%s", FACES[fi].code); }
static int looks_in(int fi) { return fi >= 0 && fi < NFACES && fi != F_ANALOG ? NLOOK : 0; }
static int look_of(int fi)
{
    if (!OP || !looks_in(fi)) return 0;
    if (OP->look[fi] < 0) {
        char k[16], v[4] = "";
        look_key(k, sizeof k, fi);
        const int i = settings_get(k, v, sizeof v) ? v[0] - '0' : 0;
        OP->look[fi] = (int8_t)(i > 0 && i < NLOOK ? i : 0);
    }
    return OP->look[fi];
}
static int style_of(int fi)
{
    if (!OP || fi < 0 || fi >= NFACES) return 0;
    if (OP->sty[fi] < 0) {
        char k[16], v[4] = "";
        sty_key(k, sizeof k, fi);
        int i = settings_get(k, v, sizeof v) ? v[0] - '0' : 0;
        OP->sty[fi] = (int8_t)(i > 0 && i < styles_in(fi) ? i : 0);
    }
    return OP->sty[fi];
}
static void colours(int fi) { if (OP) memcpy(FC, OP->c[colour_of(fi)], sizeof FC); }
static void colours_init(void)
{
    OP = heap_caps_calloc(1, sizeof *OP, MALLOC_CAP_SPIRAM);
    if (!OP) return;
    for (int i = 0; i < NCOL; i++)
        for (int k = 0; k < FC_N; k++) OP->c[i][k] = gfx_trunc ? fig__panel_true(PALS[i].c[k]) : fig_hex(PALS[i].c[k]);
    for (int f = 0; f < NFACES; f++) {
        OP->p[f] = (pal_t){ .np = NCOL, .pal = -1 };
        OP->sty[f] = OP->look[f] = -1;
        for (int i = 0; i < NCOL; i++) OP->p[f].sw[i] = OP->c[i][FC_ACCENT];
    }
    const fig_theme_t *th = fig_theme_for_seed(0x8858F8);
    ERR = th->error; TER = th->tertiary;
}
/// A face's palettes, by its row (NULL: none to pick from).
static pal_t *pal_at(int row)
{
    pal_t *p = row < 0 || !OP ? NULL : row < NFACES ? &OP->p[row] : &AF[row - NFACES].p;
    return p && p->np > 1 ? p : NULL;
}
#define HERO_X 135.0f
#define HERO_Y 214.0f
#define HERO_W 196.0f
#define HERO_H 146.0f
#define HERO_CAP_Y 362.0f

static int curFace = -1;           // the face shown (setting "face")

static int face_from_setting(void)
{
    char b[8] = "";
    if (settings_get("face", b, sizeof b))
        for (int i = 0; i < NFACES; i++) if (!strcmp(b, FACES[i].code)) return i;
    return F_MODULAR;
}
static bool can_be_face(const fig_app_t *a) { return a && (a->face_screen || a->face_draw); }
// The faces taken out of the picker (held, or swiped up there): their codes, an app's its id with an @ (settings "faces.off").
static char *offList;              // PSRAM: OFF_MAX
#define OFF_MAX 240
static void entry_code(int e, char *o, size_t n) { if (e < NFACES) snprintf(o, n, "%s", FACES[e].code); else snprintf(o, n, "@%s", fig_app_at(e - NFACES)->id); }
static const char *off_list(void)
{
    if (!offList) { offList = heap_caps_calloc(1, OFF_MAX, MALLOC_CAP_SPIRAM); if (offList) settings_get("faces.off", offList, OFF_MAX); }
    return offList ? offList : "";
}
static const char *off_at(const char *code)
{
    const size_t n = strlen(code);
    for (const char *p = off_list(); *p;) {
        const char *c = strchr(p, ',');
        const size_t l = c ? (size_t)(c - p) : strlen(p);
        if (l == n && !memcmp(p, code, n)) return p;
        if (!c) break;
        p = c + 1;
    }
    return NULL;
}
static bool entry_off(int e) { char c[24]; entry_code(e, c, sizeof c); return off_at(c) != NULL; }
static bool entry_hide(int e, bool off)
{
    char c[24];
    entry_code(e, c, sizeof c);
    const char *at = off_at(c);
    if (!offList || (at != NULL) == off) return offList != NULL;
    const size_t l = strlen(c), n = strlen(offList);
    if (off) {
        if (n + l + 2 > OFF_MAX) return false;
        snprintf(offList + n, OFF_MAX - n, "%s%s", n ? "," : "", c);
    } else {
        char *p = offList + (at - offList), *q = p + l;
        if (*q == ',') q++; else if (p > offList) p--;
        memmove(p, q, strlen(q) + 1);
    }
    settings_set("faces.off", offList);
    return true;
}
/// The faces the picker offers, in order: Companion only when an app has a hero; then the apps that can be the face
/// (NFACES + their index).
#define MAXOFFER (NFACES + 13)
#define E_ADD 1000                     // the picker's last entry: more faces
static int shown_entry(void);
/// off: the ones taken out instead.
static int faces_in(int *out, bool off)
{
    int n = 0, on = shown_entry();       // (the one that shows is always there)
    for (int i = 0; i < NFACES; i++) if ((!FACES[i].hero || hero_app(NULL)) && (i != on && entry_off(i)) == off) out[n++] = i;
    for (int i = 0; i < fig_app_count() && n < MAXOFFER - 1; i++)
        if (can_be_face(fig_app_at(i)) && (NFACES + i != on && entry_off(NFACES + i)) == off) out[n++] = NFACES + i;
    return n;
}
static int offered(int *out) { return faces_in(out, false); }
static int offered_add(int *out) { int n = offered(out); out[n++] = E_ADD; return n; }      // the picker's: "Add" after them
/// The app that is the face by drawing it (fig_app_t.face_draw: the home stays the OS's), or NULL.
static const fig_app_t *drawn_face(void) { const fig_app_t *a = fig_face_app(); return a && a->face_draw ? a : NULL; }
static bool faceDrew;              // its face is what the home shows now (false: the OS's, no slots of which are hidden)
static const fig_app_t *slotsOf;   // the app whose face is being drawn (fig_face_slot is its)
static const fig_app_t *palOf;     // the same, its always-on one too (fig_face_palette)
static struct { int r, box[4]; } ring;   // what the face drawn last moves alone (fig_face_ring; r 0: nothing)
bool fig__face_ring_only;
void fig_face_ring(float r, float x, float y, float w, float h)
{
    if (!slotsOf || !(r > 0 && r < FIG_REF_C) || !(x >= 0 && y >= 0 && w >= 0 && h >= 0 && x + w <= FIG_REF_W && y + h <= FIG_REF_H)) return;
    ring.r = (int)r; ring.box[0] = (int)x; ring.box[1] = (int)y; ring.box[2] = (int)ceilf(x + w); ring.box[3] = (int)ceilf(y + h);
}
/// The row of the face that shows (−1: an app's with no slots).
static int shown_row(void) { return faceDrew ? app_row(drawn_face()) : curFace; }
/// An app's own face through f, or its always-on one (aod); false: it drew none (no time yet, or it can't).
static bool app_draws(const fig_app_t *ap, bool aod, const fig_xf_t *f, float a)
{
    bool (*draw)(const fig_xf_t *, float) = !ap ? NULL : aod ? ap->face_aod : ap->face_draw;
    if (!draw || !fig__clock_known()) return false;
    const fig_theme_t *th = fig_theme_for_seed(fig_app_seed(ap));
    fig_theme_t dim;
    if (aod) {                                  // its colours at 60 %, not its alpha: black over a shape still covers it
        dim = *th;
        _Static_assert(sizeof dim % sizeof(fig_color_t) == 0, "a theme is colours only");
        fig_color_t *c = (fig_color_t *)&dim;
        for (size_t i = 0; i < sizeof dim / sizeof *c; i++) c[i] = fig_color_dim(c[i], 0.6f);
        th = &dim;
    }
    fig__set_theme(th);
    const void *b = fig__blame_push(ap);
    palOf = ap;
    if (!aod && fig__face_ring_only) {          // (os.c: the rest is as the panel shows it)
        ap->face_moving(f, a);
        palOf = NULL;
        fig__blame_pop(b);
        fig__set_theme(NULL);
        return true;
    }
    slotsOf = aod ? NULL : ap;                  // (the always-on one has none)
    ring.r = 0;
    int row = app_row(ap);
    if (row >= 0) { AF[row - NFACES].hi = 0; AF[row - NFACES].palAsked = false; }
    bool ok = draw(f, a);
    slotsOf = NULL;
    if (ok && !aod && ap->face_moving && !fig__nav_still_only) ap->face_moving(f, a);
    palOf = NULL;
    if (!aod && ok && (row = app_row(ap)) >= 0) {        // (an update may have fewer)
        appf_t *F = &AF[row - NFACES];
        F->f.n = F->hi;
        if (!F->palAsked) F->p.np = 0;
    }
    fig__blame_pop(b);
    fig__set_theme(NULL);
    return ok;
}
static bool app_face(const fig_app_t *ap, const fig_xf_t *f, float a) { return app_draws(ap, false, f, a); }
/// The same small, inside its round glass (the picker).
static bool app_face_small(const fig_app_t *ap, const fig_xf_t *g, float a)
{
    shape_clip((int)FIG_X(g, 0), (int)FIG_Y(g, 0), (int)FIG_X(g, FIG_REF_W) + 1, (int)FIG_Y(g, FIG_REF_H) + 1);
    shape_clip_round(true);
    bool ok = app_face(ap, g, a);
    shape_clip_reset();
    return ok;
}
static const char *entry_name(int e) { return e == E_ADD ? "More faces" : e < NFACES ? FACES[e].name : fig_app_at(e - NFACES)->name; }

// ===== slots: who fills each (settings fc.<face>.<slot>; "none": Nothing), and their data =====

typedef struct {
    int prov;                      // reg index, −1: empty
    bool chosen;                   // the user's choice, not a default: an idle provider still shows (query)
    bool idle;                     // shows that idle text now: not its app's running activity (face_shows)
    fig_comp_data_t d;             // the last data (as the provider gave it)
    bool have, expiredAsked;       // (asked again once at its expiry)
    fig_spring_t arc, pop;             // a ranged value springs from its old value; a count pops
} slotc_t;
static slotc_t *SC;                // [NROWS][3], PSRAM
static uint32_t asgVer = (uint32_t)-1;
static char heroId[NFACES][32];
static bool dirtyAll = true;
static char dirtyId[4][32];
static uint32_t heroVer;           // bumps on fig_comp_changed("<app>.hero"): a still hero is drawn again
static int ndirty;

// A product built with figOS may name its own default provider for a slot (the face's code, the slot's id), tried
// before the OS's defaults; this weak definition names none, and a product's own definition replaces it.
__attribute__((weak)) const char *fig__face_product_default(const char *face, const char *slot)
{
    (void)face; (void)slot;
    return NULL;
}

// (an app's face: fs<slot>.<its id>, cut to the settings' 15 characters)
static void slot_key(char *k, size_t n, int fi, const char *slot)
{
    if (fi >= NFACES) snprintf(k, n, "fs%s.%.11s", slot, AF[fi - NFACES].id);
    else snprintf(k, n, "fc.%s.%s", FACES[fi].code, slot);
}

static void resolve(void)
{
    reg_build();
    if (asgVer == regVer) return;
    asgVer = regVer;
    for (int fi = 0; fi < NROWS; fi++) {
        for (int si = 0; si < face_at(fi)->n; si++) {
            const slot_t *s = slot_in(fi, si);
            char k[16], v[32] = "";
            slot_key(k, sizeof k, fi, s->id);
            int p = -1;
            bool chosen = settings_get(k, v, sizeof v);
            if (chosen) p = strcmp(v, "none") ? reg_find(v) : -1;   // an app that went: empty
            else {
                const char *pd = fi >= NFACES ? NULL : fig__face_product_default(face_at(fi)->code, s->id);
                if (pd) p = reg_find(pd);
                for (int j = 0; j < 3 && s->def[j] && p < 0; j++) p = reg_find(s->def[j]);
            }
            SC[fi * 3 + si].prov = p;
            SC[fi * 3 + si].chosen = chosen;
        }
        if (face_at(fi)->hero) {
            char k[16], v[32] = "";
            slot_key(k, sizeof k, fi, "hero");
            const fig_app_t *a = settings_get(k, v, sizeof v) ? (strcmp(v, "none") ? hero_app(v) : NULL) : hero_app(NULL);
            snprintf(heroId[fi], sizeof heroId[fi], "%s", a ? a->id : "");
        }
    }
    dirtyAll = true;
}

static bool provides(const fig_comp_provider_t *p, int t) { return p && (p->types & FIG_COMP_T(t)); }

/// What a slot shows now from its provider (Wear's rule: the slot's first type the provider also gives).
static void query(int fi, int si)
{
    slotc_t *c = &SC[fi * 3 + si];
    const slot_t *s = slot_in(fi, si);
    fig_comp_data_t d;
    memset(&d, 0, sizeof d);
    d.icon = -1;
    c->idle = false;
    if (c->prov < 0) d.type = FIG_COMP_EMPTY;
    else {
        const fig_comp_provider_t *p = reg[c->prov].p;
        int type = -1;
        for (int j = 0; j < 3 && s->order[j]; j++) if (provides(p, s->order[j])) { type = s->order[j]; break; }
        if (type < 0) d.type = FIG_COMP_EMPTY;
        else {
            d.type = (fig_comp_type_t)type;
            bool ok = p->get && p->get((fig_comp_type_t)type, &d);
            if (!ok) d.type = FIG_COMP_NO_DATA;
            // picked by the user and idle: its idle text ("0:00"). Gone, its neighbour would move into its place
            else if (d.type == FIG_COMP_EMPTY && c->chosen && d.text[0]) { d.type = (fig_comp_type_t)type; c->idle = true; }
            else if (d.type != type && d.type != FIG_COMP_EMPTY && d.type != FIG_COMP_NO_DATA) d.type = (fig_comp_type_t)type;
            d.text[sizeof d.text - 1] = d.title[sizeof d.title - 1] = d.long_text[sizeof d.long_text - 1] = d.desc[sizeof d.desc - 1] = 0;
        }
    }
    // motion on a change: a ranged value springs from where it was; a count with an image pops
    if (c->have && c->d.type == d.type && fi == shown_row()) {
        if (d.type == FIG_COMP_RANGED_VALUE && d.count_to == 0 && d.count_from == 0 && d.value != c->d.value) {
            float r0 = clamp01((c->d.value - c->d.min) / fmaxf(1e-6f, c->d.max - c->d.min));
            fig_spring_init(&c->arc, r0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
            fig_spring_to(&c->arc, clamp01((d.value - d.min) / fmaxf(1e-6f, d.max - d.min)));
        }
        if (d.type == FIG_COMP_SHORT_TEXT && d.draw_image && strcmp(d.text, c->d.text)) {
            fig_spring_init(&c->pop, 1.25f, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.001f);
            fig_spring_to(&c->pop, 1);
        }
    }
    if (d.valid_until != c->d.valid_until) c->expiredAsked = false;
    c->d = d; c->have = true;
}

void fig_comp_changed(const char *id)
{
    if (!id) { dirtyAll = true; heroVer++; return; }
    size_t l = strlen(id);
    if (l > 5 && !strcmp(id + l - 5, ".hero")) { heroVer++; return; }   // a hero's still look changed
    for (int i = 0; i < ndirty; i++) if (!strcmp(dirtyId[i], id)) return;
    if (ndirty < 4) snprintf(dirtyId[ndirty++], sizeof dirtyId[0], "%s", id);
    else dirtyAll = true;
}

static void refresh(bool all)
{
    if (!SC) return;
    resolve();
    for (int fi = 0; fi < NROWS; fi++)
        for (int si = 0; si < face_at(fi)->n; si++) {
            slotc_t *c = &SC[fi * 3 + si];
            bool want = all || dirtyAll || !c->have;
            for (int k = 0; !want && k < ndirty && c->prov >= 0; k++) want = !strcmp(reg[c->prov].p->id, dirtyId[k]);
            if (want) query(fi, si);
        }
    dirtyAll = false; ndirty = 0;
}

/// m:ss under an hour, 1h15 from an hour (faces.js fmtShortTime).
static void fmt_short(char *b, size_t n, int s)
{
    char t[32];
    if (s < 0) s = 0;
    if (s > 359999) s = 359999;                                  // 99h59 at most: it always fits
    if (s >= 3600) snprintf(t, sizeof t, "%dh%02d", s / 3600, s % 3600 / 60);
    else snprintf(t, sizeof t, "%d:%02d", s / 60, s % 60);
    size_t l = strnlen(t, n - 1);
    memcpy(b, t, l); b[l] = 0;
}
void fig_comp_time(char *text12, int seconds) { fmt_short(text12, 12, seconds); }

/// The data as it stands now: expired → NO_DATA (the icon or image stays, as the placeholder); a countdown's or
/// count-up's text and value from the clock, in whole seconds (so it changes once a second).
static void effective(const fig_comp_data_t *d, fig_comp_data_t *e)
{
    *e = *d;
    double now = fig_now();
    if (e->type != FIG_COMP_EMPTY && ((d->valid_until > 0 && now >= d->valid_until) || (d->valid_from > 0 && now < d->valid_from)))
        e->type = FIG_COMP_NO_DATA;
    if (e->type != FIG_COMP_SHORT_TEXT && e->type != FIG_COMP_RANGED_VALUE) return;
    int secs = -1;
    if (d->count_to != 0) { double r = d->count_to - now; secs = r > 0 ? (int)ceil(r) : 0; }
    else if (d->count_from != 0) { double r = now - d->count_from; secs = r > 0 ? (int)r : 0; }
    if (secs < 0) return;
    if (!d->text[0]) fmt_short(e->text, sizeof e->text, secs);
    if (e->type == FIG_COMP_RANGED_VALUE) e->value = (float)secs;
}

// ===== ongoing activities (the OS's, on every face at 6 o'clock) =====
// A handle is the slot and its generation (slot | seq << 4): a handle whose activity ended or timed out (and whose slot
// another app took since) does nothing.

#define NONGOING 4
typedef struct {
    bool on;
    const fig_app_t *app;
    fig_ongoing_t o;
    char status[48], same[32];
    double started, updated;
    uint32_t seq;
} og_t;
static og_t *ogp;                  // [NONGOING], PSRAM
#define og ogp
static bool og_ready(void) { if (!ogp) ogp = heap_caps_calloc(NONGOING, sizeof *ogp, MALLOC_CAP_SPIRAM); return ogp != NULL; }
static uint32_t ogSeq;
static fig_spring_t ogScale;
static const fig_app_t *ogShown;   // the app whose chip shows (the chip scales in and out between them)
static og_t ogSnap;                // what the chip showed last (drawn while it scales out after its activity ended)
static bool ogSnapOn;

static int og_slot(int h)
{
    if (!ogp || h < 0) return -1;
    int i = h & 15;
    return i < NONGOING && og[i].on && og[i].seq == (uint32_t)h >> 4 ? i : -1;
}
static float quant(float p) { return p < 0 ? -1 : roundf(fminf(p, 1) * 360) / 360; }   // ½° steps: no new frame each frame

int fig_ongoing_start(const fig_app_t *app, const fig_ongoing_t *o)
{
    if (!app || !o || !og_ready()) return -1;
    int h = -1;
    for (int i = 0; i < NONGOING; i++) if (!og[i].on) { h = i; break; }
    if (h < 0) return -1;
    og_t *e = &og[h];
    memset(e, 0, sizeof *e);
    e->o = *o;
    e->on = true; e->app = app;
    e->o.progress = quant(e->o.progress);
    snprintf(e->status, sizeof e->status, "%s", o->status ? o->status : "");
    snprintf(e->same, sizeof e->same, "%s", o->same_as ? o->same_as : "");
    e->o.status = e->status; e->o.same_as = e->same[0] ? e->same : NULL;
    e->started = e->updated = fig_now();
    e->seq = ++ogSeq & 0x0FFFFFFF;
    return (int)(h | e->seq << 4);
}
void fig_ongoing_update(int h, float progress, const char *status)
{
    int i = og_slot(h);
    if (i < 0) return;
    og[i].o.progress = quant(progress);
    if (status) snprintf(og[i].status, sizeof og[i].status, "%s", status);
    og[i].updated = fig_now();
}
void fig_ongoing_end(int h) { int i = og_slot(h); if (i >= 0) og[i].on = false; }
float fig_ongoing_progress(const fig_app_t *app, bool *has)
{
    int best = -1;
    for (int i = 0; ogp && i < NONGOING; i++) if (og[i].on && og[i].app == app && (best < 0 || og[i].seq > og[best].seq)) best = i;
    if (has) *has = best >= 0;
    return best >= 0 ? og[best].o.progress : -1;
}

/// Whether a face shows the activity already (a slot with its provider's data, any of the app's when it names none;
/// or the app's hero): it isn't repeated there.
static bool face_shows(int fi, const og_t *e)
{
    for (int si = 0; si < face_at(fi)->n; si++) {
        const slotc_t *c = &SC[fi * 3 + si];
        if (c->prov < 0 || c->idle || c->d.type == FIG_COMP_EMPTY) continue;
        if (e->same[0] ? !strcmp(reg[c->prov].p->id, e->same) : reg[c->prov].app == e->app) return true;
    }
    return face_at(fi)->hero && heroId[fi][0] && e->app && !strcmp(heroId[fi], e->app->id);
}
/// The activity a face (−1: an app's own, no slots) shows: the most recent one it doesn't show already (−1: none). (A pure read: timeouts are
/// fig__face_step's.)
static int ongoing_for(int fi)
{
    int best = -1;
    if (!ogp) return -1;
    for (int i = 0; i < NONGOING; i++) {
        if (!og[i].on || (fi >= 0 && face_shows(fi, &og[i]))) continue;
        if (best < 0 || og[i].seq > og[best].seq) best = i;
    }
    return best;
}
static void ongoing_timeouts(void)
{
    double now = fig_now();
    for (int i = 0; ogp && i < NONGOING; i++)
        if (og[i].on && now - og[i].updated > (og[i].o.timeout_s ? og[i].o.timeout_s : 600)) og[i].on = false;
}

// ===== motion state =====

typedef struct { char cur[8], old[8]; fig_spring_t p; bool rolling; } roll_t;
static struct {
    bool inited;
    roll_t roll[2];                // the time (Bold: the hour), Bold's minutes
    int lastMin;
    double secT;                   // the slots are asked again every second
    // wake: the time from 0.94, the slots from 0.8 one after another (fading), the hero from 0.9
    bool waking;
    float wakeT;
    fig_spring_t wk[5];
    bool wkOn[5];
    // the picker and the editor
    int mode;                      // 0 the face, 1 the picker, 2 the editor
    fig_spring_t zoom;                 // 1: the face; 0: the picker (faces at 0.6)
    fig_spring_t pos;                  // the picker's page (an index in the offered faces)
    fig_spring_t editK;                // 0 → 1: the editor (the face at edit_k())
    int page;                      // the editor's (pages())
    fig_spring_t pagePos, slotK;       // …where it is; 1: the slots' page
    bool pulling;
    float upY;                     // the picker: its middle one's way up under the finger, px
    double movedAt;                // the picker moved, or was touched
    const fig_app_t *land;         // the face just chosen: its picture grows to the whole glass, and it is loaded once that stands
    float dragP0;
    bool dragging;
    int pressedSlot;
    // long press on the face
    bool down, lpFired;
    double downT;
    float downX, downY;
    int listFace, listSlot;        // the provider list's slot (−1: the hero)
} *Mp;                             // PSRAM (internal RAM is the network's)
#define M (*Mp)

static bool slot_filled(int fi, int si)
{
    fig_comp_data_t D;
    effective(&SC[fi * 3 + si].d, &D);
    return D.type != FIG_COMP_EMPTY;
}

/// Where a circle slot sits now. Circles in one row (the same y, on a face without a hero) are laid out symmetrically
/// by how many are filled: one in the middle, two either side of it, three left, middle and right, at the row's pitch.
/// The editor (and an empty slot) keeps the full row's places.
static float slot_x(int fi, int si)
{
    const face_t *F = face_at(fi);
    const slot_t *s = slot_in(fi, si);
    if (fi >= NFACES || s->shape != SH_CIRCLE || F->hero || M.editK.value > 0.01f || !slot_filled(fi, si)) return s->x;
    float lo = 1e9f, hi = -1e9f;
    int n = 0, k = 0, rank = 0;
    for (int j = 0; j < F->n; j++) {
        const slot_t *t = &F->s[j];
        if (t->shape != SH_CIRCLE || t->y != s->y) continue;
        n++; lo = fminf(lo, t->x); hi = fmaxf(hi, t->x);
        if (slot_filled(fi, j)) { if (t->x < s->x) rank++; k++; }
    }
    if (n < 2 || k < 1) return s->x;
    float pitch = (hi - lo) / (n - 1);
    return C + pitch * (rank - (k - 1) / 2.0f);
}

static void init(void)
{
    if (Mp) return;
    Mp = heap_caps_calloc(1, sizeof *Mp, MALLOC_CAP_SPIRAM);
    if (!Mp) return;
    M.inited = true;
    AF = heap_caps_calloc(NAPPF, sizeof *AF, MALLOC_CAP_SPIRAM);
    colours_init();
    SC = !AF || !OP ? NULL : heap_caps_calloc(NROWS * 3, sizeof(slotc_t), MALLOC_CAP_SPIRAM);
    for (int i = 0; SC && i < NROWS * 3; i++) {
        fig_spring_init(&SC[i].arc, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
        fig_spring_init(&SC[i].pop, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.001f);
        SC[i].prov = -1;
    }
    curFace = face_from_setting();
    fig_spring_init(&M.zoom, 1, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.0005f);
    fig_spring_init(&M.pos, 0, (fig_spring_spec_t){ 400, 1 }, 0.0005f);
    fig_spring_init(&M.editK, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.0005f);
    fig_spring_init(&M.pagePos, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
    fig_spring_init(&M.slotK, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f);
    fig_spring_init(&ogScale, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
    for (int i = 0; i < 2; i++) fig_spring_init(&M.roll[i].p, 1, FIG_SPRING_WEAR_SLOW_EFFECTS, 0.002f);
    M.lastMin = -1; M.pressedSlot = -1;
    colours(curFace);
    refresh(true);
}

// ===== drawing helpers =====

/// A text layer fitted into max_w: the first size of sizes (px, largest first) that fits, else the last one ellipsized.
static const fig_text_layer_t *fit_layer(const fig_text_style_t *base, const float *sizes, int n, const char *s, float max_w, fig_text_style_t *used)
{
    for (int i = 0; i < n; i++) {
        fig_text_style_t st = fig_text_scaled(base, sizes[i] / base->size);
        if (fig_text_width(&st, s) <= max_w || i == n - 1) {
            if (used) *used = st;
            if (fig_text_width(&st, s) <= max_w) return fig_text_layer(&st, s, 0, 1, FIG_TEXT_LEFT);
            return fig_text_layer(&st, s, max_w, 1, FIG_TEXT_CENTER);   // the smallest still too wide: ellipsized
        }
    }
    return NULL;
}
/// Where a style's digits sit in its line box (ink top and height of "0"), to centre numbers on a point.
static void digit_box(const fig_text_style_t *st, float *top, float *h)
{
    const fig_text_layer_t *z = fig_text_layer(st, "0", 0, 1, FIG_TEXT_LEFT);
    *top = z ? z->oy : st->size * 0.2f; *h = z ? z->h : st->size * 0.7f;
}
/// A layer centred on (cx, cy): horizontally by its box, vertically by its style's digits.
static void layer_c(const fig_xf_t *f, float a, const fig_text_layer_t *l, const fig_text_style_t *st, float cx, float cy, fig_color_t c)
{
    if (!l) return;
    float dt, dh;
    digit_box(st, &dt, &dh);
    fig_layer(l, f, cx - l->box_w / 2, cy - dt - dh / 2, c, a);
}
/// A dashed ring (the editor's slot outlines).
static void dashed_ring(const fig_xf_t *f, float a, float cx, float cy, float r, fig_color_t c)
{
    const int n = 28;
    for (int i = 0; i < n; i++) {
        float a0 = i * 2 * PI_F / n, a1 = a0 + PI_F / n;
        fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), r * f->k, 3 * f->k, a0, a1, c, a);
    }
}
/// A dashed rounded rectangle (dash 10, gap 8).
static void dashed_rrect(const fig_xf_t *f, float a, float x, float y, float w, float h, float r, fig_color_t c)
{
    if (r > h / 2) r = h / 2;
    if (r > w / 2) r = w / 2;
    float sl = w - 2 * r, sv = h - 2 * r, arc = PI_F / 2 * r, per = 2 * sl + 2 * sv + 4 * arc;
    int n = (int)(per / 18);
    if (n < 4) n = 4;
    float step = per / n;
    for (int i = 0; i < n; i++) {
        float pts[8];
        for (int e = 0; e < 2; e++) {
            float u = fmodf(i * step + e * step * 0.55f, per), px, py;
            if (u < sl) { px = x + r + u; py = y; }
            else if ((u -= sl) < arc) { float t = u / r - PI_F / 2; px = x + w - r + r * cosf(t); py = y + r + r * sinf(t); }
            else if ((u -= arc) < sv) { px = x + w; py = y + r + u; }
            else if ((u -= sv) < arc) { float t = u / r; px = x + w - r + r * cosf(t); py = y + h - r + r * sinf(t); }
            else if ((u -= arc) < sl) { px = x + w - r - u; py = y + h; }
            else if ((u -= sl) < arc) { float t = u / r + PI_F / 2; px = x + r + r * cosf(t); py = y + h - r + r * sinf(t); }
            else if ((u -= arc) < sv) { px = x; py = y + h - r - u; }
            else { u -= sv; float t = u / r + PI_F; px = x + r + r * cosf(t); py = y + r + r * sinf(t); }
            pts[e * 2] = FIG_X(f, px); pts[e * 2 + 1] = FIG_Y(f, py);
        }
        fig_gfx_line(pts[0], pts[1], pts[2], pts[3], 3 * f->k, c, a);
    }
}

static fig_color_t ink_of(const fig_comp_data_t *d) { return d->tint == FIG_TINT_QUIET ? FC[FC_DIM] : d->tint == FIG_TINT_ERROR ? ERR : FC[FC_INK]; }
static fig_color_t accent_of(const fig_comp_data_t *d) { return d->tint == FIG_TINT_ERROR ? ERR : FC[FC_ACCENT]; }

// ===== the renderers (face-model.md §3): content always inside its slot =====

static const float SZ_RANGED[] = { 30, 28, 26, 24, 22, 20, 18, 16 };
static const float SZ_SHORT_ICON[] = { 28, 26, 24, 22, 20 };
static const float SZ_SHORT[] = { 30, 28, 26, 24, 22, 20 };
static const float SZ_SHORT_TITLED[] = { 30, 28, 26, 24 };
static const float SZ_TITLE[] = { 20, 18 };
#define NSZ(a) ((int)(sizeof a / sizeof a[0]))

static bool tickRing;                 // render_circle in an app's face (fig_face_slot)
static void render_circle(const fig_xf_t *f0, float a, float cx, float cy, float d, const fig_comp_data_t *D, slotc_t *anim)
{
    float c = d / 2, inner = d - 30;
    fig_xf_t g = *f0;
    if (anim && fig_spring_moving(&anim->pop)) {                     // a count pops (about the slot's middle)
        float k = anim->pop.value;
        g = fig_xf_in(f0, (fig_xf_t){ k, (cx - C) * (1 - k), (cy - C) * (1 - k) });
    }
    const fig_xf_t *f = &g;
    fig_text_style_t st;
    switch (D->type) {
    case FIG_COMP_EMPTY: return;
    case FIG_COMP_RANGED_VALUE: {
        float r = c - 6, sw = 8, a0 = PI_F / 2 + PI_F / 6, a1 = a0 + PI_F * 5 / 3;
        float fr = clamp01((D->value - D->min) / fmaxf(1e-6f, D->max - D->min));
        if (anim && fig_spring_moving(&anim->arc)) fr = clamp01(anim->arc.value);
        fig_color_t col = accent_of(D);
        for (int i = 0; tickRing && i <= 30; i++) {                  // an app's face: the arc in ticks, a dot at the value
            float t = a0 + (a1 - a0) * i / 30, cs = cosf(t), sn = sinf(t);
            fig_gfx_line(FIG_X(f, cx + (r - 4) * cs), FIG_Y(f, cy + (r - 4) * sn), FIG_X(f, cx + (r + 3) * cs), FIG_Y(f, cy + (r + 3) * sn),
                         3 * f->k, i <= fr * 30 ? col : FC[FC_TRACK], a);
        }
        if (tickRing) fig_circle(f, cx + r * cosf(a0 + (a1 - a0) * fr), cy + r * sinf(a0 + (a1 - a0) * fr), 6, col, a);
        else fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), r * f->k, sw * f->k, a0, a1, FC[FC_TRACK], a);
        if (tickRing) { }
        else if (fr > 0.004f) fig_gfx_arc(FIG_X(f, cx), FIG_Y(f, cy), r * f->k, sw * f->k, a0, a0 + (a1 - a0) * fr, col, a);
        else fig_circle(f, cx + r * cosf(a0), cy + r * sinf(a0), sw / 2, col, a);
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_NUMERAL_SMALL, SZ_RANGED, NSZ(SZ_RANGED), D->text, inner - 2, &st);
        layer_c(f, a, l, &st, cx, cy - 2, FC[FC_INK]);
        if (D->icon > 0) fig_icon(f, D->icon, cx, cy + c - 18, 24, col, a);
        return;
    }
    default: break;
    }
    fig_circle(f, cx, cy, c, FC[FC_DISK], a);
    if (D->type == FIG_COMP_NO_DATA) {
        bool ph = D->icon > 0 || D->draw_image;
        if (D->draw_image) D->draw_image(f, a * 0.5f, cx, cy - c + 36 - 15, 30, D->image_ctx);
        else if (D->icon > 0) fig_icon(f, D->icon, cx, cy - 21, 30, FC[FC_DIM], a * 0.5f);
        static const float S30[] = { 30 };
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_NUMERAL_SMALL, S30, 1, "--", inner, &st);
        layer_c(f, a, l, &st, cx, ph ? cy + 15 : cy, FC[FC_DIM]);
        return;
    }
    if (D->type == FIG_COMP_SMALL_IMAGE) {
        if (D->draw_image) D->draw_image(f, a, cx, cy, d, D->image_ctx);
        else if (D->icon > 0) fig_icon(f, D->icon, cx, cy, d * 0.5f, FC[FC_ACCENT], a);
        return;
    }
    // SHORT_TEXT (or LONG_TEXT's text, shortened: a circle has no room for a line)
    const char *txt = D->type == FIG_COMP_LONG_TEXT ? D->long_text : D->text;
    fig_color_t ink = ink_of(D);
    bool img = D->draw_image != NULL, ic = D->icon > 0;
    if ((img || ic) && !D->title[0]) {
        float isz = img ? roundf(d * 0.4f) : 30;
        float icy = cy - 4 - isz / 2;
        if (img) D->draw_image(f, a, cx, icy, isz, D->image_ctx);
        else fig_icon(f, D->icon, cx, icy, isz, accent_of(D), a);
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_NUMERAL_SMALL, SZ_SHORT_ICON, NSZ(SZ_SHORT_ICON), txt, inner + 6, &st);
        layer_c(f, a, l, &st, cx, cy + 15, ink);
    } else if ((img || ic) && D->title[0]) {
        if (img) D->draw_image(f, a, cx, cy - 26, 28, D->image_ctx);
        else fig_icon(f, D->icon, cx, cy - 26, 28, FC[FC_ACCENT], a);
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_NUMERAL_SMALL, SZ_SHORT_TITLED, NSZ(SZ_SHORT_TITLED), txt, inner, &st);
        layer_c(f, a, l, &st, cx, cy + 4, ink);
        l = fit_layer(&FIG_TYPE_TITLE_SMALL, SZ_TITLE, NSZ(SZ_TITLE), D->title, inner, &st);
        layer_c(f, a, l, &st, cx, cy + 27, FC[FC_DIM]);
    } else {
        const bool two = D->title[0] != 0;                           // the title above it (the date)
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_NUMERAL_SMALL, SZ_SHORT, NSZ(SZ_SHORT), txt, inner, &st);
        layer_c(f, a, l, &st, cx, two ? cy + 11 : cy, ink);
        if (!two) return;
        l = fit_layer(&FIG_TYPE_TITLE_SMALL, SZ_TITLE, NSZ(SZ_TITLE), D->title, d - 16, &st);
        layer_c(f, a, l, &st, cx, cy - 15, FC[FC_ACCENT]);
    }
}

static int app_row_make(const fig_app_t *app)
{
    int row = app_row(app);
    if (row < 0) {                                                   // its first: a free row, or the one drawn longest ago
        int k = 0;
        for (int j = 1; j < NAPPF; j++) if (AF[j].used < AF[k].used) k = j;
        AF[k] = (appf_t){ .p.pal = -1, .f = { .code = "", .name = "" } };
        snprintf(AF[k].id, sizeof AF[k].id, "%s", app->id);
        static const char *const ID[] = { "0", "1", "2" }, *const LABEL[] = { "First", "Second", "Third" };
        for (int j = 0; j < 3; j++) AF[k].f.s[j] = (slot_t){ ID[j], LABEL[j], SH_CIRCLE, 0, 0, 0, { RV, ST, SI }, { NULL } };
        for (int j = 0; j < 3; j++) { SC[(NFACES + k) * 3 + j].prov = -1; SC[(NFACES + k) * 3 + j].have = false; SC[(NFACES + k) * 3 + j].d.type = FIG_COMP_EMPTY; }
        row = NFACES + k;
    }
    static uint32_t clock_;
    AF[row - NFACES].used = ++clock_;
    return row;
}

bool fig_face_slot(const fig_xf_t *f, float a, int i, float cx, float cy, float d, const char *def, fig_color_t accent, fig_color_t disc, fig_color_t ring)
{
    if (!slotsOf || !SC || i < 0 || i > 2) return false;
    int row = app_row_make(slotsOf);
    appf_t *F = &AF[row - NFACES];
    slot_t *s = &F->f.s[i];
    slotc_t *c = &SC[row * 3 + i];
    if (F->hi <= i) F->hi = i + 1;
    if (F->f.n <= i || strcmp(F->def[i], def ? def : "")) {          // new here, or another default: its provider is found
        snprintf(F->def[i], sizeof F->def[i], "%s", def ? def : "");  // and asked in the next step
        s->def[0] = F->def[i][0] ? F->def[i] : NULL;
        if (F->f.n <= i) F->f.n = i + 1;
        asgVer = (uint32_t)-1; dirtyAll = true;
    }
    const bool live = row == shown_row() && M.mode != 1, editing = M.mode == 2 && drawn_face() == slotsOf;
    fig_comp_data_t D;
    effective(&c->d, &D);
    const bool on = D.type != FIG_COMP_EMPTY;
    if (d <= 0) return on || editing;
    s->x = cx; s->y = cy; s->d = d;
    if (!on) return editing;
    fig_color_t was[FC_N];
    memcpy(was, FC, sizeof was);
    const fig_theme_t *th = fig_theme();
    FC[FC_ACCENT] = accent; FC[FC_TRACK] = ring; FC[FC_DISK] = disc; FC[FC_INK] = th->onSurface; FC[FC_DIM] = th->onSurfaceVariant;
    const bool bare = disc.r + disc.g + disc.b <= 0;                 // a black disc: none, and a plain arc
    tickRing = !bare;
    if (!bare && D.type != FIG_COMP_RANGED_VALUE) fig_circle(f, cx, cy, d / 2 + 4, ring, a);
    const fig_app_t *sc = NULL;
    if (D.type == FIG_COMP_SMALL_IMAGE && D.draw_image == short_draw) memcpy(&sc, D.image_ctx, sizeof sc);
    if (sc && sc->icon > 0) { fig_circle(f, cx, cy, d / 2, disc, a); fig_icon(f, sc->icon, cx, cy, d * 0.52f, accent, a); }   // a shortcut in the face's own colour
    else render_circle(f, a, cx, cy, d, &D, live ? c : NULL);
    if (live && M.pressedSlot == i) fig_circle(f, cx, cy, d / 2, FC[FC_INK], a * FIG_STATE_PRESSED);
    tickRing = false;
    memcpy(FC, was, sizeof was);
    return true;
}

int fig_face_palette(const fig_color_t *colors, int n)
{
    if (!palOf || !SC || !colors || n < 1) return 0;
    if (n > NPAL) n = NPAL;
    appf_t *F = &AF[app_row_make(palOf) - NFACES];
    memcpy(F->p.sw, colors, n * sizeof *colors);
    F->p.np = n; F->palAsked = true;
    if (F->p.pal < 0) {
        char k[16], v[8] = "";
        pal_key(k, sizeof k, app_row(palOf));
        F->p.pal = settings_get(k, v, sizeof v) && v[0] >= '0' && v[0] < '0' + NPAL ? v[0] - '0' : 0;
    }
    return F->p.pal < n ? F->p.pal : 0;
}
/// The row of the face in the editor, and its palettes (NULL: none to pick from, or no editor).
static int edit_row(void) { return drawn_face() ? app_row(drawn_face()) : curFace; }
static int pal_now(const pal_t *p) { return p->pal >= 0 && p->pal < p->np ? p->pal : 0; }

// The editor's pages, as Wear's: the style, the colour, the slots; each only where the face has it. A swipe sideways
// (or a tap past the face) goes from one to the next; the crown, a swipe up or down, a tap on the dots at the right
// changes what the page is about; a slot is tapped.
enum { PG_STYLE, PG_TIME, PG_COLOR, PG_SLOTS, NPG };
static int pages(uint8_t out[NPG])
{
    const int row = edit_row();
    int n = 0;
    if (styles_in(row) > 1) out[n++] = PG_STYLE;
    if (looks_in(row)) out[n++] = PG_TIME;
    if (pal_at(row)) out[n++] = PG_COLOR;
    if (row >= 0 && (face_at(row)->n || face_at(row)->hero)) out[n++] = PG_SLOTS;
    return n;
}
static int page_now(void) { uint8_t p[NPG]; const int n = pages(p); return Mp && M.mode == 2 && n ? p[M.page < n ? M.page : n - 1] : -1; }
/// What the page picks from: how many, and which now.
static int choices(int pg, int *now)
{
    const int row = edit_row();
    const pal_t *p = pg == PG_COLOR ? pal_at(row) : NULL;
    *now = p ? pal_now(p) : pg == PG_STYLE ? style_of(row) : pg == PG_TIME ? look_of(row) : 0;
    return p ? p->np : pg == PG_STYLE ? styles_in(row) : pg == PG_TIME ? looks_in(row) : 0;
}
static bool choose(int pg, int i)              // false: past an end
{
    int now;
    const int n = choices(pg, &now), row = edit_row();
    i = i < 0 ? 0 : i >= n ? n - 1 : i;
    if (n < 1 || i == now) return false;
    if (pg == PG_STYLE) { OP->sty[row] = (int8_t)i; OP->stySave[row] = true; }
    else if (pg == PG_TIME) { OP->look[row] = (int8_t)i; OP->lookSave[row] = true; }
    else { pal_t *p = pal_at(row); p->pal = i; p->save = true; }
    fig_sfx(FIG_SFX_CLICK);
    return true;
}
// ===== the picker's pictures of the faces apps draw =====
// Paging the picker runs no app: an installed face holds some 86 KB while it's loaded, and with many of them the last found
// no memory (and the one then chosen neither). Each face is drawn once instead, as the picker rests on or near it, its app
// loaded for that alone, and kept as runs of one colour at the picker's size. The time in it is that moment's. The face that
// shows is loaded anyway and stays live.
#define PIC_K 0.6f                 // the picker's faces, of the glass
typedef struct {
    const fig_app_t *app;          // NULL: free (unless fi > 0: built-in face fi - 1)
    uint32_t *px;                  // where each of its 2r rows starts (in 16-bit words from px; one like the row above: there), then the rows: 0x8000 | n and
                                   // one colour n times, or n and n colours, each as the panel has them (RGB565)
    uint32_t size;                 // px's bytes
    bool kept;                     // on flash too (pic_keep)
    int r;                         // panel px
    uint32_t ver;                  // for the frame's hash
    double retry;                  // it couldn't be made: the next try
    int16_t fi;                    // built-in face index + 1 (0: none)
    bool edit;                     // it has slots or palettes
    bool live;                     // no memory to make it in: drawn live while it stands in the middle
    bool asked;                    // flash was asked for it
} pic_t;
static pic_t *PC;                  // [MAXOFFER], PSRAM

static pic_t *pic_of(const fig_app_t *app) { for (int i = 0; PC && app && i < MAXOFFER; i++) if (PC[i].app == app) return &PC[i]; return NULL; }
static pic_t *pic_of_builtin(int fi) { for (int i = 0; PC && fi >= 0 && fi < NFACES && i < MAXOFFER; i++) if (!PC[i].app && PC[i].fi == fi + 1) return &PC[i]; return NULL; }
static pic_t *pic_id(const char *id) { for (int i = 0; PC && i < MAXOFFER; i++) if (PC[i].app && !strcmp(PC[i].app->id, id)) return &PC[i]; return NULL; }
static void pic_drop(pic_t *p) { if (p) { heap_caps_free(p->px); *p = (pic_t){ 0 }; } }
void fig__face_picture_drop(const fig_app_t *app) { pic_drop(pic_of(app)); }
void fig__face_pictures_free(void) { for (int i = 0; PC && M.mode == 0 && i < MAXOFFER; i++) pic_drop(&PC[i]); }

/// The middle 2r × 2r px of a frame, packed into p (none: no memory). The frame is a snapshot's and nobody's after: it is packed at
/// its top, which the rows read are always well below (two bytes a pixel and eight a row, from three).
static void pic_pack(pic_t *p, uint8_t *fb)
{
    extern void gfx__px_lift(uint8_t *p, uint16_t *q, int n);
    const int d = 2 * p->r;
    uint32_t *const out = (uint32_t *)(((uintptr_t)fb + 3) & ~(uintptr_t)3);
    uint16_t *row = heap_caps_calloc(2 * (size_t)d, 2, MALLOC_CAP_SPIRAM);
    if (!row) return;
    uint16_t *const o0 = (uint16_t *)out, *o = o0 + 2 * d;
    for (int y = 0; y < d; y++) {
        uint16_t *const q = row + (y & 1) * d, *const above = row + (~y & 1) * d;
        memset(q, 0, (size_t)d * 2);
        gfx__px_lift(fb + ((FIG_H / 2 - p->r + y) * FIG_W + FIG_W / 2 - p->r) * 3, q, d);
        if (y && !memcmp(q, above, (size_t)d * 2)) { out[y] = out[y - 1]; continue; }
        out[y] = (uint32_t)(o - o0);
        int s = 0;
        for (int i = 0, n; i <= d; i += n) {
            for (n = 1; i + n < d && q[i + n] == q[i]; n++) { }
            if (i < d && n < 4) continue;
            if (i > s) { *o++ = (uint16_t)(i - s); memcpy(o, q + s, (size_t)(i - s) * 2); o += i - s; }
            if (i < d) { *o++ = (uint16_t)(0x8000 | n); *o++ = q[i]; }
            s = i + n;
        }
    }
    heap_caps_free(row);
    p->size = ((uint32_t)((uint8_t *)o - (uint8_t *)out) + 3) & ~3u;
    if ((p->px = heap_caps_malloc(p->size, MALLOC_CAP_SPIRAM))) memcpy(p->px, out, p->size);
}
/// Every row of a picture from flash ends where it should, in its own memory.
static bool pic_sound(const pic_t *p)
{
    const uint16_t *const o = (const uint16_t *)p->px;
    const uint32_t d = 2 * (uint32_t)p->r, end = p->size / 2;
    if (p->r != (int)ceilf(gfx_px(FIG_REF_C * PIC_K)) || p->size < d * 4) return false;
    for (uint32_t y = 0; y < d; y++) {
        uint32_t i = p->px[y];
        if (i < 2 * d) return false;
        for (uint32_t x = 0; x < d;) {
            if (i + 2 > end) return false;
            const uint32_t n = o[i] & 0x7FFF, take = o[i] & 0x8000 ? 2 : 1 + n;
            if (!n || n > d - x || take > end - i) return false;
            i += take; x += n;
        }
    }
    return true;
}

// ----- kept on flash: to make one its app has to be read, loaded and run, which takes the watch a good part of a second, for every face,
// each time the picker came up. In the face's own data (gone with it), fig__lz'd, a part a key. -----
#define KEEP_PART 3900
#define KEEP_MAX (40 * 1024)
typedef struct { uint32_t look; uint32_t size; int32_t len; uint16_t r; uint8_t edit, v; } keep_t;      // look: what it was made for (pic_look)
static struct { const fig_app_t *app; uint8_t *b; int len, at; keep_t h; } *KP;      // one on its way there, PSRAM
static void keep_key(char k[8], int i) { snprintf(k, 8, "~fp%d", i); }
static uint32_t pic_look(const fig_app_t *app)
{
    const int row = app_row(app);
    const pal_t *p = row >= 0 ? pal_at(row) : NULL;
    return fig__wasm_version(app) * 31 + (p ? (uint32_t)p->pal + 1 : 0);
}
static void keep_end(void) { if (KP) { heap_caps_free(KP->b); heap_caps_free(KP); KP = NULL; } }
/// What it shows has changed: the one on flash isn't it any more.
static void pic_forget(const fig_app_t *app)
{
    char k[8];
    if (KP && KP->app == app) keep_end();
    keep_key(k, 0);
    int n;
    keep_t h;
    if (app && fig_store_get(app, k, &h, sizeof h, &n) == FIG_OK) fig_store_delete(app, k);
}
static void pic_keep(pic_t *p, uint32_t look)
{
    if (KP || !p->app || !p->px || p->kept || !fig__wasm_is(p->app)) return;
    char k[8];
    keep_t was;
    int n;
    keep_key(k, 0);
    if (fig_store_get(p->app, k, &was, sizeof was, &n) == FIG_OK && n == (int)sizeof was && was.v == 1 && was.look == look) { p->kept = true; return; }     // (as good as this one, but for the time in it)
    KP = heap_caps_calloc(1, sizeof *KP, MALLOC_CAP_SPIRAM);
    void *work = KP ? heap_caps_malloc(FIG_LZ_WORK, MALLOC_CAP_SPIRAM) : NULL;
    if (work && (KP->b = heap_caps_malloc(KEEP_MAX, MALLOC_CAP_SPIRAM))) KP->len = fig__lz((const uint8_t *)p->px, (int)p->size, KP->b, KEEP_MAX, work);
    heap_caps_free(work);
    p->kept = true;                                    // (tried, whatever becomes of it)
    if (!KP || !KP->len) { keep_end(); return; }
    KP->app = p->app;
    KP->h = (keep_t){ .look = look, .size = p->size, .len = KP->len, .r = (uint16_t)p->r, .edit = p->edit, .v = 1 };
}
/// A part more of it, on a still screen: a write takes some ms. What it is comes last, so one cut short is none.
static void keep_step(void)
{
    if (!KP) return;
    char k[8];
    const int i = KP->at / KEEP_PART + 1, n = KP->len - KP->at < KEEP_PART ? KP->len - KP->at : KEEP_PART;
    fig_err_t e;
    if (n > 0) { keep_key(k, i); e = fig_store_put(KP->app, k, KP->b + KP->at, n); KP->at += n; }
    else { keep_key(k, 0); e = fig_store_put(KP->app, k, &KP->h, sizeof KP->h); }
    if (e != FIG_OK || n <= 0) keep_end();
}
/// An app's picture from flash (false: none, or of another look).
static bool pic_read(const fig_app_t *app, pic_t *to)
{
    char k[8];
    int n;
    keep_t h;
    keep_key(k, 0);
    if (!fig__wasm_is(app) || fig_store_get(app, k, &h, sizeof h, &n) != FIG_OK || n != (int)sizeof h || h.v != 1 || h.look != pic_look(app)) return false;
    if (h.len < 1 || h.len > KEEP_MAX || h.size > 400 * 1024) return false;
    uint8_t *b = heap_caps_malloc((size_t)h.len, MALLOC_CAP_SPIRAM);
    *to = (pic_t){ .app = app, .r = h.r, .size = h.size, .edit = h.edit, .kept = true, .px = b ? heap_caps_malloc(h.size, MALLOC_CAP_SPIRAM) : NULL };
    bool ok = to->px != NULL;
    for (int at = 0, i = 1; ok && at < h.len; at += n, i++) { keep_key(k, i); ok = fig_store_get(app, k, b + at, h.len - at, &n) == FIG_OK && n > 0; }
    ok = ok && fig__unlz(b, h.len, (uint8_t *)to->px, (int)h.size) == (int)h.size && pic_sound(to);
    heap_caps_free(b);
    if (!ok) { heap_caps_free(to->px); to->px = NULL; }
    return ok;
}
static uint32_t picMade;                               // the last picture's number
static pic_t *pic_place(const fig_app_t *app, int fi)   // its own, or a free one
{
    pic_t *p = app ? pic_of(app) : pic_of_builtin(fi);
    for (int i = 0; !p && i < MAXOFFER; i++) if (!PC[i].app && !PC[i].fi) p = &PC[i];
    return p;
}
/// Its picture from flash, if it has one there. It is asked for once a visit: false from then on.
static bool pic_fetch(const fig_app_t *app)
{
    pic_t got, *p = pic_place(app, -1);
    if (!p || (p->app == app && (p->px || p->asked))) return false;
    if (!pic_read(app, &got)) { *p = (pic_t){ .app = app, .r = (int)ceilf(gfx_px(FIG_REF_C * PIC_K)), .asked = true }; return false; }
    got.ver = ++picMade; got.asked = true;
    ESP_LOGI("face", "%s: its picture came from flash", app->id);
    *p = got;
    return true;
}

/// Makes an app's picture (never inside a draw: it loads the app, and draws in a frame of its own).
static void pic_make(const fig_app_t *app)
{
    pic_t *p = pic_place(app, -1);
    if (!p) return;
    heap_caps_free(p->px);
    *p = (pic_t){ .app = app, .r = (int)ceilf(gfx_px(FIG_REF_C * PIC_K)), .ver = ++picMade, .retry = fig_now() + 5, .asked = true };
    const void *b = fig__blame_push(app);
    if (fig__wasm_face_load(app, false)) {
        const fig_xf_t f = { PIC_K, 0, 0 };
        for (int k = 0; k < 2; k++) {
            if (!gfx_snap_begin()) { p->live = true; p->retry += 25; break; }
            uint8_t *px = gfx_rgb();
            bool ok = app_face_small(app, &f, 1);
            gfx_snap_end();
            if (ok && dirtyAll && k == 0) { refresh(false); continue; }   // its slots, new to the OS: found and asked, then drawn
            if (ok) pic_pack(p, px);
            break;
        }
        gfx_snap_release();
        int row = app_row(app);
        p->edit = row >= 0 && (face_at(row)->n || pal_at(row));
        ESP_LOGI("face", "%s: its picture was made", app->id);
        fig__wasm_face_rest(app);
    }
    fig__blame_pop(b);
}
static void draw_face(int fi, const fig_xf_t *f, float a, bool live, float outlineA);
static void pic_make_builtin(int fi)
{
    if (fi < 0 || fi >= NFACES) return;
    pic_t *p = pic_place(NULL, fi);
    if (!p) return;
    heap_caps_free(p->px);
    *p = (pic_t){ .fi = (int16_t)(fi + 1), .r = (int)ceilf(gfx_px(FIG_REF_C * PIC_K)), .ver = ++picMade, .retry = fig_now() + 5 };
    if (!gfx_snap_begin()) { p->live = true; p->retry += 25; return; }
    uint8_t *px = gfx_rgb();
    const fig_xf_t f = { PIC_K, 0, 0 };
    draw_face(fi, &f, 1, false, 0);
    gfx_snap_end();
    pic_pack(p, px);
    gfx_snap_release();
}

/// The picture where f puts the glass, at alpha a over black. false: there is none.
static bool pic_draw(const pic_t *p, const fig_xf_t *f, float a)
{
    if (!p || !p->px) return false;
    const float s = f->k / PIC_K, R = p->r * s;
    const int cx = (int)roundf(gfx_px(FIG_X(f, C))), cy = (int)roundf(gfx_px(FIG_Y(f, C))), A = (int)(clamp01(a) * 256 + 0.5f);
    gfx_op(cx - R, cy - R, cx + R, cy + R);
    gfx_hash_f(142, (const float[]){ (float)p->ver, (float)cx, (float)cy, s, (float)A }, 5);
    if (gfx_op_skip()) return true;
    int x0 = 0, y0 = 0, x1 = FIG_W, y1 = FIG_H, a0, b0, a1, b1;
    if (gfx__frame_clip_px(&a0, &b0, &a1, &b1)) { x0 = a0; y0 = b0; x1 = a1; y1 = b1; }
    if (x0 < cx - (int)ceilf(R)) x0 = cx - (int)ceilf(R);
    if (y0 < cy - (int)ceilf(R)) y0 = cy - (int)ceilf(R);
    if (x1 > cx + (int)ceilf(R)) x1 = cx + (int)ceilf(R);
    if (y1 > cy + (int)ceilf(R)) y1 = cy + (int)ceilf(R);
    if (x0 >= x1 || y0 >= y1) return true;
    gfx_touch(x0, y0, x1, y1);
    for (int y = y0; y < y1; y++) {
        int sy = (int)floorf((y + 0.5f - cy) / s) + p->r;
        if (sy < 0 || sy >= 2 * p->r) continue;
        const uint16_t *w = (const uint16_t *)p->px + p->px[sy];
        for (int sx = 0, x = x0; sx < 2 * p->r && x < x1;) {
            const int n = *w & 0x7FFF;
            const bool same = *w++ & 0x8000;
            for (int i = 0; i < (same ? 1 : n) && x < x1; i++) {      // (a run of one colour at once, the others one by one)
                int e = (int)ceilf(cx + (sx + (same ? n : i + 1) - p->r) * s - 0.5f);
                if (e > x1) e = x1;
                if (e <= x) continue;
                const uint32_t c = w[i];
                const uint8_t r = (uint8_t)(((c >> 8 & 0xF8) | c >> 13) * A >> 8), g = (uint8_t)(((c >> 3 & 0xFC) | (c >> 9 & 3)) * A >> 8), b = (uint8_t)(((c << 3 & 0xF8) | (c >> 2 & 7)) * A >> 8);
                for (uint8_t *q = gfx_rgb() + (y * FIG_W + x) * 3; c && x < e; x++, q += 3) { q[0] = r; q[1] = g; q[2] = b; }
                x = e;
            }
            w += same ? 1 : n; sx += n;
        }
    }
    return true;
}

/// A face of the picker and the ring round it, as they stand in the middle: drawn once a motion (gfx.h gfx_sprite).
#define CARD_D (2 * ((int)(C * PIC_K) + 8))
typedef struct { const pic_t *p; fig_color_t ring; } card_t;
static void card_draw(void *ctx, int x, int y)
{
    const card_t *q = ctx;
    const fig_xf_t f = { PIC_K, x + CARD_D / 2.0f - C, y + CARD_D / 2.0f - C };
    fig_gfx_arc(x + CARD_D / 2.0f, y + CARD_D / 2.0f, C * PIC_K + 3, 6, 0, 2 * PI_F, q->ring, 1);
    pic_draw(q->p, &f, 1);
}
/// The same, straight into the picture: its rows as they are kept, and the ring (gfx.h gfx_sprite_fill).
static void card_fill(void *ctx, uint16_t *out, int pitch, int r0, int r1)
{
    const card_t *q = ctx;
    const pic_t *p = q->p;
    const int at = CARD_D / 2 - p->r;
    const float R = C * PIC_K + 3;
    const float v[3] = { q->ring.r * 31, q->ring.g * 31, q->ring.b * 31 };
    for (int y = r0; y < r1; y++) {
        uint16_t *o = out + y * pitch;
        memset(o, 0, CARD_D * 2);
        if (y >= at && y < at + 2 * p->r) {
            const uint16_t *w = (const uint16_t *)p->px + p->px[y - at];
            for (int x = at, n; x < at + 2 * p->r; x += n) {
                const uint16_t t = *w++;
                n = t & 0x7FFF;
                if (t & 0x8000) { const uint16_t c = *w++; if (c) for (int i = 0; i < n; i++) o[x + i] = c; }
                else { memcpy(o + x, w, (size_t)n * 2); w += n; }
            }
        }
        const float dy = y + 0.5f - CARD_D / 2.0f, big = (R + 3.5f) * (R + 3.5f) - dy * dy, small = (R - 3.5f) * (R - 3.5f) - dy * dy;
        if (big <= 0) continue;
        const int far = (int)ceilf(sqrtf(big)), near = small > 0 ? (int)sqrtf(small) : 0;
        for (int i = near; i < far && i < CARD_D / 2; i++) {          // (both sides of it at once: it is round)
            const float dx = i + 0.5f, cov = clamp01(3.5f - fabsf(sqrtf(dx * dx + dy * dy) - R));
            if (cov <= 0) continue;
            for (int k = 0; k < 2; k++) {
                uint16_t *z = &o[k ? CARD_D / 2 + i : CARD_D / 2 - 1 - i];
                const int r = (int)lroundf(lerpf((float)(*z >> 11), v[0], cov)), g = (int)lroundf(lerpf((float)(*z >> 6 & 31), v[1], cov)), b = (int)lroundf(lerpf((float)(*z & 31), v[2], cov));
                *z = (uint16_t)(r << 11 | (g << 1 | g >> 4) << 5 | b);
            }
        }
    }
}
static bool card(const pic_t *p, fig_color_t ring, bool now, float cx, float cy, float s, float a)
{
    if (!p || !p->px || !gfx_live_now()) return false;
    card_t q = { p, ring };
    s *= CARD_D / 2.0f;
    if (!GFX_SCALED) gfx_sprite_fill(card_fill);
    const bool did = gfx_sprite(&PC, GFX_SPRITE_RICH | (p->ver << 1 & 0x7FFFFFFE) | now, CARD_D, CARD_D, card_draw, &q, cx - s, cy - s, 2 * s, 2 * s, 0, FIG_H, a);
    gfx_sprite_fill(NULL);
    return did;
}

static void pal_save(void)
{
    for (int row = 0; OP && AF && row < NROWS; row++) {
        char k[16], v[4];
        if (row < NFACES && (OP->stySave[row] || OP->lookSave[row])) {
            if (OP->stySave[row]) { sty_key(k, sizeof k, row); snprintf(v, sizeof v, "%d", OP->sty[row]); settings_set(k, v); }
            if (OP->lookSave[row]) { look_key(k, sizeof k, row); snprintf(v, sizeof v, "%d", OP->look[row]); settings_set(k, v); }
            OP->stySave[row] = OP->lookSave[row] = false;
#ifdef FIG_FRAME_HZ
            pic_drop(pic_of_builtin(row));
#endif
        }
        pal_t *p = row < NFACES ? &OP->p[row] : &AF[row - NFACES].p;
        if (!p->save) continue;
        p->save = false;
#ifdef FIG_FRAME_HZ
        if (row < NFACES) pic_drop(pic_of_builtin(row));
        else
#endif
        if (row >= NFACES) pic_drop(pic_id(AF[row - NFACES].id));
        pal_key(k, sizeof k, row);
        snprintf(v, sizeof v, "%d", p->pal);
        settings_set(k, row < NFACES ? PALS[p->pal].name : v);
    }
}
static void page_to(int i)
{
    uint8_t p[NPG];
    const int n = pages(p);
    i = i < 0 ? 0 : i >= n ? n - 1 : i;
    if (i != M.page) fig_sfx(FIG_SFX_CLICK);
    M.page = i;
    fig_spring_to(&M.pagePos, (float)i);
    fig_spring_to(&M.slotK, n && p[i] == PG_SLOTS ? 1 : 0);
}
/// The knob in the picker: the next face, one a detent; in the editor: the next choice (−1: the page has none, the turn isn't its).
int fig__face_rotary(int d)
{
    int now;
    if (M.mode == 1) {
        int off[MAXOFFER];
        const int last = offered_add(off) - 1, at = (int)roundf(fig_spring_moving(&M.pos) ? M.pos.target : M.pos.value);
        int to = at + fig_rotary_for(d, last);
        to = to < 0 ? 0 : to > last ? last : to;
        if (M.dragging || M.pulling) return 1;
        if (to == at) return 0;
        M.down = false;                     // (a finger resting on it doesn't ask to take it out)
        fig_spring_to(&M.pos, (float)to);
        fig_sfx(FIG_SFX_CLICK);
        return 1;
    }
    const int pg = page_now(), n = choices(pg, &now);
    return n > 1 ? choose(pg, now + fig_rotary_for(d, n)) : -1;
}
// the choices' dots along the glass's right edge, the first at the top
#define PAL_R 214.0f
#define PAL_STEP 9.0f
static float dot_deg(int n, int i) { return (i - (n - 1) / 2.0f) * PAL_STEP; }
static void dots_draw(int pg, const fig_xf_t *f, float a, const fig_theme_t *th)
{
    int now;
    const int n = choices(pg, &now);
    const pal_t *p = pg == PG_COLOR ? pal_at(edit_row()) : NULL;
    for (int i = 0; i < n && n > 1; i++) {
        float t = dot_deg(n, i) * (PI_F / 180), x = C + PAL_R * cosf(t), y = C + PAL_R * sinf(t);
        if (i == now) fig_gfx_arc(FIG_X(f, x), FIG_Y(f, y), 14 * f->k, 3 * f->k, 0, 2 * PI_F, th->onSurface, a);
        fig_circle(f, x, y, p ? 9 : 7, p ? p->sw[i] : i == now ? th->onSurface : th->outline, a);
    }
}
/// The face's size in the editor, and how far up it stands: smaller where "Done" is under it.
static float edit_k(void) { return lerpf(0.56f, 0.78f, clamp01(Mp ? M.slotK.value : 0)); }
static float edit_y(void) { return lerpf(-16, 8, clamp01(Mp ? M.slotK.value : 0)); }

/// An app's face went with its app (an installed one removed): what its slots were filled with too.
void fig__face_forget(const fig_app_t *app)
{
    init();
    if (KP && KP->app == app) keep_end();
    if (Mp && M.land == app) M.land = NULL;
    fig__face_picture_drop(app);
    int row = SC ? app_row(app) : -1;
    if (row >= 0) AF[row - NFACES] = (appf_t){ .f = { .code = "", .name = "" } };
    for (int i = 0; i < 3; i++) {
        char k[16], v[32];
        snprintf(k, sizeof k, "fs%d.%.11s", i, app->id);
        if (settings_get(k, v, sizeof v)) settings_set(k, "");
    }
    char k[16], v[8];
    app_pal_key(k, sizeof k, app->id);
    if (settings_get(k, v, sizeof v)) settings_set(k, "");
}

/// Wear's short text with no container: the icon (or image) and one line; returns its width (draw false: measure only).
static float render_inline(const fig_xf_t *f, float a, float x, float cy, float max_w, const fig_comp_data_t *D, float size, bool draw)
{
    if (D->type == FIG_COMP_EMPTY) return 0;
    bool nd = D->type == FIG_COMP_NO_DATA, err = D->tint == FIG_TINT_ERROR;
    bool img = D->draw_image != NULL, ic = D->icon > 0;
    float iw = (img || ic) ? size + 4 : 0, gap = iw ? 6 : 0;
    char txt[64];
    if (nd) snprintf(txt, sizeof txt, "--");
    else if (D->type == FIG_COMP_LONG_TEXT) snprintf(txt, sizeof txt, "%s", D->long_text);
    else if (D->type == FIG_COMP_SMALL_IMAGE) txt[0] = 0;
    else snprintf(txt, sizeof txt, "%s%s%s", D->text, D->title[0] ? " " : "", D->title);
    const float sizes[4] = { size, size - 2, size - 4, size - 6 };
    fig_text_style_t st;
    const fig_text_layer_t *l = txt[0] ? fit_layer(&FIG_TYPE_TITLE_SMALL, sizes, 4, txt, max_w - iw - gap, &st) : NULL;
    float w = iw + (l ? gap + l->box_w : 0);
    if (!draw) return w;
    if (img) D->draw_image(f, a * (nd ? 0.5f : 1), x + iw / 2, cy, iw, D->image_ctx);
    else if (ic) fig_icon(f, D->icon, x + iw / 2, cy, iw, err ? ERR : nd ? FC[FC_DIM] : FC[FC_ACCENT], a);
    if (l) {
        float dt, dh;
        digit_box(&st, &dt, &dh);
        fig_layer(l, f, x + iw + gap, cy - dt - dh / 2, nd || D->tint == FIG_TINT_QUIET ? FC[FC_DIM] : err ? ERR : FC[FC_INK], a);
    }
    return w;
}

/// The Card face's chip: short text in a tonal pill, centred on (cx, cy).
static void render_chip(const fig_xf_t *f, float a, float cx, float cy, float max_w, const fig_comp_data_t *D)
{
    if (D->type == FIG_COMP_EMPTY) return;
    float w = render_inline(f, a, 0, cy, max_w - 32, D, 24, false), cw = 14 + w + 18;
    fig_rrect(f, cx - cw / 2, cy - 22, cw, 44, 22, FC[FC_CHIP], a);
    render_inline(f, a, cx - cw / 2 + 14, cy, max_w - 32, D, 24, true);
}

// ===== the time: one layer per character, so a changed digit rolls (old up and out, new up and in), clipped to its
// line box; the colon tucked in 2 px each side =====

static void time_strings(char *hm, size_t n, char *hh, char *mm)
{
    struct tm tm;
    if (!fig__clock_now(&tm)) { snprintf(hm, n, "--:--"); snprintf(hh, 4, "--"); snprintf(mm, 4, "--"); return; }
    int h = fig__clock_24h() ? tm.tm_hour : tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
    fig__clock_hm(&tm, hm, n, false);
    snprintf(hh, 4, "%02d", h % 100);               // Bold pads the hour (09 over 41), as Pixel's Bold
    snprintf(mm, 4, "%02d", tm.tm_min % 100);
}

static void roll_set(roll_t *R, const char *s, bool animate)
{
    if (!strcmp(R->cur, s)) return;
    if (animate && strlen(R->cur) == strlen(s) && R->cur[0]) {
        snprintf(R->old, sizeof R->old, "%s", R->cur);
        fig_spring_snap(&R->p, 0); fig_spring_to(&R->p, 1);
        R->rolling = true;
    } else { R->rolling = false; fig_spring_snap(&R->p, 1); }
    snprintf(R->cur, sizeof R->cur, "%s", s);
}

static float char_x(const fig_text_style_t *st, const char *s, int i, float left)
{
    float x = left + fig_text_width_n(st, s, i);
    for (int k = 0; k <= i && s[k]; k++) if (s[k] == ':') x -= k < i ? 4 : 2;
    return x;
}
static float str_w(const fig_text_style_t *st, const char *s)
{
    float w = fig_text_width(st, s);
    for (const char *p = s; *p; p++) if (*p == ':') w -= 4;
    return w;
}

// ----- how the time is written (LOOKS): each character in the place the face's own digits have -----

#define AOD_LINE 3                     // the digits' outline, px
/// A character as its outline: its coverage less the same eroded by a disc of AOD_LINE px. The last few are kept: made once a digit, not
/// once a frame.
typedef struct { uint8_t *px; int w, h; float size; char ch; uint32_t used; } outl_t;
static outl_t *OL;                     // [8], PSRAM
static const uint8_t *outlined(const fig_text_style_t *st, const fig_text_layer_t *l, char c)
{
    static uint32_t tick;
    const int w = l->w, h = l->h, r = AOD_LINE;
    if (!OL && !(OL = heap_caps_calloc(8, sizeof *OL, MALLOC_CAP_SPIRAM))) return NULL;
    outl_t *o = OL;
    for (int i = 0; i < 8; i++) {
        if (OL[i].px && OL[i].ch == c && OL[i].size == st->size && OL[i].w == w && OL[i].h == h) { OL[i].used = ++tick; return OL[i].px; }
        if (!OL[i].px ? o->px != NULL : o->px && OL[i].used < o->used) o = &OL[i];
    }
    heap_caps_free(o->px);
    *o = (outl_t){ .px = heap_caps_malloc((size_t)w * h, MALLOC_CAP_SPIRAM), .w = w, .h = h, .size = st->size, .ch = c, .used = ++tick };
    if (!o->px) return NULL;
    for (int y = 0; y < h; y++)
        for (int i = 0; i < w; i++) {
            int v = l->cov[y * w + i], in = 255;                                  // in: how far inside the glyph (its least neighbour)
            for (int dy = -r; v && in && dy <= r; dy++)
                for (int dx = -r; dx <= r; dx++) {
                    if (dx * dx + dy * dy > r * r + 1) continue;
                    int X = i + dx, Y = y + dy, n = X < 0 || Y < 0 || X >= w || Y >= h ? 0 : l->cov[Y * w + X];
                    if (n < in) in = n;
                }
            o->px[y * w + i] = (uint8_t)(v * (255 - in) / 255);
        }
    return o->px;
}
static void hollow(const fig_xf_t *f, const fig_text_style_t *st, const char *ch, float x, float top, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, ch, 0, 1, FIG_TEXT_LEFT);
    if (!l || l->w <= 0 || l->h <= 0) return;
    const uint8_t *px = outlined(st, l, ch[0]);
    if (!px) { fig_layer(l, f, x, top, fig_color_dim(c, 0.6f), a); return; }      // no memory: the digit itself, dimmer
    fig_text_layer_t o = *l;
    o.cov = px; o.emoji = NULL; o.nemoji = 0;
    fig_layer(&o, f, x, top, c, a);
}
static void dots_char(const fig_xf_t *f, char ch, float x, float y, float w, float h, fig_color_t c, float a)     // 5 × 7
{
    static const uint8_t D[10][7] = {
        { 14, 17, 17, 17, 17, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 }, { 14, 17, 1, 2, 4, 8, 31 }, { 31, 2, 4, 2, 1, 17, 14 }, { 2, 6, 10, 18, 31, 2, 2 },
        { 31, 16, 30, 1, 1, 17, 14 }, { 6, 8, 16, 30, 17, 17, 14 }, { 31, 1, 2, 4, 8, 8, 8 }, { 14, 17, 17, 14, 17, 17, 14 }, { 14, 17, 17, 15, 1, 2, 12 },
    };
    const float px = w * 0.94f / 5, py = h / 7, r = fminf(px, py) * 0.45f;
    for (int j = 0; j < 7; j++)
        for (int i = 0; i < 5; i++)
            if (D[ch - '0'][j] >> (4 - i) & 1) fig_circle(f, x + w / 2 + (i - 2) * px, y + (j + 0.5f) * py, r, c, a);
}
static void segs_char(const fig_xf_t *f, char ch, float x, float y, float w, float h, fig_color_t c, float a)     // seven bars
{
    static const uint8_t S[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };     // a at the top, clockwise, the middle last
    const float t = h * 0.115f, g = 2, l = x + w * 0.10f, r = x + w * 0.90f, m = y + h / 2, b = y + h, rr = t * 0.36f;
    const float hw = r - l - t - 2 * g, vh = h / 2 - t - 2 * g;
    const float R[7][4] = {
        { l + t / 2 + g, y, hw, t }, { r - t, y + t / 2 + g + 1, t, vh + t / 2 - 1 }, { r - t, m + g + 1, t, vh + t / 2 - 1 }, { l + t / 2 + g, b - t, hw, t },
        { l, m + g + 1, t, vh + t / 2 - 1 }, { l, y + t / 2 + g + 1, t, vh + t / 2 - 1 }, { l + t / 2 + g, m - t / 2, hw, t },
    };
    for (int i = 0; i < 7; i++) if (S[ch - '0'] >> i & 1) fig_rrect(f, R[i][0], R[i][1], R[i][2], R[i][3], rr, c, a);
}
static int lookNow;                    // the face being drawn's
static void time_char(const fig_xf_t *f, const fig_text_style_t *st, const char *ch, float x, float top, fig_color_t c, float a)
{
    const char d = ch[0];
    if (a <= 0.004f) return;
    if (!lookNow || d == '-' || d == ' ') { fig_text(st, ch, f, x, top, c, a); return; }
    float dt, dh;
    digit_box(st, &dt, &dh);
    const float w = fig_text_width(st, ch);
    if (lookNow == LK_STRIPES) {                             // the same digits, cut in bands
        int y0, y1;
        gfx_cov_clip_get(&y0, &y1);
        const float band = dh / 9;
        for (int i = -1; i <= 10; i++) {
            const int b0 = (int)lroundf(FIG_Y(f, top + dt + i * band)), b1 = (int)lroundf(FIG_Y(f, top + dt + (i + 0.66f) * band));
            if (b1 <= y0 || b0 >= y1) continue;
            gfx_cov_clip(b0 > y0 ? b0 : y0, b1 < y1 ? b1 : y1);
            fig_text(st, ch, f, x, top, c, a);
            FIG_SEM(host_sem_mute(true));                    // (one digit, drawn in bands: the layout check hears of the first)
        }
        FIG_SEM(host_sem_mute(false));
        gfx_cov_clip(y0, y1);
        return;
    }
    if (d == ':') {
        if (lookNow == LK_OUTLINE) { fig_text(st, ch, f, x, top, c, a); return; }
        const float r = dh * (lookNow == LK_DIGITAL ? 0.058f : 0.062f);
        for (int i = -1; i <= 1; i += 2) {
            const float y = top + dt + dh / 2 + i * dh * 0.2f;
            if (lookNow == LK_DIGITAL) fig_rrect(f, x + w / 2 - r, y - r, 2 * r, 2 * r, r * 0.6f, c, a); else fig_circle(f, x + w / 2, y, r, c, a);
        }
        return;
    }
    if (d < '0' || d > '9') { fig_text(st, ch, f, x, top, c, a); return; }
    if (lookNow == LK_DOTS) dots_char(f, d, x, top + dt, w, dh, c, a);
    else if (lookNow == LK_DIGITAL) segs_char(f, d, x, top + dt, w, dh, c, a);
    else if (lookNow == LK_OUTLINE) hollow(f, st, ch, x, top, c, a);
    else {                                                   // ٠ … ٩, in the middle of the place
        const char ar[3] = { (char)0xD9, (char)(0xA0 + d - '0'), 0 };
        const fig_text_layer_t *l = fig_text_layer(st, ar, 0, 1, FIG_TEXT_LEFT);
        if (l) fig_layer(l, f, x + w / 2 - l->box_w / 2, top, c, a);
    }
}

static void draw_time(const fig_xf_t *f, float a, const fig_text_style_t *st, const roll_t *R, float top, fig_color_t col)
{
    const char *s = R->cur;
    // the prototype's line box (CSS: the font's ascent + descent centred in it) puts the baseline lower than Compose's
    // proportional rule (text.h): move the digits to where the layout has them (the roll's clip stays the line box)
    float as = fig_text_ascent(st), de = fig_text_descent(st), base_css = (st->line - as - de) / 2 + as, base = fig_text_baseline(st);
    float clipTop = top;
    top += base_css - base;
    float left = C - str_w(st, s) / 2;
    float p = R->rolling ? R->p.value : 1, dd = roundf(st->size * 0.32f);
    int cy0, cy1;
    gfx_cov_clip_get(&cy0, &cy1);
    int y0 = (int)floorf(FIG_Y(f, clipTop)), y1 = (int)ceilf(FIG_Y(f, clipTop + st->line));
    if (R->rolling) gfx_cov_clip(y0 > cy0 ? y0 : cy0, y1 < cy1 ? y1 : cy1);
    char ch[2] = { 0, 0 };
    for (int i = 0; s[i]; i++) {
        float x = char_x(st, s, i, left);
        ch[0] = s[i];
        bool changed = R->rolling && R->old[i] != s[i];
        if (!changed) { time_char(f, st, ch, x, top, col, a); continue; }
        char oc[2] = { R->old[i], 0 };
        float ox = char_x(st, R->old, i, C - str_w(st, R->old) / 2);
        time_char(f, st, oc, ox, top - p * dd, col, a * clamp01(1 - p * 1.6f));
        time_char(f, st, ch, x, top + (1 - p) * dd, col, a * clamp01(p * 1.4f - 0.2f));
    }
    if (R->rolling) gfx_cov_clip(cy0, cy1);
}

/// The date: the day's name and its number in a tonal chip (as Pixel), centred on the face, its top at top.
static void draw_date(const fig_xf_t *f, float a, float top)
{
    time_t t = time(NULL);
    if (t < FIG_CLOCK_MIN) {                        // no time: the date's place says so, in tertiary (needs you)
        fig_text_style_t st = fig_text_scaled(&FIG_TYPE_TITLE_SMALL, 26.0f / 28);
        const fig_text_layer_t *l = fig_text_layer(&st, "Time not set", 0, 1, FIG_TEXT_LEFT);
        float dt, dh;
        digit_box(&st, &dt, &dh);
        if (l) fig_layer(l, f, C - l->box_w / 2, top + 18 - dt - dh / 2, TER, a);
        return;
    }
    struct tm tm;
    localtime_r(&t, &tm);
    static const char *DAYS[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    char dn[4];
    snprintf(dn, sizeof dn, "%d", tm.tm_mday);
    fig_text_style_t st = fig_text_scaled(&FIG_TYPE_TITLE_SMALL, 26.0f / 28);
    st.tracking = 1;
    const fig_text_layer_t *dl = fig_text_layer(&st, DAYS[tm.tm_wday], 0, 1, FIG_TEXT_LEFT);
    fig_text_style_t sn = fig_text_scaled(&FIG_TYPE_TITLE_SMALL, 26.0f / 28);
    const fig_text_layer_t *nl = fig_text_layer(&sn, dn, 0, 1, FIG_TEXT_LEFT);
    if (!dl || !nl) return;
    float chipW = nl->box_w + 16, w = dl->box_w + 10 + chipW, x = C - w / 2, cy = top + 18;
    dl = fig_text_layer(&st, DAYS[tm.tm_wday], 0, 1, FIG_TEXT_LEFT);
    float dt, dh;
    digit_box(&st, &dt, &dh);
    fig_layer(dl, f, x, cy - dt - dh / 2, FC[FC_INK], a);
    fig_rrect(f, x + dl->box_w + 10, top, chipW, 36, 10, FC[FC_CHIP], a);
    nl = fig_text_layer(&sn, dn, 0, 1, FIG_TEXT_LEFT);
    if (nl) fig_layer(nl, f, x + dl->box_w + 10 + 8, cy - dt - dh / 2, FC[FC_ONCHIP], a);
}

// ===== a face, drawn =====

static float wake_k(int i, float from) { return M.waking && M.wkOn[i] ? from + (1 - from) * M.wk[i].value : M.waking ? from : 1; }
static float wake_a(int i) { return M.waking ? clamp01((M.wkOn[i] ? M.wk[i].value : 0) * 1.3f) : 1; }
static fig_xf_t about(const fig_xf_t *f, float k, float px, float py) { return fig_xf_in(f, (fig_xf_t){ k, (px - C) * (1 - k), (py - C) * (1 - k) }); }

static void draw_hero(int fi, const fig_xf_t *f, float a)
{
    const fig_app_t *app = heroId[fi][0] ? hero_app(heroId[fi]) : NULL;
    const fig_face_hero_t *H = hero_of(app);
    if (!H) return;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    // its box only (shapes and text clipped to it)
    float x0 = FIG_X(f, HERO_X), y0 = FIG_Y(f, HERO_Y), x1 = FIG_X(f, HERO_X + HERO_W), y1 = FIG_Y(f, HERO_Y + HERO_H);
    if (H->draw) {
        // still only when the app says so: a neighbour in the picker is no exception (the hero draws its app's state
        // now, whatever the face's own motion does; a token for a moving hero skipped frames while it moved, and
        // Companion paged into the picker's middle showed a stale character, 2026-10-24)
        bool still = H->animating && !H->animating();
        int cy0, cy1;
        gfx_cov_clip_get(&cy0, &cy1);
        shape_clip((int)floorf(x0), (int)floorf(y0), (int)ceilf(x1), (int)ceilf(y1));
        gfx_cov_clip((int)floorf(y0) > cy0 ? (int)floorf(y0) : cy0, (int)ceilf(y1) < cy1 ? (int)ceilf(y1) : cy1);
        FIG_SEM({ char nm[40]; snprintf(nm, sizeof nm, "the hero of %s", app->id); host_sem_box_push(nm, x0, y0, x1, y1); });
        if (still) {
            // still: a token stands for it in the frame's hash, so an unchanged hero doesn't make every frame new
            const float v[6] = { x0, y0, x1, y1, a, (float)(heroVer & 0xFFFFFF) };
            gfx_op(gfx_px(x0), gfx_px(y0), gfx_px(x1), gfx_px(y1));
            gfx_hash_f(140, v, 6);
            gfx_hash_bytes(&app, sizeof app);                       // (the user may give the box to another app)
            bool skip = gfx_op_skip();
            gfx_hash_hold(true);
            if (!skip) H->draw(f, a, HERO_X, HERO_Y, HERO_W, HERO_H);
            gfx_hash_hold(false);
        } else H->draw(f, a, HERO_X, HERO_Y, HERO_W, HERO_H);
        FIG_SEM(host_sem_box_pop());
        shape_clip_reset();
        gfx_cov_clip(cy0, cy1);
    }
    int tint = FIG_TINT_NORMAL;
    const char *cap = H->caption ? H->caption(&tint) : NULL;
    fig__set_theme(NULL);
    if (cap && cap[0]) {
        static const float SZ[] = { 24, 22, 20 };
        fig_text_style_t st;
        const fig_text_layer_t *l = fit_layer(&FIG_TYPE_TITLE_SMALL, SZ, 3, cap, 280, &st);   // (under the circles: wider than the box)
        if (l) fig_layer(l, f, C - l->box_w / 2, HERO_CAP_Y, tint == FIG_TINT_ATTENTION ? TER : tint == FIG_TINT_ERROR ? ERR : FC[FC_DIM], a);
    }
}

static void draw_ongoing(int fi, const fig_xf_t *f, float a, bool live)
{
    int i = ongoing_for(fi);
    const og_t *e = i >= 0 ? &og[i] : NULL;
    float k = 1;
    if (live) {
        k = ogScale.value;
        if (!e && ogSnapOn && fig_spring_moving(&ogScale)) e = &ogSnap;         // scaling out after it ended
    }
    if (!e || k <= 0.01f) return;
    const float cx = C, cy = 428;
    fig_xf_t g = about(f, k, cx, cy);
    const fig_theme_t *th = fig_theme_for_seed(fig_app_seed(e->app));
    fig_circle(&g, cx, cy, 18, FC[FC_DISK2], a);
    if (e->o.draw_icon) { fig__set_theme(th); e->o.draw_icon(&g, a, cx, cy, 36); fig__set_theme(NULL); }
    else if (e->o.icon <= 0 && e->app->icon_image) fig_app_icon(&g, a, e->app, cx, cy, 36);   // no icon of its own: the app's
    else fig_icon(&g, e->o.icon > 0 ? e->o.icon : FIG_ICON_PLAY, cx, cy, 22, FC[FC_ACCENT], a);
    float p = e->o.progress;
    if (p < 0) {
        float t = (float)fmod(fig_now(), 1000.0), an = t * 4.2f, len = 1.4f + 0.6f * sinf(t * 2.1f);
        fig_gfx_arc(FIG_X(&g, cx), FIG_Y(&g, cy), 23 * g.k, 4 * g.k, an, an + len, FC[FC_ACCENT], a);
    } else {
        fig_gfx_arc(FIG_X(&g, cx), FIG_Y(&g, cy), 23 * g.k, 4 * g.k, 0, 2 * PI_F, FC[FC_TRACK], a);
        fig_gfx_arc(FIG_X(&g, cx), FIG_Y(&g, cy), 23 * g.k, 4 * g.k, -PI_F / 2, -PI_F / 2 + 2 * PI_F * fmaxf(0.001f, fminf(0.999f, p)), FC[FC_ACCENT], a);
    }
}

/// One face through f at a. live: the face that shows (its motion: roll, wake, pops, the chip's scale); editing: the
/// editor's slot outlines.
/// The minutes round the rim: sixty ticks, lit up to the one that runs.
static void minute_ring(const fig_xf_t *f, float a)
{
    struct tm tm;
    const int m = fig__clock_now(&tm) ? tm.tm_min : 0;
    for (int i = 0; i < 60; i++) {
        const float t = (i * 6 - 90) * (PI_F / 180), cs = cosf(t), sn = sinf(t), r0 = i % 5 ? 216 : 210;
        fig_gfx_line(FIG_X(f, C + cs * r0), FIG_Y(f, C + sn * r0), FIG_X(f, C + cs * 226), FIG_Y(f, C + sn * 226), (i % 5 ? 3 : 5) * f->k,
                     i <= m ? FC[FC_ACCENT] : FC[FC_TRACK], a);
    }
}
static const float MN_TOP[NSTY] = { 112, 62, 206 };                // Minimal's date, by its style; the time 44 px under it

static void draw_face(int fi, const fig_xf_t *f, float a, bool live, float outlineA)
{
    colours(fi);
    const face_t *F = &FACES[fi];
    const int sty = style_of(fi);
    lookNow = look_of(fi);
    char hm[8], hh[4], mm[4];
    time_strings(hm, sizeof hm, hh, mm);
    roll_t tmp[2];
    const roll_t *R0 = &M.roll[0], *R1 = &M.roll[1];
    if (!live) {                                                  // a neighbour in the picker: no motion
        memset(tmp, 0, sizeof tmp);
        snprintf(tmp[0].cur, sizeof tmp[0].cur, "%s", fi == F_BOLD ? hh : hm);
        snprintf(tmp[1].cur, sizeof tmp[1].cur, "%s", mm);
        R0 = &tmp[0]; R1 = &tmp[1];
    }
    float tk = live ? wake_k(0, 0.94f) : 1;
    bool known = fig__clock_known();
    fig_color_t ink = known ? FC[FC_INK] : FC[FC_DIM], bold = known ? FC[FC_BOLD] : FC[FC_DIM];
    switch (fi) {
    case F_MODULAR: {
        fig_xf_t g = about(f, tk, C, 167);
        draw_date(&g, a, 62);
        draw_time(&g, a, &FIG_TYPE_FACE_MODULAR, R0, 100, sty == 2 && known ? FC[FC_ACCENT] : ink);
        if (sty == 1) minute_ring(f, a);
        break;
    }
    case F_BOLD: {
        fig_xf_t g = about(f, tk, C, 233);
        draw_time(&g, a, &FIG_TYPE_FACE_BOLD, R0, 24, bold);
        draw_time(&g, a, &FIG_TYPE_FACE_BOLD, R1, 250, sty == 1 && known ? FC[FC_ACCENT] : bold);
        if (sty == 2) minute_ring(f, a);
        break;
    }
    case F_COMPANION: {
        fig_xf_t g = about(f, tk, C, 143);
        draw_date(&g, a, 58);
        draw_time(&g, a, &FIG_TYPE_FACE_COMPANION, R0, 84, ink);
        break;
    }
    case F_CARD: {
        fig_xf_t g = about(f, tk, C, 188);
        const float cr = sty == 1 ? 100 : 60;
        fig_rrect(&g, 75, 88, 316, 200, cr, sty == 2 ? FC[FC_ACCENT] : FC[FC_DISK], a);
        if (sty == 2) fig_rrect(&g, 80, 93, 306, 190, cr - 5, (fig_color_t){ 0, 0, 0 }, a);
        draw_date(&g, a, 102);
        draw_time(&g, a, &FIG_TYPE_FACE_CARD, R0, 136, ink);
        break;
    }
    case F_MINIMAL: {
        fig_xf_t g = about(f, tk, C, MN_TOP[sty] + 88);
        int ww, wh;
        uint32_t wv;
        const uint16_t *wp = fig__wall(&ww, &wh, &wv);
        if (wp) fig__phone_picture(f, a, wp, ww, wh, wv);    // (the phone darkened it as the user chose, so the time reads on it)
        draw_date(&g, a * 0.9f, MN_TOP[sty]);
        draw_time(&g, a, &FIG_TYPE_FACE_MODULAR, R0, MN_TOP[sty] + 44, ink);
        break;
    }
    case F_ANALOG: {
        fig_xf_t g = about(f, tk, C, C);
        float cx = FIG_X(&g, C), cy = FIG_Y(&g, C), k = g.k;
        if (sty == 4) {                                           // hands over the user's picture (Minimal's)
            int ww, wh;
            uint32_t wv;
            const uint16_t *wp = fig__wall(&ww, &wh, &wv);
            if (wp) fig__phone_picture(f, a, wp, ww, wh, wv);
        }
        for (int idx = 0; idx < 12; idx++) {
            float ang = -PI_F / 2.0f + idx * (PI_F / 6.0f);
            bool card = (idx % 3 == 0);
            if (sty >= 3 && !card) continue;
            if (sty == 1) {                                       // the hours, upright
                char h[4];
                snprintf(h, sizeof h, "%d", idx ? idx : 12);
                fig_text_mid(card ? &FIG_TYPE_NUMERAL_SMALL : &FIG_TYPE_TITLE_MEDIUM, h, &g, C + cosf(ang) * 194, C + sinf(ang) * 194, card ? ink : FC[FC_DIM], a);
                continue;
            }
            if (sty == 2) { fig_circle(&g, C + cosf(ang) * 208, C + sinf(ang) * 208, card ? 8 : 4.5f, card ? FC[FC_ACCENT] : FC[FC_DIM], a); continue; }
            float r0 = (card ? 192.0f : 200.0f) * k;
            float r1 = 216.0f * k;
            float tw = (card ? 4.5f : 2.5f) * k;
            fig_gfx_line(cx + cosf(ang) * r0, cy + sinf(ang) * r0,
                         cx + cosf(ang) * r1, cy + sinf(ang) * r1,
                         tw, card ? ink : FC[FC_DIM], a * 0.9f);
        }
        draw_date(&g, a, sty == 1 ? 92 : 82);
        time_t tnow = time(NULL);
        struct tm tm_now;
        localtime_r(&tnow, &tm_now);
        float ma = -PI_F / 2.0f + (tm_now.tm_min / 60.0f) * 2.0f * PI_F;
        float ha = -PI_F / 2.0f + (((tm_now.tm_hour % 12) + tm_now.tm_min / 60.0f) / 12.0f) * 2.0f * PI_F;
        // Hour hand
        fig_gfx_line(cx, cy, cx + cosf(ha) * 98.0f * k, cy + sinf(ha) * 98.0f * k,
                     8.5f * k, ink, a);
        // Minute hand
        fig_gfx_line(cx, cy, cx + cosf(ma) * 154.0f * k, cy + sinf(ma) * 154.0f * k,
                     5.5f * k, FC[FC_ACCENT], a);
        // Center pivot ring
        fig_circle(&g, C, C, 7.5f, FC[FC_ACCENT], a);
        fig_circle(&g, C, C, 2.5f, fig_rgb(0, 0, 0), a);
        break;
    }
    }
    // the slots
    for (int si = 0; si < F->n; si++) {
        const slot_t *s = slot_in(fi, si);
        slotc_t *c = &SC[fi * 3 + si];
        fig_comp_data_t D;
        effective(&c->d, &D);
        float sk = live ? wake_k(1 + si, 0.8f) : 1, sa = a * (live ? wake_a(1 + si) : 1);
        if (sa <= 0.004f) continue;
        if (s->shape == SH_CIRCLE) {
            float sx = slot_x(fi, si);
            fig_xf_t g = about(f, sk, sx, s->y);
            render_circle(&g, sa, sx, s->y, s->d, &D, live ? c : NULL);
            if (live && M.pressedSlot == si && D.type != FIG_COMP_EMPTY) fig_circle(&g, sx, s->y, s->d / 2, FC[FC_INK], sa * FIG_STATE_PRESSED);
        } else if (s->shape == SH_CHIP) {
            fig_xf_t g = about(f, sk, s->x, s->y);
            render_chip(&g, sa, s->x, s->y, s->d, &D);
        }
        // (Bold's inline slot: with its date row, below)
    }
    if (fi == F_BOLD) {
        // the middle row: the date and the slot, centred together (22 px apart)
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        static const char *DAYS[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
        char ds[16] = "";
        if (t >= FIG_CLOCK_MIN) snprintf(ds, sizeof ds, "%s %d", DAYS[tm.tm_wday], tm.tm_mday);
        else snprintf(ds, sizeof ds, "TIME NOT SET");      // (in tertiary: needs you)
        fig_text_style_t st = FIG_TYPE_TITLE_MEDIUM;
        st.tracking = 1;
        const fig_text_layer_t *dl = ds[0] ? fig_text_layer(&st, ds, 0, 1, FIG_TEXT_LEFT) : NULL;
        fig_comp_data_t D;
        effective(&SC[fi * 3].d, &D);
        float sw = render_inline(f, a, 0, 227, 150, &D, 28, false), dw = dl ? dl->box_w : 0;
        float w = dw + (sw > 0 && dw > 0 ? 22 : 0) + sw, x = C - w / 2;
        if (dl) {
            float dt, dh;
            digit_box(&st, &dt, &dh);
            dl = fig_text_layer(&st, ds, 0, 1, FIG_TEXT_LEFT);
            fig_layer(dl, f, x, 227 - dt - dh / 2, t >= FIG_CLOCK_MIN ? FC[FC_INK] : TER, a);
        }
        float sk = live ? wake_k(1, 0.8f) : 1, sa = a * (live ? wake_a(1) : 1);
        fig_xf_t g = about(f, sk, x + w - sw / 2, 227);
        if (sw > 0) render_inline(&g, sa, x + w - sw, 227, 150, &D, 28, true);
    }
    if (F->hero) {
        float hk = live ? wake_k(4, 0.9f) : 1;
        fig_xf_t g = about(f, hk, HERO_X + HERO_W / 2, HERO_Y + HERO_H / 2);
        draw_hero(fi, &g, a);
    }
    // the OS's layer: the unread dot at 9 o'clock, the ongoing activity at 6
    if (fig_notes_unread() > 0) fig_circle(f, 16, C, 6, TER, a);
    if (live || fi != curFace) draw_ongoing(fi, f, a, live);
    // the editor: the slots outlined, dashed (the hero's in tertiary)
    if (outlineA > 0.004f) {
        const fig_theme_t *th = fig_theme_for_seed(fig_system_seed());
        for (int si = 0; si < F->n; si++) {
            const slot_t *s = slot_in(fi, si);
            if (s->shape == SH_CIRCLE) {
                dashed_ring(f, a * outlineA * 0.8f, s->x, s->y, s->d / 2 + 4.5f, th->primary);
                if (!slot_filled(fi, si)) fig_icon(f, FIG_ICON_ADD, s->x, s->y, FIG_ICON_SIZE_M, th->primary, a * outlineA);
            }
            else if (s->shape == SH_CHIP) dashed_rrect(f, a * outlineA * 0.8f, s->x - s->d / 2 - 3, s->y - 27, s->d + 6, 54, 27, th->primary);
            else dashed_rrect(f, a * outlineA * 0.8f, C - 120, s->y - 27, 240, 54, 17, th->primary);
        }
        if (F->hero) dashed_rrect(f, a * outlineA * 0.8f, HERO_X - 3, HERO_Y - 3, HERO_W + 6, HERO_H + 36 + 6, 28, TER);
    }
}

// ===== the always-on face (board_ambient: the panel lit while the screen is off) =====
// A drawing of its own, not the face dimmed: hollow digits where the face has its time (nothing jumps as it sleeps or
// wakes), one quiet line with the date and the battery, everything else true black. No chips, discs, slots, wallpaper
// or seconds: an AMOLED pays for what is lit, and what is lit for hours burns in.

#define AOD_INK 0.72f                  // the outline's and the hands' light
#define AOD_QUIET 0.62f                // the quiet line's

static void hollow_time(const fig_xf_t *f, const fig_text_style_t *st, const char *s, float top, fig_color_t c)
{
    float as = fig_text_ascent(st), de = fig_text_descent(st);
    top += (st->line - as - de) / 2 + as - fig_text_baseline(st);                 // where draw_time puts them
    float left = C - str_w(st, s) / 2;
    char ch[2] = { 0, 0 };
    for (int i = 0; s[i]; i++) {
        ch[0] = s[i];
        float x = char_x(st, s, i, left);
        if (s[i] == ':' || s[i] == '-') fig_text(st, ch, f, x, top, fig_color_dim(c, 0.7f), 1);   // (too small to be hollow)
        else if (lookNow == LK_CLASSIC || lookNow == LK_STRIPES) hollow(f, st, ch, x, top, c, 1);
        else time_char(f, st, ch, x, top, c, 1);                                                // (they light little as they are)
    }
}
/// The date and the battery, one line centred on (C, cy): "TUE 29  82%".
static void quiet_line(const fig_xf_t *f, float cy)
{
    static const char *DAYS[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    bool usb = false, charging = false;
    int pct = board_battery(&usb, &charging);
    char b[32] = "", p[12] = "";
    if (pct >= 0) snprintf(p, sizeof p, "%d%%", pct > 100 ? 100 : pct);
    if (t >= FIG_CLOCK_MIN) snprintf(b, sizeof b, "%s %d%s%s", DAYS[tm.tm_wday], tm.tm_mday, p[0] ? "   " : "", p);
    else snprintf(b, sizeof b, "Time not set");
    fig_text_style_t st = fig_text_scaled(&FIG_TYPE_TITLE_SMALL, 26.0f / 28);
    st.tracking = 1;
    layer_c(f, 1, fig_text_layer(&st, b, 0, 1, FIG_TEXT_LEFT), &st, C, cy, fig_color_dim(FC[FC_DIM], AOD_QUIET));
}
/// A hand as its outline, from the pivot out.
static void hollow_hand(const fig_xf_t *f, float ang, float len, float w, fig_color_t c)
{
    float x = FIG_X(f, C), y = FIG_Y(f, C), k = f->k, cs = cosf(ang), sn = sinf(ang);
    fig_gfx_line(x + cs * 14 * k, y + sn * 14 * k, x + cs * len * k, y + sn * len * k, w * k, c, 1);
    fig_gfx_line(x + cs * 14 * k, y + sn * 14 * k, x + cs * len * k, y + sn * len * k, (w - 4.5f) * k, fig_rgb(0, 0, 0), 1);
}
static void draw_ambient(int fi, const fig_xf_t *f)
{
    colours(fi);
    lookNow = look_of(fi);
    char hm[8], hh[4], mm[4];
    time_strings(hm, sizeof hm, hh, mm);
    fig_color_t ink = fig_color_dim(FC[FC_INK], AOD_INK);
    switch (fi) {
    case F_BOLD:
        hollow_time(f, &FIG_TYPE_FACE_BOLD, hh, 24, fig_color_dim(FC[FC_BOLD], AOD_INK));
        hollow_time(f, &FIG_TYPE_FACE_BOLD, mm, 250, fig_color_dim(FC[FC_BOLD], AOD_INK));
        quiet_line(f, 227);
        break;
    case F_COMPANION: quiet_line(f, 76); hollow_time(f, &FIG_TYPE_FACE_COMPANION, hm, 84, ink); break;
    case F_CARD: quiet_line(f, 120); hollow_time(f, &FIG_TYPE_FACE_CARD, hm, 136, ink); break;
    case F_MINIMAL: { const float y = MN_TOP[style_of(fi)]; quiet_line(f, y + 18); hollow_time(f, &FIG_TYPE_FACE_MODULAR, hm, y + 44, ink); break; }
    case F_ANALOG: {
        struct tm tm;
        for (int i = 0; i < 4; i++) {
            float an = i * PI_F / 2, cs = cosf(an), sn = sinf(an);
            fig_gfx_line(FIG_X(f, C + cs * 200), FIG_Y(f, C + sn * 200), FIG_X(f, C + cs * 214), FIG_Y(f, C + sn * 214), 3 * f->k, fig_color_dim(ink, 0.7f), 1);
        }
        if (!fig__clock_now(&tm)) { quiet_line(f, 336); break; }
        // the line on the side no hand crosses (below, else above; none when both are)
        const float hh12 = (tm.tm_hour % 12) + tm.tm_min / 60.0f, mm12 = tm.tm_min / 5.0f;
        const bool low = (hh12 > 4.2f && hh12 < 7.8f) || (mm12 > 4 && mm12 < 8);
        const bool high = hh12 > 10.2f || hh12 < 1.8f || mm12 > 10 || mm12 < 2;
        if (!low) quiet_line(f, 336); else if (!high) quiet_line(f, 130);
        hollow_hand(f, -PI_F / 2 + hh12 * PI_F / 6, 100, 12, ink);
        hollow_hand(f, -PI_F / 2 + tm.tm_min * PI_F / 30, 158, 9, ink);
        fig_circle(f, C, C, 5, ink, 1);
        break;
    }
    default: quiet_line(f, 80); hollow_time(f, &FIG_TYPE_FACE_MODULAR, hm, 100, ink); break;
    }
    if (fig_notes_unread() > 0) fig_circle(f, 24, C, 5, fig_color_dim(TER, AOD_QUIET), 1);        // something waits
}

/// Pure #000000 behind it, and the whole moved up to ±4 px, another way each minute (no pixel is lit for good).
void fig__face_ambient_draw(void)
{
    init();
    if (!SC) return;
    static const int8_t SHIFT[12][2] = {
        { 0, 0 }, { 4, 0 }, { 4, 4 }, { 0, 4 }, { -4, 4 }, { -4, 0 },
        { -4, -4 }, { 0, -4 }, { 4, -4 }, { 2, 0 }, { 0, 2 }, { -2, 0 },
    };
    int slot = (int)((time(NULL) / 60) % 12);
    if (slot < 0) slot = 0;
    const fig_xf_t id = { 1, 0, 0 };
    const fig_xf_t f = { 1, (float)SHIFT[slot][0], (float)SHIFT[slot][1] };
    fig_rrect(&id, 0, 0, FIG_REF_W, FIG_REF_H, 0, (fig_color_t){ 0, 0, 0 }, 1);
    const fig_app_t *fa = drawn_face();
    if (app_draws(fa, true, &f, 1)) return;
    draw_ambient(curFace >= 0 && curFace < NFACES ? curFace : 0, &f);
}

// ===== the screen's part (home.c calls these for the face page) =====

static void set_face(int fi);
static void face_chosen(void);
static int offeredIdx(int fi, const int *off, int n) { for (int i = 0; i < n; i++) if (off[i] == fi) return i; return 0; }

bool fig__face_ring(int *r, int box[4])
{
    const fig_app_t *fa = drawn_face();
    if (!SC || !fa || !fa->face_moving || !faceDrew || !ring.r || M.mode != 0 || M.waking || clamp01(M.zoom.value) <= 0.999f || M.editK.value >= 0.001f) return false;
    if (ongoing_for(shown_row()) >= 0 || (ogSnapOn && fig_spring_moving(&ogScale))) return false;   // its chip stands across the ring's edge
    *r = ring.r; memcpy(box, ring.box, sizeof ring.box);
    return true;
}

void fig__face_draw(const fig_xf_t *f, float a)
{
    init();
    if (!SC) return;
    float z = clamp01(M.zoom.value), ek = M.editK.value;
    const fig_app_t *fa = drawn_face();
    if (M.mode == 0 && z > 0.999f && ek < 0.001f && !M.land) {
        fig_xf_t g = about(f, wake_k(0, 0.94f), C, C);
        faceDrew = app_face(fa, &g, a);
        if (!faceDrew) { draw_face(curFace, f, a, true, 0); return; }
        colours(curFace);
        if (fig_notes_unread() > 0) fig_circle(f, 16, C, 6, TER, a);
        draw_ongoing(shown_row(), f, a, true);
        return;
    }
    const int cur = fa ? shown_entry() : curFace;
    // the picker (faces at 0.6, side by side) and the editor (the face at 0.86 with its slots outlined)
    int off[MAXOFFER], n = offered_add(off);
    float k = lerpf(1, 0.6f, 1 - z), gap = 466 * k + 22;
    const fig_theme_t *th = fig_theme_for_seed(fig_system_seed());
    for (int i = 0; i < n; i++) {
        int fi = off[i];
        float o = (i - M.pos.value) * gap;
        if (fabsf(o) >= 466) continue;
        if (z > 0.999f && fi != cur) continue;
        const bool grows = M.land && fi == cur;
        float kk = k * lerpf(1, edit_k(), ek), ty = edit_y() * ek - 44 * (1 - z);
        if (i == (int)roundf(M.pos.value) && M.mode == 1) ty -= M.upY;
        fig_xf_t g = fig_xf_in(f, (fig_xf_t){ kk, o, ty });
        if ((M.mode == 1 || z < 0.999f || grows) && ek < 0.004f && M.editK.target == 0 && fi != E_ADD) {          // as it moves: one picture, its ring in it
            const pic_t *p = fi >= NFACES ? pic_of(fig_app_at(fi - NFACES)) :
#ifdef FIG_FRAME_HZ
                fi != curFace || (ongoing_for(shown_row()) < 0 && !(fi == F_COMPANION && heroId[fi][0])) ? pic_of_builtin(fi) :
#endif
                NULL;
            if (card(p, fi == cur ? th->surfaceContainerHigh : th->surfaceContainerLow, fi == cur, FIG_X(f, C + o), FIG_Y(f, C + ty), kk / PIC_K * f->k, a)) continue;
        }
        if (z < 0.999f) {
            float rr = 233 * kk + 3 * f->k;
            fig_gfx_arc(FIG_X(f, C + o), FIG_Y(f, C + ty), rr, 6 * f->k, 0, 2 * PI_F, fi == cur ? th->surfaceContainerHigh : th->surfaceContainerLow, a);
        }
        if (fi == E_ADD) {
            fig_circle(f, C + o, C + ty, 62, th->surfaceContainerHigh, a * (1 - z));
            fig_icon(f, FIG_ICON_ADD, C + o, C + ty, FIG_ICON_SIZE_L, th->onSurface, a * (1 - z));
            continue;
        }
        if (fi >= NFACES) {                                       // an app as the face: its face screen, small
            const fig_app_t *ap = fig_app_at(fi - NFACES);
            if (ap && ap->face_draw) {
                const pic_t *p = pic_of(ap);                          // the others: pictures
                bool ok = (!(M.mode == 1 || grows) || !p || !p->px) && ((fi == cur || (p && p->live && fabsf(o) < 1)) && app_face_small(ap, &g, a));
                ok = ok || pic_draw(p, &g, a);
                int r = fi == cur && ek > 0.004f ? app_row(ap) : -1;      // the editor: its slots outlined
                for (int si = 0; r >= 0 && si < face_at(r)->n; si++) {
                    const slot_t *s = slot_in(r, si);
                    dashed_ring(&g, a * ek * clamp01(M.slotK.value) * 0.8f, s->x, s->y, s->d / 2 + 4.5f, th->primary);
                }
                fig__set_theme(fig_theme_for_seed(fig_app_seed(ap)));
                if (!ok) fig_app_icon(&g, a, ap, C, C, 200);
                fig__set_theme(NULL);
            } else if (ap && ap->face_screen && ap->face_screen->draw) {
                fig__set_theme(fig_theme_for_seed(fig_app_seed(ap)));
                shape_clip((int)FIG_X(&g, 0), (int)FIG_Y(&g, 0), (int)FIG_X(&g, FIG_REF_W) + 1, (int)FIG_Y(&g, FIG_REF_H) + 1);
                shape_clip_round(true);
                ap->face_screen->draw(&g, a);
                shape_clip_reset();
                fig__set_theme(NULL);
            }
            continue;
        }
#ifdef FIG_FRAME_HZ
        if (M.mode == 1 && ek < 0.004f && (fi != curFace || (ongoing_for(shown_row()) < 0 && !(fi == F_COMPANION && heroId[fi][0]))) && pic_draw(pic_of_builtin(fi), &g, a)) continue;
#endif
        draw_face(fi, &g, a, fi == curFace, fi == curFace ? ek * clamp01(M.slotK.value) : 0);
    }
    if (M.mode == 1 || z < 0.999f) {                             // the face's name over the picker
        int i = (int)roundf(clamp01(M.pos.value / fmaxf(1, n - 1)) * (n - 1));
        if (i >= 0 && i < n) {
            fig__set_theme(th);
            fig_text_c(&FIG_TYPE_TITLE_SMALL, entry_name(off[i]), f, C, 10, th->onSurface, a * (1 - z));
            fig__set_theme(NULL);
        }
    }
    if (ek > 0.004f) {
        fig__set_theme(th);
        uint8_t pg[NPG];
        const int np = pages(pg);
        for (int i = 0; i < np; i++) {                            // the page's name, sliding with it; what it picked under it
            const float d = i - M.pagePos.value, pa = a * ek * clamp01(1 - fabsf(d) * 1.8f);
            if (pa <= 0.004f) continue;
            int now;
            const int nc = choices(pg[i], &now);
            const float x = C + d * 120;
            fig_text_c(&FIG_TYPE_TITLE_SMALL, pg[i] == PG_STYLE ? "Style" : pg[i] == PG_TIME ? "Time" : pg[i] == PG_COLOR ? "Color" : "Tap a slot", f, x, 12, th->onSurface, pa);
            if (pg[i] <= PG_TIME && nc) fig_text_c(&FIG_TYPE_BODY_SMALL, pg[i] == PG_TIME ? LOOKS[now] : STYLES[edit_row()][now], f, x, 46, th->onSurfaceVariant, pa);
            dots_draw(pg[i], f, pa, th);
        }
        fig__set_theme(NULL);
    }
}

// ----- a face taken out of the picker, and put back (its last entry) -----

static int askedEntry = -1;
static void remove_yes(void *ctx)
{
    (void)ctx;
    int off[MAXOFFER], n = offered(off), i = 0;
    while (i < n && off[i] != askedEntry) i++;
    if (i == n || n < 2) return;
    if (off[i] == shown_entry()) {                           // it shows: the one beside it does now
        const int to = off[i + 1 < n ? i + 1 : i - 1];
        if (to >= NFACES) { fig_face_app_set(fig_app_at(to - NFACES), true); faceDrew = true; } else { set_face(to); face_chosen(); }
    }
    entry_hide(askedEntry, true);
    n = offered_add(off);
    if (M.pos.target > n - 1) fig_spring_to(&M.pos, n - 1);
}
static void remove_ask(void)
{
    int off[MAXOFFER], n = offered(off), i = (int)roundf(M.pos.value);
    if (i < 0 || i >= n) return;
    if (n < 2) { fig_sfx(FIG_SFX_FAILURE); return; }          // (the last one stays)
    askedEntry = off[i];
    char t[48];
    snprintf(t, sizeof t, "Remove %s?", entry_name(askedEntry));
    fig_sfx(FIG_SFX_CLICK);
    fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = t, .text = "It can be added again after the last face.", .on_confirm = remove_yes });
}

typedef struct { fig_list_t L; int n, e[MAXOFFER]; } more_t;
static more_t *MF;
static void more_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx) { fig_app_icon(f, a, ctx, cx, cy, size); }
static void more_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Add a face", w / 2, 32); return; }
    const bool shop = i > MF->n;
    const int e = shop ? 0 : MF->e[i - 1];
    fig_button_t b = { .icon = shop ? FIG_ICON_OPEN_IN_NEW : e < NFACES ? FIG_ICON_WATCH : -1, .label = shop ? "Get more" : entry_name(e), .sub = shop ? "In the Store" : NULL,
                       .kind = FIG_BTN_CONTAINER, .trailing = FIG_TRAIL_NONE };
    if (!shop && e >= NFACES) { b.draw_avatar = more_avatar; b.ctx = (void *)fig_app_at(e - NFACES); }
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}
extern const fig_screen_t FIG_SCREEN_MORE_FACES;
static const fig_app_t *shop_app(void) { return fig__app_any("shop"); }
static void more_enter(void)
{
    if (!fig__screen_mem(&MF, sizeof *MF, &FIG_SCREEN_MORE_FACES)) return;
    MF->n = faces_in(MF->e, true);
    fig_list_t *L = &MF->L;
    L->n = 1 + MF->n + (shop_app() ? 1 : 0); L->draw = more_row;
    for (int i = 0; i < L->n; i++) { L->h[i] = i ? 104 : FIG_LIST_HEADER_H; L->w[i] = i ? FIG_ROW_W : FIG_LIST_HEADER_W; L->r0[i] = i ? FIG_RADIUS_L : 0; }
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void more_step(float dt) { if (MF) fig_list_step(&MF->L, dt); }
static void more_draw(const fig_xf_t *f, float a) { if (MF) fig_list_draw(&MF->L, f, a); }
static void more_press(float x, float y, bool d) { if (MF) fig_list_press(&MF->L, x, y, d); }
static bool more_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return MF && fig_list_drag(&MF->L, p, axis, dy); }
static void more_tap(float x, float y)
{
    const int i = MF ? fig_list_hit(&MF->L, x, y) : 0;
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i > MF->n) { fig__face_leave(); fig_nav_jump(NULL); shop_app()->on_open(); return; }
    const int e = MF->e[i - 1];
    entry_hide(e, false);
    int off[MAXOFFER], n = offered(off);
    fig_spring_snap(&M.pos, offeredIdx(e, off, n));
    fig_nav_back();
}
const fig_screen_t FIG_SCREEN_MORE_FACES = { .name = "more faces", .enter = more_enter, .step = more_step, .draw = more_draw, .press = more_press,
                                             .tap = more_tap, .drag = more_drag };

void fig__face_step(float dt, bool visible)
{
    init();
    if (!SC) return;
    // the minute: the digits roll (on the face that shows)
    char hm[8], hh[4], mm[4];
    time_strings(hm, sizeof hm, hh, mm);
    bool anim = visible && M.mode == 0;
    roll_set(&M.roll[0], curFace == F_BOLD ? hh : hm, anim && M.roll[0].cur[0]);
    roll_set(&M.roll[1], mm, anim && M.roll[1].cur[0]);
    for (int i = 0; i < 2; i++) if (M.roll[i].rolling && !fig_spring_step(&M.roll[i].p, dt)) M.roll[i].rolling = false;
    // the slots: asked again when a provider says so, once a second, and when the minute changes
    time_t t = time(NULL);
    int minute = (int)(t / 60);
    double now = fig_now();
    bool tick = now - M.secT >= 5;
    if (tick) M.secT = now;
    if (minute != M.lastMin) {
        M.lastMin = minute;
        dirtyAll = true;
#ifdef FIG_FRAME_HZ
        for (int i = 0; PC && i < MAXOFFER; i++) if (!PC[i].app && PC[i].fi) pic_drop(&PC[i]);
#endif
    }
    if (dirtyAll || ndirty) refresh(false);
    // the shown face (and the picker's neighbours) asked again every 5 s: providers that never say they changed (the
    // battery's level) stay current; a slot past its valid_until is asked once more before it shows "--" (Wear asks
    // again at expiry), so a provider that extends its validity needs no call of its own
    const int row = shown_row();
    for (int fi = 0; fi < NROWS; fi++) {
        if (fi != row && M.mode != 1) continue;
        for (int si = 0; si < face_at(fi)->n; si++) {
            slotc_t *c = &SC[fi * 3 + si];
            bool expired = c->d.valid_until > 0 && now >= c->d.valid_until && !c->expiredAsked;
            if (tick || expired) { query(fi, si); c->expiredAsked = expired && c->d.valid_until > 0 && now >= c->d.valid_until; }
        }
    }
    for (int si = 0; row >= 0 && si < face_at(row)->n; si++) { slotc_t *c = &SC[row * 3 + si]; fig_spring_step(&c->arc, dt); fig_spring_step(&c->pop, dt); }
    // the ongoing chip: scales in for a new one, out when it ends (drawn from a snapshot while it goes)
    ongoing_timeouts();
    int oi = ongoing_for(shown_row());
    const fig_app_t *oa = oi >= 0 ? og[oi].app : NULL;
    if (oa != ogShown) {
        if (oi >= 0) { fig_spring_to(&ogScale, 1); if (!visible) fig_spring_snap(&ogScale, 1); }
        else { fig_spring_to(&ogScale, 0); if (!visible) fig_spring_snap(&ogScale, 0); }
        ogShown = oa;
    }
    if (oi >= 0) { ogSnap = og[oi]; ogSnapOn = true; }
    fig_spring_step(&ogScale, dt);
    // wake
    if (M.waking) {
        M.wakeT += dt;
        static const float DELAY[5] = { 0, 0.06f, 0.105f, 0.15f, 0.04f };
        bool any = false;
        for (int i = 0; i < 5; i++) {
            if (!M.wkOn[i] && M.wakeT >= DELAY[i]) { M.wkOn[i] = true; fig_spring_init(&M.wk[i], 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.001f); fig_spring_to(&M.wk[i], 1); }
            if (!M.wkOn[i]) any = true;
            else if (fig_spring_step(&M.wk[i], dt)) any = true;
        }
        if (!any) M.waking = false;
    }
    // the picker and the editor
    fig_spring_step(&M.zoom, dt);
    if (!M.dragging) fig_spring_step(&M.pos, dt);
    fig_spring_step(&M.editK, dt);
    const bool picks = M.mode == 1 && visible, moves = M.dragging || M.down || fig_spring_moving(&M.pos) || fig_spring_moving(&M.zoom);
    if (moves) M.movedAt = now;
    if (picks && PC) {
        int off[MAXOFFER], n = offered(off), best = -1, near = -1;
        for (int i = 0; i < n; i++) {
            const float far = fabsf(i - M.pos.value);
            const fig_app_t *ap = off[i] >= NFACES ? fig_app_at(off[i] - NFACES) : NULL;
            pic_t *p = ap ? pic_of(ap) : pic_of_builtin(off[i]);
#ifndef FIG_FRAME_HZ
            if (!ap) continue;
#endif
            if (ap ? !ap->face_draw : off[i] == curFace && (ongoing_for(shown_row()) >= 0 || (off[i] == F_COMPANION && heroId[off[i]][0]))) continue;
            if (p && p->px) { if (far > 5 && p->kept) pic_drop(p); continue; }      // (it is a moment's work from flash)
            if (ap && !(p && p->asked) && far < 4.5f && (near < 0 || far < fabsf(near - M.pos.value))) near = i;
            if (p && now < p->retry) continue;
            if (best < 0 || far < fabsf(best - M.pos.value)) best = i;
        }
        // from flash: one a frame, as it moves too. The nearest with none there is made, one a frame: only once the hand rests, or the
        // crown's next click waited for a whole app to be read and run
        if (near >= 0) pic_fetch(fig_app_at(off[near] - NFACES));
        else if (best >= 0 && now - M.movedAt > 0.5) {
            if (off[best] < NFACES) pic_make_builtin(off[best]); else pic_make(fig_app_at(off[best] - NFACES));
        }
    }
    if (!moves && !(M.land && M.mode == 0) && now - M.movedAt > 0.5) {
        for (int i = 0; PC && !KP && i < MAXOFFER; i++) if (PC[i].app && PC[i].px && !PC[i].kept) { pic_keep(&PC[i], pic_look(PC[i].app)); break; }      // (one at a time)
        keep_step();
    }
    if (M.land && M.mode == 0 && !fig_spring_moving(&M.zoom)) {        // its picture stands on the whole glass: now it itself, which takes a moment
        const fig_app_t *const app = M.land;
        M.land = NULL;
        gfx_sprites_drop();
        fig__face_pictures_free();
        if (fig_face_app() == app) fig__wasm_face_load(app, true);
    }
    if (M.mode == 0 && M.zoom.value > 0.999f && !M.land) fig__face_pictures_free();
    fig_spring_step(&M.pagePos, dt); fig_spring_step(&M.slotK, dt);
    { extern void fig__list_moves(bool on); fig__list_moves(M.land || M.waking || M.dragging || M.pulling || fig_spring_moving(&M.pos) || fig_spring_moving(&M.zoom) || fig_spring_moving(&M.editK) || fig_spring_moving(&M.pagePos)); }
    if (M.mode == 1 && !M.pulling && M.upY != 0) { M.upY *= expf(-dt * 18); if (fabsf(M.upY) < 0.5f) M.upY = 0; }
    // long press on the face: the picker
    if (M.down && !M.lpFired && M.mode == 0 && visible && now - M.downT >= 0.5) {
        M.lpFired = true; M.pressedSlot = -1;
        fig__face_picker();
    }
    if (M.down && !M.lpFired && M.mode == 1 && visible && !M.dragging && now - M.downT >= 0.5) {      // held in the picker: take it out
        M.lpFired = true;
        remove_ask();
    }
}

void fig__face_wake(void)
{
    init();
    if (M.mode != 0 || fig_nav_top() != fig_nav_root() || fig__home_page() != FIG_PAGE_FACE) return;
    M.waking = true; M.wakeT = 0;
    fig__wall_play();                  // (a picture that moves: twice, then it rests)
    memset(M.wkOn, 0, sizeof M.wkOn);
}

/// Something at the face's rim takes a tap (the chip at 6 o'clock).
bool fig__face_chip(void) { return Mp && ongoing_for(shown_row()) >= 0; }
bool fig__face_editing(void) { return Mp && M.mode != 0; }

static const fig_app_t *faceApp;
static bool faceAppRead;
static bool faceLent;              // an app is the face, and the face screen is the root only while the picker shows
static int shown_entry(void)       // the entry the picker starts on: the app that is the face, else the face
{
    const fig_app_t *fa = fig_face_app();
    for (int i = 0; fa && i < fig_app_count(); i++) if (fig_app_at(i) == fa) return NFACES + i;
    return curFace;
}

void fig__face_picker(void)
{
    init();
    if (M.mode != 0) return;
    int off[MAXOFFER], n = offered(off);
    M.mode = 1;
    fig_spring_to(&M.zoom, 0);
    fig_spring_snap(&M.pos, offeredIdx(shown_entry(), off, n));
    fig_sfx(FIG_SFX_CLICK);
    M.land = NULL;
    // the face that shows, as it is now: it is loaded, and drawn by its app in every frame of the way it was the slowest thing here
    if (!PC) PC = heap_caps_calloc(MAXOFFER, sizeof *PC, MALLOC_CAP_SPIRAM);
    const fig_app_t *fa = drawn_face();
    if (PC && fa) { pic_drop(pic_of(fa)); pic_make(fa); }
#ifdef FIG_FRAME_HZ
    else if (PC && !fig_face_app()) { pic_drop(pic_of_builtin(curFace)); pic_make_builtin(curFace); }
#endif
}

void fig__face_leave(void)
{
    if (!Mp || M.mode == 0) return;
    pal_save();
    M.mode = 0;
    fig_spring_to(&M.zoom, 1); fig_spring_to(&M.editK, 0);
    int off[MAXOFFER], n = offered(off);
    fig_spring_to(&M.pos, offeredIdx(drawn_face() ? shown_entry() : curFace, off, n));
    if (faceLent) {                // put away without a choice: the app is the face again
        faceLent = false;
        if (faceApp) nav_set_root(faceApp->face_screen);
    }
}

/// The picker from anywhere (Settings › Face, the power menu's Change face): home, then the picker. When an app is the
/// face, the face screen stands in as the root while the picker shows; put away without a choice, the app is back.
void fig__face_change(void)
{
    init();
    fig_dialogs_close_now();
    const fig_app_t *fa = fig_face_app();
    if (fa && fig_nav_root() == fa->face_screen) { faceLent = true; nav_set_root(&FIG_SCREEN_FACE); }
    fig_nav_jump(NULL);
    fig__home_reset();             // (calls leave: faceLent stays, mode is 0 already)
    fig__face_picker();
}

/// The face's name as the picker says it (an app's name when it is the face): Settings › Face.
const char *fig__face_name(void)
{
    init();
    const fig_app_t *fa = fig_face_app();
    return fa ? fa->name : FACES[curFace].name;
}

/// A watch face chosen in the picker or its editor: no app is the face any more.
static void face_chosen(void)
{
    faceLent = false;
    if (faceApp) { faceApp = NULL; settings_set("face.app", ""); nav_set_root(&FIG_SCREEN_FACE); }
}

static void set_face(int fi)
{
    if (fi == curFace) return;
    curFace = fi;
    settings_set("face", FACES[fi].code);
    M.roll[0].cur[0] = M.roll[1].cur[0] = 0;          // the new face's time, without a roll
    dirtyAll = true;
}

const char *fig__face_edge(int *icon, bool *tonal)
{
    if (Mp && M.mode == 2) { const int pg = page_now(); *tonal = false; return pg == PG_STYLE || pg == PG_COLOR ? "Done" : NULL; }
    if (!Mp || M.mode != 1) return NULL;
    int off[MAXOFFER], n = offered(off), i = (int)roundf(M.pos.value);
    if (i < 0 || i >= n) return NULL;
    if (off[i] >= NFACES) {                                        // an app's face: when it has slots or palettes
        const fig_app_t *ap = fig_app_at(off[i] - NFACES);
        const pic_t *p = pic_of(ap);
        int r = app_row(ap);
        if (!(p && p->edit) && (r < 0 || (!face_at(r)->n && !pal_at(r)))) return NULL;
    }
    *icon = FIG_ICON_EDIT; *tonal = true;
    return "Edit";
}
void fig__face_edge_tap(void)
{
    if (Mp && M.mode == 2) { fig_sfx(FIG_SFX_CLICK); fig__face_leave(); return; }
    if (!Mp || M.mode != 1) return;
    int off[MAXOFFER], n = offered(off);
    int i = (int)roundf(M.pos.value);
    if (i < 0 || i >= n) return;
    if (off[i] >= NFACES) { const fig_app_t *ap = fig_app_at(off[i] - NFACES); fig_face_app_set(ap, true); if (M.land) { M.land = NULL; fig__wasm_face_load(ap, true); } faceDrew = true; }
    else { set_face(off[i]); face_chosen(); }
    M.mode = 2;
    M.page = -1; page_to(0);
    fig_spring_snap(&M.pagePos, 0); fig_spring_snap(&M.slotK, M.slotK.target);
    fig_spring_to(&M.zoom, 1); fig_spring_to(&M.editK, 1);
    fig_spring_to(&M.pos, offeredIdx(shown_entry(), off, n));
}

// the slot under a point of the face as it shows (slot index, 3: the hero, −1: none)
static int slot_at(int fi, float x, float y, float k, float ty)
{
    if (fi < 0) return -1;
    float X = (x - C) / k + C, Y = (y - C - ty) / k + C;
    const face_t *F = face_at(fi);
    for (int si = 0; si < F->n; si++) {
        const slot_t *s = slot_in(fi, si);
        float hw, hh, sx = slot_x(fi, si);
        if (s->shape == SH_CIRCLE) hw = hh = s->d / 2 + 14;
        else { hw = s->d / 2 + 14; hh = 34; if (s->shape == SH_INLINE) { sx = C; hw = 140; } }
        if (fabsf(X - sx) < hw && fabsf(Y - s->y) < hh) return si;
    }
    if (F->hero && X > HERO_X && X < HERO_X + HERO_W && Y > HERO_Y && Y < HERO_Y + HERO_H + 36) return 3;
    return -1;
}

extern const fig_screen_t FIG_SCREEN_COMPLICATIONS;

static void open_slot(int fi, int si, float x, float y)
{
    slotc_t *c = &SC[fi * 3 + si];
    fig_comp_data_t D;
    effective(&c->d, &D);
    if (D.type == FIG_COMP_EMPTY || c->prov < 0) return;
    const reg_t *r = &reg[c->prov];
    fig_sfx(FIG_SFX_CLICK);
    if (D.on_tap) { D.on_tap(D.tap_ctx); return; }
    if (r->p->on_tap) { r->p->on_tap(); return; }
    if (r->app && r->app->on_open) { const slot_t *s = slot_in(fi, si); fig_nav_open_from(s->shape == SH_INLINE ? x : slot_x(fi, si), s->y, s->shape == SH_CIRCLE ? s->d / 2 : 30); r->app->on_open(); }
}

bool fig__face_tap(float x, float y)
{
    init();
    if (M.lpFired) { M.lpFired = false; return true; }          // the long press's own lift
    if (M.mode == 1) {                                          // the picker: the face in the middle is the face
        if (fabsf(x - C) < 170 && y < 360) {
            int off[MAXOFFER], n = offered_add(off), i = (int)roundf(M.pos.value);
            fig_sfx(FIG_SFX_CLICK);
            if (i >= 0 && i < n && off[i] == E_ADD) { fig_nav_push(&FIG_SCREEN_MORE_FACES, FIG_ENTER_PUSH); return true; }
            if (i >= 0 && i < n && off[i] >= NFACES) { fig_face_app_set(fig_app_at(off[i] - NFACES), true); fig__face_leave(); return true; }
            if (i >= 0 && i < n) { set_face(off[i]); face_chosen(); }
            fig__face_leave();
        }
        return true;
    }
    if (M.mode == 2) {                                          // the editor: a slot opens its provider list
        int now;
        const int row = edit_row(), pg = page_now(), nc = choices(pg, &now);
        if (nc > 1 && x > C + 130 && hypotf(x - C, y - C) > 160) choose(pg, (int)roundf(atan2f(y - C, x - C) * (180 / PI_F) / PAL_STEP + (nc - 1) / 2.0f));
        else if (nc > 1) choose(pg, now + 1 < nc ? now + 1 : 0);
        else if (pg == PG_SLOTS) {
            const int si = slot_at(row, x, y, edit_k(), edit_y());
            if (si < 0) return true;
            M.listFace = row; M.listSlot = si == 3 ? -1 : si;
            fig_sfx(FIG_SFX_CLICK);
            fig_nav_push(&FIG_SCREEN_COMPLICATIONS, FIG_ENTER_PUSH);
        }
        return true;
    }
    const int row = shown_row();
    int si = slot_at(row, x, y, 1, 0);
    if (si == 3) {
        const fig_app_t *app = heroId[curFace][0] ? hero_app(heroId[curFace]) : NULL;
        const fig_face_hero_t *H = hero_of(app);
        if (!H) return false;
        fig_sfx(FIG_SFX_CLICK);
        if (H->on_tap) H->on_tap();
        else if (app->on_open) { fig_nav_open_from(HERO_X + HERO_W / 2, HERO_Y + HERO_H / 2, 70); app->on_open(); }
        return true;
    }
    if (si >= 0) {
        const slot_t *s = slot_in(row, si);
        // circles: only on the disc (the slot's box corners are the face's)
        if (s->shape == SH_CIRCLE && hypotf(x - slot_x(row, si), y - s->y) > s->d / 2 + 8) return false;
        fig_comp_data_t D;
        effective(&SC[row * 3 + si].d, &D);
        if (D.type == FIG_COMP_EMPTY) return false;
        open_slot(row, si, x, y);
        return true;
    }
    int oi = ongoing_for(shown_row());
    if (oi >= 0 && hypotf(x - C, y - 428) < 40) {
        fig_sfx(FIG_SFX_CLICK);
        if (og[oi].o.on_tap) og[oi].o.on_tap();
        else if (og[oi].app->on_open) { fig_nav_open_from(C, 428, 18); og[oi].app->on_open(); }
        return true;
    }
    if (!fig__clock_known() && (!fig_face_app() || drawn_face())) {            // no time: the face says so, and a tap sets it
        extern const fig_screen_t FIG_SCREEN_DATETIME;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&FIG_SCREEN_DATETIME, FIG_ENTER_PUSH);
        return true;
    }
    return false;
}

void fig__face_press(float x, float y, bool down)
{
    init();
    if (down) {
        M.down = true; M.downT = fig_now(); M.downX = x; M.downY = y; M.lpFired = false;
        const int row = shown_row();
        if (M.mode == 0 && row >= 0) {
            int si = slot_at(row, x, y, 1, 0);
            const slot_t *s = si >= 0 && si < 3 ? slot_in(row, si) : NULL;
            M.pressedSlot = s && s->shape == SH_CIRCLE && hypotf(x - s->x, y - s->y) <= s->d / 2 + 8 ? si : -1;
        }
    } else { M.down = false; M.pressedSlot = -1; }
}

bool fig__face_drag(int phase, int axis, float dx, float dy, float v)
{
    if (!Mp || M.mode == 0) return false;
    M.down = false; M.pressedSlot = -1;
    int off[MAXOFFER], n = offered_add(off);
    if (M.mode == 1) {                                          // the picker pages the faces (the pager's spring)
        float gap = 466 * 0.6f + 22;
        if (phase == FIG_DRAG_BEGIN) M.pulling = axis != 0 && (int)roundf(M.pos.value) < n - 1;
        if (M.pulling) {                                       // up: out it goes, once asked
            M.upY = dy < 0 ? -dy * 0.8f : 0;
            if (phase == FIG_DRAG_END) { M.pulling = false; if (dy < -90 || (dy < -30 && v < -600)) remove_ask(); }
            return true;
        }
        if (phase == FIG_DRAG_BEGIN) { if (axis != 0) return true; M.dragging = true; M.dragP0 = M.pos.value; return true; }
        if (!M.dragging) return true;
        float p = M.dragP0 - dx / gap;
        if (p < -0.3f) p = -0.3f;
        if (p > n - 0.7f) p = n - 0.7f;
        if (phase == FIG_DRAG_MOVE) { fig_spring_snap(&M.pos, p); return true; }
        M.dragging = false;
        int i = (int)roundf(p);
        if (fabsf(v) > 500) i = v < 0 ? (int)ceilf(p) : (int)floorf(p);
        if (i < 0) i = 0;
        if (i > n - 1) i = n - 1;
        M.pos.velocity = -v / gap;
        fig_spring_to(&M.pos, (float)i);
        M.pos.resting = false;
        return true;
    }
    // the editor: sideways the next page (right from the first puts it away), up and down the next choice
    if (phase != FIG_DRAG_END) return true;
    if (axis != 0) {
        int now;
        const int pg = page_now(), nc = choices(pg, &now);
        if (nc > 1 && fabsf(dy) > 40) choose(pg, now + (dy < 0 ? 1 : -1));
    } else if (dx < -50) page_to(M.page + 1);
    else if (dx > 50) { if (M.page > 0) page_to(M.page - 1); else { fig_sfx(FIG_SFX_CLICK); fig__face_leave(); } }
    return true;
}

/// The slots' choices read from the settings again (after a provider list, or a console "set fc.…").
void fig__face_reload(void)
{
    pal_save();
    pic_forget(drawn_face());                          // (the face edited: what is kept of it has another look now)
    for (int i = 0; PC && i < MAXOFFER; i++) {
        if (M.mode != 2 || (PC[i].app && PC[i].app == drawn_face()) || (!PC[i].app && PC[i].fi == curFace + 1)) pic_drop(&PC[i]);
    }
    for (int i = 0; AF && i < NAPPF; i++) AF[i].p.pal = -1;
    for (int i = 0; OP && i < NFACES; i++) { OP->p[i].pal = -1; OP->sty[i] = OP->look[i] = -1; }
    asgVer = (uint32_t)-1; dirtyAll = true; heroVer++;
}

// ===== the provider list (a list screen pushed from the editor; the current one checked; Nothing last) =====

typedef struct { fig_list_t *L; const void *prov[FIG_LIST_MAX]; char head[32]; const void *cur; } plist_t;   // providers (or apps, for the hero): pointers, not indices
static plist_t *PL;                // PSRAM

static const char *slot_label(void) { return M.listSlot < 0 ? "Hero" : face_at(M.listFace)->s[M.listSlot].label; }

static const fig_app_t *owner_of(const fig_comp_provider_t *p)
{
    reg_build();
    for (int i = 0; i < nreg; i++) if (reg[i].p == p) return reg[i].app;
    return NULL;
}

static void pl_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    if (i == 0) { fig_list_header(f, a, PL->head, w / 2, 32); return; }
    const void *p = PL->prov[i];
    const char *name = "Nothing", *by = NULL;
    if (M.listSlot < 0) { if (p) name = ((const fig_app_t *)p)->name; }
    else if (p) {
        const fig_comp_provider_t *pr = p;
        const fig_app_t *ap = owner_of(pr);
        name = pr->name; by = ap ? ap->name : "System";
        if (!strcmp(by, name)) by = NULL;                       // (Timer by Timer: once)
    }
    bool cur = PL->cur == p;
    fig_button_t b = { .icon = -1, .label = name, .sub = by, .kind = cur ? FIG_BTN_TONAL : FIG_BTN_CONTAINER, .trailing = cur ? FIG_TRAIL_CHECK : FIG_TRAIL_NONE };
    fig_button_draw(f, a, &b, 0, 0, w, h, r, 1, pressed);
}

static void pl_enter(void)
{
    if (!PL) PL = heap_caps_calloc(1, sizeof(plist_t), MALLOC_CAP_SPIRAM);
    if (!PL) return;
    if (!PL->L) PL->L = fig_list_alloc();
    if (!PL->L) return;
    resolve();                                                  // (the registry as it is now)
    fig_list_t *L = PL->L;
    snprintf(PL->head, sizeof PL->head, "%s slot", slot_label());
    L->n = 1; L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    fig_button_t b = { .icon = -1, .label = "Battery", .sub = "System" };
    int16_t rowH = (int16_t)fig_button_height(&b, FIG_ROW_W);
    if (M.listSlot < 0) {
        PL->cur = heroId[M.listFace][0] ? hero_app(heroId[M.listFace]) : NULL;
        for (int i = 0; i < fig_app_count() && L->n < FIG_LIST_MAX - 1; i++) {
            const fig_app_t *ap = fig_app_at(i);
            if (!hero_of(ap)) continue;
            PL->prov[L->n] = ap; L->h[L->n] = rowH; L->w[L->n] = FIG_ROW_W; L->r0[L->n] = FIG_RADIUS_L; L->n++;
        }
    } else {
        const slot_t *s = &face_at(M.listFace)->s[M.listSlot];
        int cp = SC[M.listFace * 3 + M.listSlot].prov;
        PL->cur = cp >= 0 ? reg[cp].p : NULL;
        for (int i = 0; i < nreg && L->n < FIG_LIST_MAX - 1; i++) {
            bool ok = false;
            for (int j = 0; j < 3 && s->order[j]; j++) ok |= provides(reg[i].p, s->order[j]);
            if (!ok) continue;
            PL->prov[L->n] = reg[i].p; L->h[L->n] = rowH; L->w[L->n] = FIG_ROW_W; L->r0[L->n] = FIG_RADIUS_L; L->n++;
        }
    }
    b.sub = NULL;
    PL->prov[L->n] = NULL; L->h[L->n] = (int16_t)fig_button_height(&b, FIG_ROW_W); L->w[L->n] = FIG_ROW_W; L->r0[L->n] = FIG_RADIUS_L; L->n++;   // Nothing
    L->draw = pl_item;
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void pl_step(float dt) { if (PL && PL->L) fig_list_step(PL->L, dt); }
static void pl_draw(const fig_xf_t *f, float a) { if (PL && PL->L) fig_list_draw(PL->L, f, a); }
static void pl_press(float x, float y, bool down) { if (PL && PL->L) { fig_list_press(PL->L, x, y, down); if (PL->L->pressed == 0) PL->L->pressed = -1; } }
static void pl_tap(float x, float y)
{
    if (!PL || !PL->L) return;
    int i = fig_list_hit(PL->L, x, y);
    if (i < 1 || i >= PL->L->n) return;
    const void *p = PL->prov[i];
    char k[16];
    fig_sfx(FIG_SFX_CLICK);
    if (M.listSlot < 0) {
        slot_key(k, sizeof k, M.listFace, "hero");
        settings_set(k, p ? ((const fig_app_t *)p)->id : "none");
    } else {
        slot_key(k, sizeof k, M.listFace, face_at(M.listFace)->s[M.listSlot].id);
        settings_set(k, p ? ((const fig_comp_provider_t *)p)->id : "none");
    }
    fig__face_reload();
    fig_nav_back();
}
static bool pl_drag(int phase, int axis, float dx, float dy, float v) { return PL && PL->L ? fig_list_drag(PL->L, phase, axis, dy) : false; }

const fig_screen_t FIG_SCREEN_COMPLICATIONS = { .name = "complications", .time = true, .enter = pl_enter, .step = pl_step,
    .draw = pl_draw, .press = pl_press, .tap = pl_tap, .drag = pl_drag };

// ===== the console: face md|bd|co|cd, the picker, the editor (the developer kit's words; scenarios use them too) =====
// (face.c's state for tests: fig__face_set)
void fig__face_set(const char *code)
{
    init();
    for (int i = 0; i < NFACES; i++) if (!strcmp(code, FACES[i].code)) { fig_face_app_set(NULL, false); set_face(i); fig__face_leave(); fig_spring_snap(&M.zoom, 1); fig_spring_snap(&M.editK, 0); }
}

/// The console's `faces` (FMC Companion's list): what the picker offers, each by the words `face` takes: "@FACE md
/// \"Modular\"", "@FACE app dial \"Dial\", on" (the one shown), then "@FACE N faces".
void fig__face_list(void)
{
    init();
    int o[MAXOFFER], n = offered(o);
    const fig_app_t *fa = fig_face_app();
    for (int i = 0; i < n; i++) {
        const fig_app_t *a = o[i] < NFACES ? NULL : fig_app_at(o[i] - NFACES);
        if (!a && o[i] >= NFACES) continue;
        bool on = a ? a == fa : !fa && o[i] == curFace;
        printf("@FACE %s%s \"%s\"%s\n", a ? "app " : "", a ? a->id : FACES[o[i]].code, entry_name(o[i]), on ? ", on" : "");
    }
    printf("@FACE %d faces\n", n);
    fflush(stdout);
}

// ===== the faces from the phone (IDK Companion, R1B: docs/r1-extensions.md): the list with each one's style, colours and
// slots; one worn, changed, taken out of the picker or put back =====

static struct { int at; double again; } rb = { -1, 0 };    // the next message of the list; when it goes again (a face's palettes are known once it was drawn)

static int entry_of(const char *code, int n)
{
    char c[24];
    for (int i = 0; i < NFACES; i++) if ((int)strlen(FACES[i].code) == n && !memcmp(FACES[i].code, code, (size_t)n)) return i;
    for (int i = 0; i < fig_app_count(); i++)
        if (can_be_face(fig_app_at(i))) { entry_code(NFACES + i, c, sizeof c); if ((int)strlen(c) == n && !memcmp(c, code, (size_t)n)) return NFACES + i; }
    return -1;
}
static int entry_row(int e) { return e < NFACES ? e : app_row(fig_app_at(e - NFACES)); }
/// Message k of the list. false: past its end. *none: nothing to say there.
static bool rb_make(int k, uint8_t *b, int *len)
{
    int off[2 * MAXOFFER], n = faces_in(off, false);
    n += faces_in(off + n, true);
    char code[24], v[40] = "";
    b[0] = 'R'; b[1] = '1'; b[2] = 'B';
    if (k < n) {                         // a face: which, how many, flags, its style of how many, its colour of how many, the colours, "code|name|style,style"
        const int e = off[k], row = entry_row(e);
        pal_t *p = row >= 0 ? pal_at(row) : NULL;
        const int ns = styles_in(row), np = p ? p->np : 0;
        entry_code(e, code, sizeof code);
        const uint8_t h[9] = { 0x10, (uint8_t)k, (uint8_t)n, (uint8_t)((e == shown_entry()) | (e >= NFACES) << 1 | entry_off(e) << 2), (uint8_t)(row >= 0 ? style_of(row) : 0), (uint8_t)ns,
                               (uint8_t)(p ? pal_now(p) : 0), (uint8_t)np, (uint8_t)(row >= 0 ? face_at(row)->n : 0) };
        memcpy(b + 3, h, 9);
        int at = 12;
        for (int i = 0; i < np; i++) { b[at++] = (uint8_t)lroundf(p->sw[i].r * 255); b[at++] = (uint8_t)lroundf(p->sw[i].g * 255); b[at++] = (uint8_t)lroundf(p->sw[i].b * 255); }
        int w = snprintf((char *)b + at, (size_t)(128 - at), "%s|%s|", code, entry_name(e));
        at = at + w > 127 ? 127 : at + w;
        for (int i = 0; i < ns && at < 127; i++) { w = snprintf((char *)b + at, (size_t)(128 - at), "%s%s", i ? "," : "", STYLES[row][i]); at = at + w > 127 ? 127 : at + w; }
        *len = at;
        return true;
    }
    k -= n;
    if (k < 3 * n) {                     // a slot of a face: which face, which slot, the types it takes, "label|provider"
        const int e = off[k / 3], si = k % 3, row = entry_row(e);
        *len = 0;
        if (row < 0 || si >= face_at(row)->n) return true;
        const slot_t *s = slot_in(row, si);
        uint8_t types = 0;
        for (int i = 0; i < 3 && s->order[i]; i++) types |= (uint8_t)FIG_COMP_T(s->order[i]);
        const slotc_t *c = &SC[row * 3 + si];
        b[3] = 0x11; b[4] = (uint8_t)(k / 3); b[5] = (uint8_t)si; b[6] = types;
        const int w = snprintf((char *)b + 7, 121, "%s|%s", s->label, c->prov >= 0 ? reg[c->prov].p->id : "");
        *len = 7 + (w > 120 ? 120 : w);
        return true;
    }
    k -= 3 * n;
    if (k < n) {                         // how a face writes the time: which face, which now, "Classic,Dots,…"
        const int row = entry_row(off[k]), nl = looks_in(row);
        *len = 0;
        if (!nl) return true;
        b[3] = 0x13; b[4] = (uint8_t)k; b[5] = (uint8_t)look_of(row); b[6] = (uint8_t)nl;
        int at = 7;
        for (int i = 0; i < nl; i++) at += snprintf((char *)b + at, (size_t)(128 - at), "%s%s", i ? "," : "", LOOKS[i]);
        *len = at;
        return true;
    }
    k -= n;
    if (k >= nreg) return false;         // something a slot can show: which, how many, the types it gives, "id|name"
    b[3] = 0x12; b[4] = (uint8_t)k; b[5] = (uint8_t)nreg; b[6] = (uint8_t)reg[k].p->types;
    if (reg[k].app && strcmp(reg[k].app->name, reg[k].p->name)) snprintf(v, sizeof v, "%s: ", reg[k].app->name);
    const int w = snprintf((char *)b + 7, 121, "%s|%s%s", reg[k].p->id, v, reg[k].p->name);
    *len = 7 + (w > 120 ? 120 : w);
    return true;
}
void fig__face_msg(const uint8_t *m, int n)              // m: after "R1B": 1 the list; 2 wear, 3 style i, 4 colour i, 5 hidden i, 6 slot i, 7 look i: "code" ("code|provider")
{
    init();
    if (!SC || n < 1) return;
    if (m[0] == 1) { reg_build(); rb.at = 0; return; }
    if (n < 3 || m[0] > 7) return;
    const int i = m[1];
    const char *code = (const char *)m + 2, *bar = memchr(code, '|', (size_t)(n - 2));
    const int e = entry_of(code, bar ? (int)(bar - code) : n - 2);
    if (e < 0) { rb.at = 0; return; }                    // (the app went: the phone hears what is there now)
    const int row = entry_row(e);
    if (Mp && M.mode) fig__face_leave();
    if (m[0] == 2) {
        entry_hide(e, false);
        if (e >= NFACES) fig_face_app_set(fig_app_at(e - NFACES), true);
        else { fig_face_app_set(NULL, false); set_face(e); }
    } else if (m[0] == 3 && row >= 0 && i < styles_in(row)) { OP->sty[row] = (int8_t)i; OP->stySave[row] = true; pal_save(); }
    else if (m[0] == 7 && i < looks_in(row)) { OP->look[row] = (int8_t)i; OP->lookSave[row] = true; pal_save(); }
    else if (m[0] == 4 && row >= 0 && pal_at(row) && i < pal_at(row)->np) { pal_at(row)->pal = i; pal_at(row)->save = true; pal_save(); }
    else if (m[0] == 5 && e != shown_entry()) entry_hide(e, i != 0);
    else if (m[0] == 6 && row >= 0 && i < face_at(row)->n && bar) {
        char k[16], v[32];
        const int l = n - 2 - (int)(bar + 1 - code);
        snprintf(v, sizeof v, "%.*s", l, bar + 1);
        slot_key(k, sizeof k, row, slot_in(row, i)->id);
        settings_set(k, v[0] ? v : "none");
        fig__face_reload();
    }
    dirtyAll = true;
    rb.again = fig_now() + 0.8;
}
void fig__face_pump(int (*send)(const void *, int))      // each pass: the list, as fast as the link takes it
{
    if (rb.again > 0 && fig_now() > rb.again) { rb.again = 0; rb.at = 0; }
    for (int k = 0; rb.at >= 0 && k < 4; k++) {
        uint8_t b[128];
        int len = 0;
        if (!rb_make(rb.at, b, &len)) { rb.at = -1; return; }
        if (len && send(b, len) != FIG_OK) return;       // (full: from here again)
        rb.at++;
    }
}

// ===== an app as the watch face (fig_app_t.face_screen; setting "face.app"): the root of the stack becomes its screen,
// so home, the top button from an app and the launcher's back go there =====


const fig_app_t *fig_face_app(void)
{
    if (!faceAppRead) {
        faceAppRead = true;
        char b[24] = "";
        if (settings_get("face.app", b, sizeof b) && b[0])
            for (int i = 0; i < fig_app_count(); i++) { const fig_app_t *a = fig_app_at(i); if (can_be_face(a) && !strcmp(a->id, b)) faceApp = a; }
    }
    return faceApp;
}
uint32_t fig__face_seed(void)
{
    if (!OP || !faceAppRead) return PALS[0].seed;                  // (not before the first face: the apps may not be there yet)
    const fig_app_t *ap = drawn_face();
    if (!ap) return PALS[colour_of(curFace)].seed;
    const pal_t *p = pal_at(app_row(ap));
    if (!p) return fig_app_seed(ap);
    fig_color_t c = p->sw[pal_now(p)];
    return (uint32_t)lroundf(c.r * 255) << 16 | (uint32_t)lroundf(c.g * 255) << 8 | (uint32_t)lroundf(c.b * 255);
}

/// The root of the stack while a is the face: its screen, or the home (none is, or it only draws the face).
static const fig_screen_t *root_for(const fig_app_t *a) { return a && !a->face_draw ? a->face_screen : &FIG_SCREEN_FACE; }

void fig_face_app_set(const fig_app_t *app, bool on)
{
    fig_face_app();
    if (on && !can_be_face(app)) return;
    if (!on && app && faceApp != app) return;                    // it wasn't the face
    faceApp = on ? app : NULL;
    const pic_t *p = on ? pic_of(app) : NULL;
    M.land = Mp && M.mode == 1 && p && p->px && app->face_draw && fig__wasm_is(app) ? app : NULL;      // (once its picture has grown to the glass: fig__face_step)
    if (on && app->face_draw && !M.land) fig__wasm_face_load(app, true);    // now, outside a draw: the picker's others make room for it
    faceLent = false;
    settings_set("face.app", on ? app->id : "");
    nav_set_root(root_for(faceApp));
    if (!on) fig__face_leave();
}

static struct { const fig_app_t *app; void (*cb)(bool); } ask;
static void ask_key(char *k, size_t n, const fig_app_t *a) { snprintf(k, n, "fa.%.12s", a->id); }
static void ask_answer(bool yes)
{
    char k[16];
    ask_key(k, sizeof k, ask.app);
    settings_set(k, yes ? "y" : "n");
    if (yes) fig_face_app_set(ask.app, true);
    if (ask.cb) ask.cb(yes);
}
static void ask_yes(void *c) { (void)c; ask_answer(true); }
static void ask_no(void *c) { (void)c; ask_answer(false); }

void fig_face_app_request(const fig_app_t *app, void (*on_answer)(bool yes))
{
    if (!can_be_face(app)) { if (on_answer) on_answer(false); return; }
    char k[16], v[4] = "";
    ask_key(k, sizeof k, app);
    if (settings_get(k, v, sizeof v) && v[0]) {                  // asked before: the answer stands
        bool yes = v[0] == 'y';
        if (yes && fig_face_app() != app) fig_face_app_set(app, true);
        if (on_answer) on_answer(yes);
        return;
    }
    ask.app = app; ask.cb = on_answer;
    char title[64], text[160];
    snprintf(title, sizeof title, "Use %s as the face?", app->name);
    if (app->face_draw) snprintf(text, sizeof text, "Change it in Settings, Face.");
    else snprintf(text, sizeof text, "Home and the top button open %s. Change it in Settings, Apps.", app->name);
    fig_alert_open(&(fig_alert_t){ .app = NULL, .icon = FIG_ICON_APPS, .title = title, .text = text, .on_confirm = ask_yes, .on_dismiss = ask_no });
}

/// At boot, after the apps started: the app the user made the face, if it's still there.
void fig__face_boot(void)
{
    const fig_app_t *a = fig_face_app();
    if (a) nav_set_root(root_for(a));
}
