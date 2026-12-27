// Quick settings (the prototype's SCREENS.qs, sheet 24): a sheet pulled down from the face (or from the top edge of any
// screen), its own TimeText, the battery, tiles (toggles fill in primary and round to CornerMedium; pressed, CornerSmall),
// the phone's Bluetooth link under them. Pull it up (or the bottom button) to put it away.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "fig_os.h"
#include "fig_hw.h"
#include "curved_text.h"
#include "figos.h"
#include "fig_device.h"
#include "widgets.h"

#define C 233.0f

typedef struct { int icon, iconOff; const char *name; } tile_t;
static const tile_t TILES[] = {
    { FIG_ICON_SMARTPHONE, FIG_ICON_SMARTPHONE, "Find phone" },   // rings the phone (board_find_phone)
    { FIG_ICON_VOLUME, FIG_ICON_VOLUME, "Volume" },
    { FIG_ICON_LIGHT_MODE, FIG_ICON_LIGHT_MODE, "Brightness" },
    { FIG_ICON_LIGHTBULB, FIG_ICON_LIGHTBULB, "Flashlight" },   // opens the Flashlight app (apps/flashlight)
    { FIG_ICON_SETTINGS, FIG_ICON_SETTINGS, "Settings" },
    { FIG_ICON_DO_NOT_DISTURB, FIG_ICON_DO_NOT_DISTURB, "Do not disturb" },   // (About: Settings › About)
};
#define NTILES (int)(sizeof TILES / sizeof TILES[0])
static fig_spring_t tileR[NTILES];
static int tilePressed = -1;
static bool batPressed;

static void tile_box(int i, float *x, float *y) { *x = 47 + (i % 3) * 128; *y = 128 + (i / 3) * 100; }

// A board with no speaker (the CrowPanel): the Volume tile is Lights (its LEDs' strength, a tap steps it round) and
// Flashlight is Lock (the screen off now: it has no bottom button's double press); no battery pill.
static bool quiet(void) { return !fig_has(FIG_HW_SPEAKER); }
extern int fig__leds_strength(void);
extern void fig__leds_strength_set(int s);
extern void fig__lock_now(void);
// the phone connected over Bluetooth (the Watch Pro 2's boards/wp2 board.c); a board without one has no phone
__attribute__((weak)) bool board_phone_link(void) { return false; }
// ring the phone (1), stop (0), read (-1): ringing now; -1 on a board that can't (the Watch Pro 2's boards/wp2/findphone.c)
__attribute__((weak)) int board_find_phone(int set) { (void)set; return -1; }
__attribute__((weak)) int board_phone_assistant(void) { return FIG_ERR_OFFLINE; }

static bool tile_on(int i)
{
    switch (i) {
    case 0: return board_find_phone(-1) > 0;
    case 1: return false;                               // (Lights, as Volume: its level behind the icon)
    case 5: return fig_dnd();
    default: return false;
    }
}

static void qs_enter(void)
{
    for (int i = 0; i < NTILES; i++) fig_spring_init(&tileR[i], tile_on(i) ? 36 : 44, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.05f);
    tilePressed = -1; batPressed = false;
}

static void qs_step(float dt)
{
    for (int i = 0; i < NTILES; i++) {
        fig_spring_to(&tileR[i], tilePressed == i ? FIG_RADIUS_S : tile_on(i) ? 36 : 44);
        fig_spring_step(&tileR[i], dt);
    }
}

static void qs_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_time_text(f, a, NULL);                               // its own, moving with the sheet
    bool usb = false, charging = false;
    int bat = board_battery(&usb, &charging);
    char b[16];
    if (fig_has(FIG_HW_BATTERY)) {
    snprintf(b, sizeof b, "%d%%", bat < 0 ? 0 : bat);
    fig_rrect(f, 163, 58, 140, 48, FIG_RADIUS_FULL(48), th->surfaceContainerLow, a);
    if (batPressed) fig_rrect(f, 163, 58, 140, 48, FIG_RADIUS_FULL(48), th->onSurface, a * FIG_STATE_PRESSED);
    const fig_text_layer_t *bl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, b, 0, 1, FIG_TEXT_LEFT);
    float bw = 36 + 8 + (bl ? bl->box_w : 60), bx = C - bw / 2;
    fig_icon(f, FIG_ICON_BATTERY, bx + 18, 82, 36, th->onSurface, a);
    bl = fig_text_layer(&FIG_TYPE_TITLE_SMALL, b, 0, 1, FIG_TEXT_LEFT);
    if (bl) fig_layer(bl, f, bx + 44, 82 - bl->box_h / 2, th->onSurface, a);
    }
    for (int i = 0; i < NTILES; i++) {
        float x, y;
        tile_box(i, &x, &y);
        bool on = tile_on(i);
        fig_rrect(f, x, y, 116, 88, tileR[i].value, on ? th->primary : th->surfaceContainer, a);
        if (i == 1 && quiet()) fig_pill_level(f, a, x, y, 116, 88, tileR[i].value, fig__leds_strength() / 3.0f, th->surfaceContainerHigh);
        else if (i == 1) fig_pill_level(f, a, x, y, 116, 88, tileR[i].value, fig_volume() / 10.0f, th->surfaceContainerHigh);       // the level behind its icon
        if (i == 2) fig_pill_level(f, a, x, y, 116, 88, tileR[i].value, fig_brightness() / 8.0f, th->surfaceContainerHigh);
        if (tilePressed == i) fig_rrect(f, x, y, 116, 88, tileR[i].value, on ? th->onPrimary : th->onSurface, a * FIG_STATE_PRESSED);
        int ic = TILES[i].icon;
        float ka = i == 0 && !board_phone_link() ? FIG_STATE_DISABLED : 1;   // no phone to ring
        if (quiet() && i == 1) ic = FIG_ICON_LIGHTBULB;
        if (quiet() && i == 3) ic = FIG_ICON_LOCK;
        fig_icon(f, ic, x + 58, y + 44, 44, on ? th->onPrimary : th->onSurface, a * ka);
    }
    const char *line = board_phone_link() ? "Phone connected" : "Phone not connected";
    fig_text_style_t lst = fig_text_scaled(&FIG_TYPE_BODY_SMALL, 0.8f);
    fig_layer(fig_text_layer(&lst, line, 300, 1, FIG_TEXT_CENTER), f, 83, 322, th->onSurfaceVariant, a);
}

static int tile_at(float x, float y)
{
    for (int i = 0; i < NTILES; i++) {
        float tx, ty;
        tile_box(i, &tx, &ty);
        if (x >= tx && x < tx + 116 && y >= ty && y < ty + 88) return i;
    }
    return -1;
}

static void qs_press(float x, float y, bool down)
{
    tilePressed = down ? tile_at(x, y) : -1;
    batPressed = down && fig_has(FIG_HW_BATTERY) && x >= 163 && x < 303 && y >= 58 && y < 106;
}

extern const fig_screen_t FIG_SCREEN_BATTERY, FIG_SCREEN_VOLUME, FIG_SCREEN_BRIGHTNESS;

static void qs_tap(float x, float y)
{
    if (fig_has(FIG_HW_BATTERY) && x >= 163 && x < 303 && y >= 58 && y < 106) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_BATTERY, FIG_ENTER_PUSH); return; }
    int i = tile_at(x, y);
    if (i < 0) return;
    if (quiet() && i == 1) { fig__leds_strength_set((fig__leds_strength() + 1) % 4); fig_leds_flash(NULL, 0); return; }
    if (quiet() && i == 3) { fig__lock_now(); return; }
    if (i == 0) {                                        // stop, or ring; no phone to ring: the failure sound, nothing sent
        bool ok = board_find_phone(-1) > 0 ? board_find_phone(0) >= 0 : board_phone_link() && board_find_phone(1) > 0;
        fig_sfx(ok ? FIG_SFX_CLICK : FIG_SFX_FAILURE);
        return;
    }
    fig_sfx(FIG_SFX_CLICK);
    switch (i) {
    case 1: case 2: {                                    // the page grows out of its tile and folds back into it
        float tx, ty;
        tile_box(i, &tx, &ty);
        fig_nav_open_from(tx + 58, ty + 44, 44);
        fig_nav_push(i == 1 ? &FIG_SCREEN_VOLUME : &FIG_SCREEN_BRIGHTNESS, FIG_ENTER_PUSH);
        break;
    }
    case 3:                                              // ponytail: one app by id; an API for apps' tiles when a second wants one
        for (int k = 0; k < fig_app_count(); k++) {
            const fig_app_t *ap = fig_app_at(k);
            if (strcmp(ap->id, "flashlight") || !ap->on_open) continue;
            float tx, ty;
            tile_box(i, &tx, &ty);
            fig_nav_open_from(tx + 58, ty + 44, 44);
            ap->on_open();
            fig_nav_open_from(0, 0, 0);
        }
        break;
    case 4: fig_nav_push(&FIG_SCREEN_SETTINGS, FIG_ENTER_PUSH); break;
    case 5: fig_dnd_set(!fig_dnd()); break;
    }
}

static bool qs_drag(int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN && axis == 1 && dy < 0) fig_nav_grab(FIG_GRAB_SHEET, &FIG_SCREEN_QS, C, 0);
    return false;
}

// the knob over quick settings: the screen's brightness, one step a detent (the gauge on the lights shows it)
static bool qs_rotary(int d)
{
    int b = fig_brightness() + fig_rotary_for(d, 8);
    b = b < 1 ? 1 : b > 8 ? 8 : b;                       // (a fast turn's steps stop at the end)
    if (b == fig_brightness()) return false;
    fig_brightness_set(b);
    fig_rotary_level((b - 1) / 7.0f);
    { extern void fig__leds_tint(uint32_t rgb); fig__leds_tint(0xFFFFFF); }   // brightness: white
    return true;
}
static const char *qs_edge(int *icon, bool *tonal) { *icon = FIG_ICON_MIC; *tonal = true; return "Assistant"; }

// ----- Real-time Gemini Assistant Visualizer (PSRAM allocated on enter, freed on exit) -----
extern float audio_level(void);
typedef struct {
    float phase;
    float bars[7];
    bool online;
    bool close_down;
} asst_ui_t;
static asst_ui_t *AS;

static void asst_enter(void)
{
    if (!AS) AS = heap_caps_calloc(1, sizeof *AS, MALLOC_CAP_SPIRAM);
    if (!AS) return;
    AS->phase = 0;
    AS->close_down = false;
    for (int i = 0; i < 7; i++) AS->bars[i] = 16.0f;
    int rc = board_phone_assistant();
    AS->online = (rc == FIG_OK);
    fig_sfx(AS->online ? FIG_SFX_START : FIG_SFX_FAILURE);
}

static void asst_step(float dt)
{
    if (!AS) return;
    AS->phase += dt * 4.8f;
    float mic = audio_level();
    float amp = (mic >= 0.0f) ? fmaxf(mic, 0.25f) : (AS->online ? 0.55f : 0.08f);
    for (int i = 0; i < 7; i++) {
        float env = 1.0f - fabsf((float)i - 3.0f) * 0.19f;
        float wave = 0.5f + 0.5f * sinf(AS->phase + (float)i * 0.85f);
        float target = 14.0f + 98.0f * env * (0.25f + 0.75f * wave) * amp;
        AS->bars[i] += (target - AS->bars[i]) * fminf(1.0f, dt * 12.0f);
    }
}

static void asst_draw(const fig_xf_t *f, float a)
{
    if (!AS) return;
    const fig_theme_t *th = fig_theme();
    static const uint32_t GEM_COL[7] = {
        0x4285F4u, 0x669DF6u, 0x9B72CBu, 0xC58AF9u, 0xD96570u, 0x9B72CBu, 0x4285F4u,
    };
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, "Gemini", f, C, 96.0f, th->onSurface, a);

    // 7 animated waveform bars centered around (233, 212)
    const float bw = 18.0f, gap = 12.0f;
    const float x0 = C - (7.0f * bw + 6.0f * gap) * 0.5f;
    for (int i = 0; i < 7; i++) {
        float h = AS->bars[i];
        fig_rrect(f, x0 + i * (bw + gap), 212.0f - h * 0.5f, bw, h, bw * 0.5f, fig_hex(GEM_COL[i]), a);
    }

    fig_text_mid(&FIG_TYPE_BODY_MEDIUM,
                 AS->online ? "Listening on Gemini..." : "Phone offline",
                 f, C, 302.0f, AS->online ? th->onSurfaceVariant : th->error, a);

    fig_color_t cbg = AS->close_down ? th->surfaceContainerHigh : th->surfaceContainer;
    fig_rrect(f, 163.0f, 340.0f, 140.0f, 48.0f, 24.0f, cbg, a);
    fig_text_mid(&FIG_TYPE_BODY_SMALL, "Close", f, C, 364.0f, th->onSurface, a);
}

static void asst_close(void)
{
    if (AS) {
        heap_caps_free(AS);
        AS = NULL;
    }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_back();
}

static void asst_press(float x, float y, bool d)
{
    if (AS) AS->close_down = d && (x >= 163 && x <= 303 && y >= 340 && y <= 388);
}

static void asst_tap(float x, float y)
{
    (void)x; (void)y;
    asst_close();
}

static bool asst_top_press(void) { asst_close(); return true; }
static bool asst_rotary(int d) { (void)d; asst_close(); return true; }

static const fig_screen_t FIG_SCREEN_ASSISTANT = {
    .name = "assistant",
    .time = true,
    .enter = asst_enter,
    .step = asst_step,
    .draw = asst_draw,
    .press = asst_press,
    .tap = asst_tap,
    .top_press = asst_top_press,
    .rotary = asst_rotary,
};

static void qs_edge_tap(void)
{
    fig_nav_push(&FIG_SCREEN_ASSISTANT, FIG_ENTER_PUSH);
}
const fig_screen_t FIG_SCREEN_QS = { .name = "quick settings", .time = false, .enter = qs_enter, .step = qs_step, .draw = qs_draw,
                                   .press = qs_press, .tap = qs_tap, .drag = qs_drag,
                                   .edge_action = qs_edge, .edge_tap = qs_edge_tap,
                                   .swipe = FIG_SWIPE_CONTENT, .rotary = qs_rotary };   // a sideways swipe on it is nothing (back: the left edge)
