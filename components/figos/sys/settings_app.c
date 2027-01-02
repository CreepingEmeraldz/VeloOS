// The system's Settings (the prototype's SCREENS.settings, wifi, volume, brightness, battery, about; sheet 25–30): a
// list of the device's settings, each opening its own screen.
#include "fig_os.h"
#include "fig_hw.h"
#include "board.h"
#include "charge.h"
#include "companion.h"
#include "fig_version.h"
#include "fig_perm_int.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "fig_wasm.h"
#include "fig_list.h"
#include "fig_device.h"
#include "fig_home.h"
#include "figos.h"
#include "widgets.h"

#define C 233.0f
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// ----- the device -----

static int volume = 7, volumeBefore = 7, brightness = 8;
static bool dnd;
// Vibration (Settings › Vibration, a board with a motor): what a notification and an alarm buzz with. Off, Weak (35 %:
// the lightest this ERM still turns), Standard and Strong (the stock's 250/255 for 300 ms and 255/255 for 700 ms)
static const struct { const char *name; float k; int ms; } VIB[] = { { "Off", 0, 0 }, { "Weak", 0.35f, 300 },
                                                                      { "Standard", 0.98f, 300 }, { "Strong", 1, 700 } };
#define NVIB (int)(sizeof VIB / sizeof VIB[0])
static int vib = 2;

void fig_device_apply(void)
{
    char b[8];
    if (settings_get("vol", b, sizeof b)) volume = atoi(b);
    if (settings_get("bright", b, sizeof b)) brightness = atoi(b);
    dnd = settings_get("dnd", b, sizeof b) && b[0] == '1';
    extern int board_dnd(int set);
    if (board_dnd(-1) == 1) { board_dnd(0); fig_dnd_set(true); }     // (left on by an older figOS: it moves here)
    if (settings_get("vib", b, sizeof b) && b[0] >= '0' && b[0] < '0' + NVIB) vib = b[0] - '0';
    if (volume < 0 || volume > 10) volume = 7;
    if (brightness < 1 || brightness > 8) brightness = 8;
    audio_volume(volume * 10);
    board_brightness(brightness * 100 / 8);
}
int fig_volume(void) { return volume; }
void fig_volume_set(int v)
{
    char b[8];
    volume = v < 0 ? 0 : v > 10 ? 10 : v;
    audio_volume(volume * 10);
    snprintf(b, sizeof b, "%d", volume);
    settings_set("vol", b);
}
// Do not disturb is this watch's alone. It was the stock's own flag, which the phone's app reads and passes on, so the
// phone went quiet with the watch (and the watch with the phone)
bool fig_dnd(void) { return dnd; }
bool fig__dnd_now(void) { return dnd; }
void fig_dnd_set(bool on) { dnd = on; settings_set("dnd", on ? "1" : "0"); }
int fig__vib(void) { return vib; }
void fig__vib_set(int v) { char b[2] = { (char)('0' + v), 0 }; vib = v; settings_set("vib", b); }
void fig__vib_buzz(int times) { fig__vibrate(VIB[vib].ms * times, VIB[vib].k); }
void fig_mute_toggle(void)
{
    if (volume) { volumeBefore = volume; fig_volume_set(0); }
    else fig_volume_set(volumeBefore ? volumeBefore : 7);
}
void fig_volume_preview(int v) { volume = v < 0 ? 0 : v > 10 ? 10 : v; audio_volume(volume * 10); }
int fig_brightness(void) { return brightness; }
extern int board_autobright_get(void);
extern int board_autobright_set(bool on);
__attribute__((weak)) void board_brightness_save(int pct) { board_brightness(pct); }     // (a board that keeps one of its own)
void fig_brightness_preview(int v)                      // a finger on the slider: the screen is the user's, not the sensor's
{
    brightness = v < 1 ? 1 : v > 8 ? 8 : v;
    if (board_autobright_get() == 1) board_autobright_set(false);
    board_brightness(brightness * 100 / 8);
}
void fig_brightness_set(int v)
{
    char b[8];
    brightness = v < 1 ? 1 : v > 8 ? 8 : v;
    if (board_autobright_get() == 1) board_autobright_set(false);
    board_brightness_save(brightness * 100 / 8);
    snprintf(b, sizeof b, "%d", brightness);
    settings_set("bright", b);
}
// The brightness as its sliders and the crown step it: 1…8 and, on a board with a light sensor, 0 under them: Auto.
int fig__bright_least(void) { return board_autobright_get() >= 0 ? 0 : 1; }
int fig__bright_step(void) { return board_autobright_get() == 1 ? 0 : brightness; }
void fig__bright_step_set(int b, bool done)
{
    if (b > 0 || fig__bright_least() > 0) { if (done) fig_brightness_set(b); else fig_brightness_preview(b); return; }
    if (!done) return;                                   // (the finger may still go back up)
    char v[8] = "";
    if (settings_get("bright", v, sizeof v) && atoi(v) >= 1 && atoi(v) <= 8) brightness = atoi(v);   // kept for when Auto goes off, not what the finger passed
    if (board_autobright_get() == 0) board_autobright_set(true);
}

// ----- the sliders (ui/pill.c): each page's pill and the row's, in PSRAM; the values are the device's, in stops -----

#define BRIGHT_STOPS 8
#define VOL_STOPS 11
static const float VOL_AT[VOL_STOPS] = { 0, 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1 };
static const float BRIGHT_AT[BRIGHT_STOPS + 1] = { 0, 0.125f, 0.25f, 0.375f, 0.5f, 0.625f, 0.75f, 0.875f, 1 };
static struct { fig_pill_t vol, bright, row; float volV, brightV, rowV; fig_xf_t rowF; float rowA; bool rowShown; } *Pl;

static void pills_alloc(const fig_screen_t *s) { fig__screen_mem(&Pl, sizeof *Pl, s); }
/// Where the row draws: through its item's transform, shrunk about its middle so its ends stay inside the glass as it
/// scrolls toward the edge (a list re-outlines its buttons' corners; a capsule keeps its shape).
static void pill_row_at(const fig_xf_t *f, float a)
{
    if (!Pl) return;
    const float R = 227, hw = 207, hh = 52;
    float cy = FIG_Y(f, hh), dy = fabsf(cy - C), cr = hh * f->k, q = (R - cr) * (R - cr) - dy * dy;
    float half = q > 0 ? sqrtf(q) + cr : cr, m = half / (hw * f->k);
    if (m > 1) m = 1;
    Pl->rowF = (fig_xf_t){ f->k * m, f->tx + (hw - C) * f->k * (1 - m), f->ty + (hh - C) * f->k * (1 - m) };
    Pl->rowA = a; Pl->rowShown = true;
}

// ----- a list of buttons (Settings) -----

#define MAXROWS 50                       // (Settings › Apps: its header and every app, 48 built-in and installed)
typedef struct { fig_list_t L; fig_button_t b[MAXROWS]; char sub[MAXROWS][48]; const fig_app_t *app[MAXROWS]; const char *head; int kind[MAXROWS]; } rows_t;

static void rows_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    rows_t *R = L->ctx;
    if (i == 0) { fig_list_header(f, a, R->head, w / 2, 32); return; }
    if (R->kind[i] == 1) { fig_list_subheader(f, a, R->b[i].label, 28, 32); return; }
    if (R->kind[i] == 3) { pill_row_at(f, a); return; }      // the slider's own row (draw_moving draws it)
    if (R->kind[i] == 2) {          // a note
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->b[i].label, w - 48, 4, FIG_TEXT_CENTER), f, 24, 10, fig_theme()->onSurfaceVariant, a);
        return;
    }
    fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
}

static void rows_layout(rows_t *R, int n)
{
    R->L.n = n; R->L.draw = rows_item; R->L.ctx = R;
    R->L.h[0] = FIG_LIST_HEADER_H; R->L.w[0] = FIG_LIST_HEADER_W; R->L.r0[0] = 0;
    R->L.live = 0;
    for (int i = 1; i < n; i++) {
        R->L.w[i] = R->kind[i] == 2 ? 340 : FIG_ROW_W;
        R->L.r0[i] = R->kind[i] ? 0 : FIG_RADIUS_L;
        if (R->kind[i] == 3) R->L.live |= 1ull << i;         // (the slider goes where its row is)
        R->L.h[i] = R->kind[i] == 1 ? 80 : R->kind[i] == 2 ? 140 : R->kind[i] == 3 ? 104 : (int16_t)fig_button_height(&R->b[i], FIG_ROW_W);
    }
    fig_list_reset(&R->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

// ----- Settings -----

static rows_t *Sp;                        // PSRAM
#define S (*Sp)
extern const fig_screen_t FIG_SCREEN_VOLUME, FIG_SCREEN_BRIGHTNESS, FIG_SCREEN_BATTERY, FIG_SCREEN_ABOUT, FIG_SCREEN_APPS,
                          FIG_SCREEN_LINK, FIG_SCREEN_DISPLAY;
static void off_after_name(char *out, size_t n, int sec) { if (sec >= 60) snprintf(out, n, "%d min", (sec / 60) % 100); else snprintf(out, n, "%d s", sec % 100); }
extern bool fig_phone_linked(void);
extern int fig__bt(int set);                            // (core/watch.c)
extern bool fig__bt_peer(char *name, int cap);
extern void fig__bt_disconnect(void);

/// The wrist gestures of the watch's own firmware (boards/wp2 board.c: one switch for both systems): on or off, or read
/// (-1). -1: a board without them.
__attribute__((weak)) int board_gestures(int set) { (void)set; return -1; }

// The rows this board shows (fig_hw.h): Volume is Lights on a board with LEDs and no speaker; Battery only with one.
// sRow[k] is the row shown k-th (1…), sN how many with the header.
static int sRow[14], sN;
static bool lightsRow(void) { return !fig_has(FIG_HW_SPEAKER) && fig_has(FIG_HW_LEDS); }
static void settings_rows(void)
{
    sN = 1;
    for (int i = 1; i < 11; i++) {
        if (i == 2) continue;                            // Connected devices: figOS Link, over Wi-Fi, which the watch lacks
        if (i == 3 && !fig_has(FIG_HW_SPEAKER) && !fig_has(FIG_HW_LEDS)) continue;
        if (i == 5 && !fig_has(FIG_HW_BATTERY)) continue;
        sRow[sN++] = i;
        if (i == 3 && fig_has(FIG_HW_VIBRATE)) sRow[sN++] = 12;   // Vibration, beside the sound
        if (i == 6 && board_gestures(-1) >= 0) sRow[sN++] = 13;   // Wrist gestures, beside the finger's
    }
    sRow[sN++] = 11;                                     // Date & time, last (sys/datetime_ui.c)
}
static const char *const LIGHTS_NAME[4] = { "Off", "Low", "Medium", "High" };
extern int fig__leds_strength(void);
extern void fig__leds_strength_set(int s);

static void settings_fill(void)
{
    int bat = board_battery(NULL, NULL);
    memset(S.kind, 0, sizeof S.kind);
    S.head = "Settings";
    snprintf(S.sub[1], sizeof S.sub[1], "%s", fig__bt(-1) == 0 ? "Off until restart" : fig_phone_linked() ? "Phone connected" : "Not connected");
    snprintf(S.sub[3], sizeof S.sub[3], volume ? "%d of 10" : "Muted", volume);
    char off[12], level[12];
    if (fig__bright_step()) snprintf(level, sizeof level, "%d of 8", brightness % 10); else snprintf(level, sizeof level, "Auto");
    off_after_name(off, sizeof off, fig_screen_off_after());
    if (fig_screen_off_after() > 0) snprintf(S.sub[4], sizeof S.sub[4], "%s · off after %s", level, off);
    else snprintf(S.sub[4], sizeof S.sub[4], "%s", level);
    snprintf(S.sub[5], sizeof S.sub[5], "%d%%", bat < 0 ? 0 : bat);
    const struct { int icon; const char *label; } rows[] = { { 0 }, { FIG_ICON_BLUETOOTH, "Bluetooth" }, { FIG_ICON_DEVICES, "Connected devices" },
        { FIG_ICON_VOLUME, "Volume" }, { FIG_ICON_LIGHT_MODE, "Display" }, { FIG_ICON_BATTERY, "Battery" }, { FIG_ICON_PLAY, "Gestures" },
        { FIG_ICON_INFO, "About" }, { FIG_ICON_WATCH, "Face" }, { FIG_ICON_APPS, "Apps" }, { FIG_ICON_SETTINGS, "System" },
        { FIG_ICON_SCHEDULE, "Date & time" }, { FIG_ICON_NOTIFICATIONS, "Vibration" }, { FIG_ICON_WATCH, "Wrist gestures" } };
    snprintf(S.sub[13], sizeof S.sub[13], "%s", board_gestures(-1) == 1 ? "On" : "Off");
    snprintf(S.sub[12], sizeof S.sub[12], "%s", VIB[vib].name);
    { extern void fig__datetime_row_line(char *out, size_t n); fig__datetime_row_line(S.sub[11], sizeof S.sub[11]); }
    snprintf(S.sub[6], sizeof S.sub[6], "Take the tour");
    snprintf(S.sub[8], sizeof S.sub[8], "%s", fig__face_name());            // Face: the current one (an app's name too)
    const fig_app_t *fa = fig_face_app();
    if (fa) snprintf(S.sub[9], sizeof S.sub[9], "%s is the face", fa->name);
    snprintf(S.sub[10], sizeof S.sub[10], "Safe mode, reset");
    if (lightsRow()) snprintf(S.sub[3], sizeof S.sub[3], "%s", LIGHTS_NAME[fig__leds_strength()]);
    settings_rows();
    for (int k = 1; k < sN; k++) {
        int i = sRow[k];
        bool lights = i == 3 && lightsRow();
        S.b[k] = (fig_button_t){ .icon = lights ? FIG_ICON_LIGHTBULB : rows[i].icon, .label = lights ? "Lights" : rows[i].label,
                                 .sub = i < 7 || i == 8 || (i == 9 && fa) || i >= 10 ? S.sub[i] : NULL, .trailing = FIG_TRAIL_NONE };
    }
}
static void settings_enter(void)
{
    if (!fig__screen_mem(&Sp, sizeof(rows_t), &FIG_SCREEN_SETTINGS)) return;
    settings_fill(); rows_layout(&S, sN);
}
static void settings_step(float dt) { if (!Sp) return; settings_fill(); fig_list_step(&S.L, dt); }
static void settings_draw(const fig_xf_t *f, float a) { fig_list_draw(&S.L, f, a); }
static void settings_press(float x, float y, bool d) { fig_list_press(&S.L, x, y, d); }
static void settings_tap(float x, float y)
{
    extern const fig_screen_t FIG_SCREEN_SYSTEM;
    extern const fig_screen_t FIG_SCREEN_LIGHTS;
    extern const fig_screen_t FIG_SCREEN_DATETIME;
    extern const fig_screen_t FIG_SCREEN_VIBRATION, FIG_SCREEN_WRIST, FIG_SCREEN_BLUETOOTH;
    static const fig_screen_t *to[] = { NULL, NULL, &FIG_SCREEN_LINK, &FIG_SCREEN_VOLUME, &FIG_SCREEN_DISPLAY, &FIG_SCREEN_BATTERY, NULL, &FIG_SCREEN_ABOUT, NULL, &FIG_SCREEN_APPS, &FIG_SCREEN_SYSTEM, &FIG_SCREEN_DATETIME, &FIG_SCREEN_VIBRATION, &FIG_SCREEN_WRIST };
    int k = fig_list_hit(&S.L, x, y);
    if (k < 1 || k >= sN) return;
    int i = sRow[k];
    if (i == 1) {                                        // Bluetooth: its page, on a board that can switch it
        if (fig__bt(-1) >= 0) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_BLUETOOTH, FIG_ENTER_PUSH); }
        return;
    }
    if (i == 3 && lightsRow()) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_LIGHTS, FIG_ENTER_PUSH); return; }
    fig_sfx(FIG_SFX_CLICK);
    if (i == 6) { fig_tour_start(); return; }            // Gestures: the tour, from the face
    if (i == 8) { fig__face_change(); return; }          // Face: home and the picker (also when an app is the face)
    fig_nav_push(to[i], FIG_ENTER_PUSH);
}
static bool settings_drag(int p, int axis, float dx, float dy, float v) { return fig_list_drag(&S.L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_SETTINGS = { .name = "settings", .time = true, .enter = settings_enter, .step = settings_step,
                                         .draw = settings_draw, .press = settings_press, .tap = settings_tap, .drag = settings_drag };

// ----- Bluetooth: on or off (off until a restart), and drop the connected device -----

static rows_t *Bp;
static int btRows, btWas = -1;
static void bt_fill(void)
{
    memset(Bp->kind, 0, sizeof Bp->kind);
    Bp->head = "Bluetooth";
    bool on = fig__bt(-1) > 0;
    char name[40] = "";
    bool peer = on && fig__bt_peer(name, sizeof name);
    Bp->b[1] = (fig_button_t){ .icon = FIG_ICON_BLUETOOTH, .label = "Bluetooth", .sub = on ? "On" : "Off",
                               .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    if (peer) {
        snprintf(Bp->sub[2], sizeof Bp->sub[2], "%s", name[0] ? name : "Phone");
        Bp->b[2] = (fig_button_t){ .icon = FIG_ICON_CLOSE, .label = "Disconnect", .sub = Bp->sub[2] };
    } else {
        Bp->kind[2] = 2;
        Bp->b[2].label = on ? "No device connected" : "Turns back on when the watch restarts";
    }
    btRows = 3;
}
static void bt_enter(void)
{
    if (!Bp) Bp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Bp) return;
    bt_fill(); rows_layout(Bp, btRows); btWas = Bp->kind[2];
}
static void bt_step(float dt)
{
    if (!Bp) return;
    if (!Bp->L.sl.dragging && !Bp->L.sl.fling.on) {
        bt_fill();
        if (Bp->kind[2] != btWas) { btWas = Bp->kind[2]; rows_layout(Bp, btRows); }   // the row's kind changed height
    }
    fig_list_step(&Bp->L, dt);
}
static void bt_draw(const fig_xf_t *f, float a) { if (Bp) fig_list_draw(&Bp->L, f, a); }
static void bt_press(float x, float y, bool d) { if (Bp) fig_list_press(&Bp->L, x, y, d); }
static void bt_off_yes(void *ctx) { (void)ctx; fig__bt(0); }
static void bt_tap(float x, float y)
{
    int i = Bp ? fig_list_hit(&Bp->L, x, y) : -1;
    if (i == 1) {
        fig_sfx(FIG_SFX_CLICK);
        if (fig__bt(-1) == 0) fig__bt(1);
        else fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_BLUETOOTH, .title = "Turn off Bluetooth?",
                 .text = "Your phone disconnects. A restart turns it back on.",
                 .on_confirm = bt_off_yes });
    } else if (i == 2 && !Bp->kind[2]) {
        fig_sfx(FIG_SFX_CLICK);
        fig__bt_disconnect();
        fig_confirm_show(true, "Disconnected", NULL);
    }
}
static bool bt_drag(int p, int axis, float dx, float dy, float v) { return Bp && fig_list_drag(&Bp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_BLUETOOTH = { .name = "bluetooth", .time = true, .enter = bt_enter, .step = bt_step,
                                            .draw = bt_draw, .press = bt_press, .tap = bt_tap, .drag = bt_drag };

// ----- Vibration: one radio row a level; a pick buzzes once at it -----

extern const fig_screen_t FIG_SCREEN_VIBRATION;
static rows_t *Vp;
static void vib_fill(void)
{
    memset(Vp->kind, 0, sizeof Vp->kind);
    Vp->head = "Vibration";
    for (int k = 0; k < NVIB; k++)
        Vp->b[1 + k] = (fig_button_t){ .icon = -1, .label = VIB[k].name, .kind = vib == k ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                       .trailing = vib == k ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
}
static void vib_enter(void)
{
    if (!fig__screen_mem(&Vp, sizeof(rows_t), &FIG_SCREEN_VIBRATION)) return;
    vib_fill(); rows_layout(Vp, 1 + NVIB);
}
static void vib_step(float dt) { if (Vp) { vib_fill(); fig_list_step(&Vp->L, dt); } }
static void vib_draw(const fig_xf_t *f, float a) { if (Vp) fig_list_draw(&Vp->L, f, a); }
static void vib_press(float x, float y, bool d) { if (Vp) fig_list_press(&Vp->L, x, y, d); }
static void vib_tap(float x, float y)
{
    int i = Vp ? fig_list_hit(&Vp->L, x, y) : -1;
    if (i < 1 || i > NVIB) return;
    fig_sfx(FIG_SFX_CLICK);
    fig__vib_set(i - 1);
    fig__vib_buzz(1);
}
static bool vib_drag(int p, int axis, float dx, float dy, float v) { return Vp && fig_list_drag(&Vp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_VIBRATION = { .name = "vibration", .time = true, .enter = vib_enter, .step = vib_step,
                                            .draw = vib_draw, .press = vib_press, .tap = vib_tap, .drag = vib_drag };

// ----- Wrist gestures: the watch's own turn and shake of the wrist, and what each does here -----

enum { DO_NOTHING, DO_PLAY, DO_NEXT, DO_RECENT, DO_LIGHT, DO_PREV, DO_QUIET, DO_LAUNCHER, DO_LOCK, DO_APP, NDOES };   // (kept as a digit: new ones go at the end)
static const char *const WRIST_DOES[NDOES] = { "Nothing", "Play or pause", "Next song", "Recent apps", "Flashlight", "Previous song",
                                               "Do not disturb", "All apps", "Screen off", "Open an app" };
static const char *const WRIST_KEY[2] = { "wrist.turn", "wrist.shake" }, *const WRIST_APP[2] = { "wrist.turn.app", "wrist.shake.ap" };   // (15 bytes at most)
static const char *const WRIST_NAME[2] = { "Turn your wrist", "Shake your wrist" };
static int wrist_does(int which)
{
    char v[4] = "";
    if (!settings_get(WRIST_KEY[which], v, sizeof v)) return which ? DO_PLAY : DO_NEXT;
    return v[0] >= '0' && v[0] < '0' + NDOES ? v[0] - '0' : 0;
}
/// The app a gesture opens (NULL: none chosen, or it is gone).
static const fig_app_t *wrist_app(int which)
{
    char id[FIG_APP_ID_MAX + 1] = "";
    settings_get(WRIST_APP[which], id, sizeof id);
    for (int k = 0; id[0] && k < fig_app_count(); k++) if (!strcmp(fig_app_at(k)->id, id)) return fig_app_at(k);
    return NULL;
}
static bool wrist_open(const fig_app_t *a)
{
    if (!a || !a->on_open || fig_app_foreground() == a) return false;
    a->on_open();
    return true;
}
/// Off once, on this system's first start: the stock's own setting may have been left on, where a turn of the wrist opened
/// one of its screens. After that the switch says.
void fig__wrist_first(void)
{
    char v[4] = "";
    if (board_gestures(-1) < 0 || settings_get("wrist.set", v, sizeof v)) return;
    board_gestures(0);
    settings_set("wrist.set", "1");
}
/// A gesture the board read, with the screen on (0: the wrist turned, 1: shaken).
void fig__wrist(int which)
{
    extern void fig__recent_open(void);
    if (which < 0 || which > 1 || board_gestures(-1) != 1 || fig_dialog_any() || fig_nav_moving()) return;
    cp_media_t c;
    fig_media_cmd_t cmd;
    const int does = wrist_does(which);
    switch (does) {
    case DO_PLAY: case DO_NEXT: case DO_PREV:
        cp_media(&c);                                    // the phone's app, else the stock's own link
        if (c.state != CP_MEDIA_ON && !fig_media_get(&c.now)) return;
        cmd = does == DO_NEXT ? FIG_MEDIA_NEXT : does == DO_PREV ? FIG_MEDIA_PREVIOUS : c.now.playing ? FIG_MEDIA_PAUSE : FIG_MEDIA_PLAY;
        if ((c.state == CP_MEDIA_ON ? cp_media_cmd(cmd, 0) : fig_media_cmd(cmd)) != FIG_OK) return;
        break;
    case DO_RECENT: fig__recent_open(); break;
    case DO_LIGHT:
        for (int k = 0; k < fig_app_count(); k++) if (!strcmp(fig_app_at(k)->id, "flashlight")) wrist_open(fig_app_at(k));
        break;
    case DO_QUIET: fig_dnd_set(!fig_dnd()); break;
    case DO_LAUNCHER: fig_nav_launcher(); break;
    case DO_LOCK: { extern void fig__lock_now(void); fig__lock_now(); return; }                    // (dark is the answer)
    case DO_APP: if (!wrist_open(wrist_app(which))) return; break;
    default: return;
    }
    fig__vib_buzz(1);                                    // felt: the eyes may be elsewhere
}
extern const fig_screen_t FIG_SCREEN_WRIST;
static rows_t *Wp;
static int wristOf;                       // the gesture whose page is open
static int wrist_fill(void)
{
    const bool on = board_gestures(-1) == 1;
    memset(Wp->kind, 0, sizeof Wp->kind);
    Wp->head = "Wrist gestures";
    Wp->b[1] = (fig_button_t){ .icon = -1, .label = "Wrist gestures", .sub = "With the screen on",
                               .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    if (!on) { Wp->kind[2] = 2; Wp->b[2].label = "Off for the watch's own system too"; return 3; }
    for (int g = 0; g < 2; g++) {
        const int does = wrist_does(g);
        const fig_app_t *ap = does == DO_APP ? wrist_app(g) : NULL;
        snprintf(Wp->sub[2 + g], sizeof Wp->sub[0], ap ? "Open %.40s" : "%s", ap ? ap->name : WRIST_DOES[does]);
        Wp->b[2 + g] = (fig_button_t){ .icon = -1, .label = WRIST_NAME[g], .sub = Wp->sub[2 + g] };
    }
    return 4;
}
static void wrist_enter(void)
{
    if (!fig__screen_mem(&Wp, sizeof(rows_t), &FIG_SCREEN_WRIST)) return;
    int n = wrist_fill();
    rows_layout(Wp, n);
}
static void wrist_step(float dt)
{
    if (!Wp) return;
    int n = wrist_fill();
    if (n != Wp->L.n) rows_layout(Wp, n);
    fig_list_step(&Wp->L, dt);
}
static void wrist_draw(const fig_xf_t *f, float a) { if (Wp) fig_list_draw(&Wp->L, f, a); }
static void wrist_press(float x, float y, bool d) { if (Wp) fig_list_press(&Wp->L, x, y, d); }
static void wrist_tap(float x, float y)
{
    int i = Wp ? fig_list_hit(&Wp->L, x, y) : -1;
    if (i < 1 || Wp->kind[i]) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i == 1) { board_gestures(board_gestures(-1) != 1); return; }
    extern const fig_screen_t FIG_SCREEN_WRIST_DOES;
    wristOf = i - 2;
    fig_nav_push(&FIG_SCREEN_WRIST_DOES, FIG_ENTER_PUSH);
}
static bool wrist_drag(int p, int axis, float dx, float dy, float v) { return Wp && fig_list_drag(&Wp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_WRIST = { .name = "wrist gestures", .time = true, .enter = wrist_enter, .step = wrist_step,
                                        .draw = wrist_draw, .press = wrist_press, .tap = wrist_tap, .drag = wrist_drag };

// What one of them does: a page of its own, and the apps to choose from as another
extern const fig_screen_t FIG_SCREEN_WRIST_DOES, FIG_SCREEN_WRIST_APP;
static rows_t *Dp, *Pp;
static void does_fill(void)
{
    const int now = wrist_does(wristOf);
    const fig_app_t *ap = wrist_app(wristOf);
    Dp->head = WRIST_NAME[wristOf];
    for (int k = 0; k < NDOES; k++)
        Dp->b[1 + k] = (fig_button_t){ .icon = -1, .label = WRIST_DOES[k], .sub = k == DO_APP ? (ap ? ap->name : "Choose which") : NULL,
                                       .kind = now == k ? FIG_BTN_TONAL : FIG_BTN_CONTAINER, .trailing = now == k ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
}
static void does_enter(void)
{
    if (!fig__screen_mem(&Dp, sizeof(rows_t), &FIG_SCREEN_WRIST_DOES)) return;
    does_fill();
    rows_layout(Dp, 1 + NDOES);
}
static void does_step(float dt) { if (Dp) { does_fill(); fig_list_step(&Dp->L, dt); } }
static void does_draw(const fig_xf_t *f, float a) { if (Dp) fig_list_draw(&Dp->L, f, a); }
static void does_press(float x, float y, bool d) { if (Dp) fig_list_press(&Dp->L, x, y, d); }
static void does_tap(float x, float y)
{
    const int i = Dp ? fig_list_hit(&Dp->L, x, y) : -1;
    if (i < 1 || i > NDOES) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i - 1 == DO_APP) { fig_nav_push(&FIG_SCREEN_WRIST_APP, FIG_ENTER_PUSH); return; }      // (chosen with its app)
    settings_set(WRIST_KEY[wristOf], (char[2]){ (char)('0' + i - 1), 0 });
}
static bool does_drag(int p, int axis, float dx, float dy, float v) { return Dp && fig_list_drag(&Dp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_WRIST_DOES = { .name = "wrist action", .time = true, .enter = does_enter, .step = does_step,
                                             .draw = does_draw, .press = does_press, .tap = does_tap, .drag = does_drag };

static void app_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx);
static void pick_enter(void)
{
    if (!fig__screen_mem(&Pp, sizeof(rows_t), &FIG_SCREEN_WRIST_APP)) return;
    const fig_app_t *now = wrist_does(wristOf) == DO_APP ? wrist_app(wristOf) : NULL;
    memset(Pp->kind, 0, sizeof Pp->kind);
    Pp->head = "Open an app";
    int n = 1;
    for (int k = 0; k < fig_app_count() && n < MAXROWS; k++) {
        const fig_app_t *a = fig_app_at(k);
        if (!a->on_open) continue;                       // (a face only)
        Pp->app[n] = a;
        Pp->b[n++] = (fig_button_t){ .icon = -1, .draw_avatar = app_avatar, .ctx = (void *)a, .label = a->name, .kind = a == now ? FIG_BTN_TONAL : FIG_BTN_CONTAINER };
    }
    rows_layout(Pp, n);
}
static void pick_step(float dt) { if (Pp) fig_list_step(&Pp->L, dt); }
static void pick_draw(const fig_xf_t *f, float a) { if (Pp) fig_list_draw(&Pp->L, f, a); }
static void pick_press(float x, float y, bool d) { if (Pp) fig_list_press(&Pp->L, x, y, d); }
static void pick_tap(float x, float y)
{
    const int i = Pp ? fig_list_hit(&Pp->L, x, y) : -1;
    if (i < 1 || i >= Pp->L.n) return;
    fig_sfx(FIG_SFX_CLICK);
    settings_set(WRIST_APP[wristOf], Pp->app[i]->id);
    settings_set(WRIST_KEY[wristOf], (char[2]){ '0' + DO_APP, 0 });
    fig_nav_back();
}
static bool pick_drag(int p, int axis, float dx, float dy, float v) { return Pp && fig_list_drag(&Pp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_WRIST_APP = { .name = "wrist app", .time = true, .enter = pick_enter, .step = pick_step,
                                            .draw = pick_draw, .press = pick_press, .tap = pick_tap, .drag = pick_drag };

// ----- Display: Brightness (the M pill as a row: it drags in place) and Screen off after (radio rows) -----

static const int OFF_AFTER[] = { 10, 15, 30, 60, 300 };
#define NOFF (int)(sizeof OFF_AFTER / sizeof OFF_AFTER[0])
#define ROW_PILL 2                    // the pill's row
#define ROW_OFF 4                     // the first radio
#define ROW_EXTRA (ROW_OFF + NOFF)    // Raise to wake / Always-on display / Auto-brightness
extern int board_raise_wake(int set);
__attribute__((weak)) int board_aod_get(void) { return -1; }
__attribute__((weak)) int board_aod_set(uint8_t mode) { (void)mode; return -1; }
__attribute__((weak)) int board_autobright_get(void) { return -1; }
__attribute__((weak)) int board_autobright_set(bool on) { (void)on; return -1; }
static int8_t raiseOn = -1, aodMode = -1, autoBright = -1;
extern int fig__launcher_picks(int set);
static int8_t rowCharge = -1, rowRaise = -1, rowAod = -1, rowAuto = -1, rowPicks = -1;
static rows_t *Dp;
#define Dsp (*Dp)
static void bright_format(float v, char *out, int n) { int b = (int)roundf(v * BRIGHT_STOPS); if (b) snprintf(out, n, "%d", b); else snprintf(out, n, "Auto"); }
static void bright_changed(float v, bool done, void *ctx)
{
    (void)ctx;
    fig__bright_step_set((int)roundf(v * BRIGHT_STOPS), done);
}
static float bright_now(void) { return fig__bright_step() / (float)BRIGHT_STOPS; }
static int display_fill(void)
{
    memset(Dsp.kind, 0, sizeof Dsp.kind);
    Dsp.head = "Display";
    Dsp.kind[1] = 1; Dsp.b[1].label = "Brightness";
    Dsp.kind[ROW_PILL] = 3;
    Dsp.kind[3] = 1; Dsp.b[3].label = "Screen off after";
    for (int k = 0; k < NOFF; k++) {
        bool on = fig_screen_off_after() == OFF_AFTER[k];
        off_after_name(Dsp.sub[ROW_OFF + k], sizeof Dsp.sub[ROW_OFF + k], OFF_AFTER[k]);
        Dsp.b[ROW_OFF + k] = (fig_button_t){ .icon = -1, .label = Dsp.sub[ROW_OFF + k], .kind = on ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                     .trailing = on ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
    }
    int n = ROW_EXTRA;
    rowRaise = rowAod = rowAuto = rowCharge = rowPicks = -1;
    if (raiseOn >= 0) {
        rowRaise = (int8_t)n;
        Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Raise to wake",
                                     .sub = fig_dnd() ? "Off while Do not disturb is on" : "Lift your wrist for on, turn it away for off",
                                     .trailing = raiseOn ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (raiseOn >= 0) {
        rowCharge = (int8_t)n;
        Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Charging screen",
                                     .sub = "Stays on while it charges",
                                     .trailing = fig__charge_look(-1) ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (aodMode >= 0) {
        static const char *const AOD_SUB[3] = { "Off", "Scheduled \xC2\xB7 all day", "Smart \xC2\xB7 minimal OLED" };
        rowAod = (int8_t)n;
        Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Always-on display",
                                     .sub = AOD_SUB[aodMode % 3],
                                     .kind = aodMode ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                     .trailing = FIG_TRAIL_NONE };
    }
    if (autoBright >= 0) {
        rowAuto = (int8_t)n;
        Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Auto-brightness",
                                     .sub = "Adjust to ambient light",
                                     .trailing = autoBright ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (fig_has(FIG_HW_KNOB)) {
        const bool on = fig__launcher_picks(-1);
        rowPicks = (int8_t)n;
        Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Crown picks apps", .sub = on ? "A turn goes app to app" : "A turn only scrolls the apps",
                                     .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    Dsp.b[n++] = (fig_button_t){ .icon = -1, .label = "Tiles",
                                 .sub = "Enable or hide home tiles",
                                 .trailing = FIG_TRAIL_NONE };
    return n;
}
static void display_enter(void)
{
    fig__screen_mem(&Dp, sizeof(rows_t), &FIG_SCREEN_DISPLAY);
    pills_alloc(&FIG_SCREEN_DISPLAY);
    if (!Dp || !Pl) return;
    raiseOn = (int8_t)board_raise_wake(-1);
    aodMode = (int8_t)board_aod_get();
    autoBright = (int8_t)board_autobright_get();
    int n = display_fill();
    rows_layout(&Dsp, n);
    Pl->rowV = bright_now();
    Pl->row = (fig_pill_t){ .axis = FIG_PILL_H, .size = FIG_PILL_M, .value = &Pl->rowV, .stops = BRIGHT_AT + fig__bright_least(), .n = BRIGHT_STOPS + 1 - fig__bright_least(),
                            .icon = FIG_ICON_LIGHT_MODE, .format = bright_format, .changed = bright_changed, .no_fold = true, .nub = 112 };
    fig_pill_init(&Pl->row);
}
static void display_step(float dt)
{
    if (!Dp || !Pl) return;
    if (autoBright >= 0) autoBright = (int8_t)board_autobright_get();       // (its slider's Auto too)
    display_fill(); fig_list_step(&Dsp.L, dt);
    if (!Pl->row.st.dragging) Pl->rowV = bright_now();
    fig_pill_step(&Pl->row, dt);
}
static void display_draw(const fig_xf_t *f, float a) { if (Pl) Pl->rowShown = false; if (Dp) fig_list_draw(&Dsp.L, f, a); }
static void display_moving(const fig_xf_t *f, float a) { if (Pl && Pl->rowShown) fig_pill_draw(&Pl->rowF, Pl->rowA, &Pl->row); }
static bool display_box(int b[4]) { return Pl && Pl->rowShown && fig_pill_moving_box(&Pl->row, b); }
static bool display_claim(float x, float y) { return Pl && Pl->rowShown && fig_pill_swipe_claim(&Pl->row, x, y); }
static void display_press(float x, float y, bool d) { fig_list_press(&Dsp.L, x, y, d); if (Pl) fig_pill_press(&Pl->row, x, y, d && Pl->rowShown); }
static void display_tap(float x, float y)
{
    if (Pl && Pl->rowShown && fig_pill_tap(&Pl->row, x, y)) return;
    int i = fig_list_hit(&Dsp.L, x, y);
    if (i == rowRaise && raiseOn >= 0) { fig_sfx(FIG_SFX_CLICK); raiseOn = (int8_t)board_raise_wake(!raiseOn); return; }
    if (i == rowCharge && raiseOn >= 0) { fig_sfx(FIG_SFX_CLICK); fig__charge_look(!fig__charge_look(-1)); return; }
    if (i == rowPicks && i > 0) { fig_sfx(FIG_SFX_CLICK); fig__launcher_picks(!fig__launcher_picks(-1)); return; }
    if (i == rowAod && aodMode >= 0) {
        // Off (0) -> Smart (2) -> Scheduled (1) -> Off (0)
        uint8_t next = (aodMode == 0) ? 2 : (aodMode == 2) ? 1 : 0;
        fig_sfx(FIG_SFX_CLICK);
        aodMode = (int8_t)board_aod_set(next);
        return;
    }
    if (i == rowAuto && autoBright >= 0) {
        fig_sfx(FIG_SFX_CLICK);
        autoBright = (int8_t)board_autobright_set(!autoBright);
        return;
    }
    if (i >= ROW_EXTRA && i < Dsp.L.n && Dsp.b[i].label && !strcmp(Dsp.b[i].label, "Tiles")) {
        extern const fig_screen_t FIG_SCREEN_TILES;
        fig_sfx(FIG_SFX_CLICK);
        fig_nav_push(&FIG_SCREEN_TILES, FIG_ENTER_PUSH);
        return;
    }
    if (i < ROW_OFF || i >= ROW_OFF + NOFF) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_screen_off_after_set(OFF_AFTER[i - ROW_OFF]);
}
static bool display_drag(int p, int axis, float dx, float dy, float v)
{
    if (Pl && (Pl->row.st.dragging || (p == FIG_DRAG_BEGIN && axis == 0))) return fig_pill_drag(&Pl->row, p, axis, dx, dy, v);
    return fig_list_drag(&Dsp.L, p, axis, dy);
}
const fig_screen_t FIG_SCREEN_DISPLAY = { .name = "display", .time = true, .enter = display_enter, .step = display_step,
                                        .draw = display_draw, .press = display_press, .tap = display_tap, .drag = display_drag,
                                        .draw_moving = display_moving, .moving_box = display_box, .swipe_claim = display_claim };

// ----- Volume and Brightness: the disc pill. The page is the slider; a swipe right is back; mute stays quick settings' tile -----

static void still(const fig_xf_t *f, float a) { (void)f; (void)a; }

static void vol_format(float v, char *out, int n) { int i = (int)roundf(v * 10); if (i) snprintf(out, n, "%d", i); else snprintf(out, n, "Off"); }
static void vol_changed(float v, bool done, void *ctx)
{
    int i = (int)roundf(v * 10);
    if (done) fig_volume_set(i); else fig_volume_preview(i);
}
static void volume_enter(void)
{
    pills_alloc(&FIG_SCREEN_VOLUME);
    if (!Pl) return;
    Pl->volV = volume / 10.0f;
    Pl->vol = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &Pl->volV, .stops = VOL_AT, .n = VOL_STOPS,
                            .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = vol_format, .changed = vol_changed };
    fig_pill_init(&Pl->vol);
}
static void volume_step(float dt) { if (!Pl) return; if (!Pl->vol.st.dragging) Pl->volV = volume / 10.0f; fig_pill_step(&Pl->vol, dt); }
static void volume_moving(const fig_xf_t *f, float a) { if (Pl) fig_pill_draw(f, a, &Pl->vol); }
static bool volume_box(int b[4]) { return Pl && fig_pill_moving_box(&Pl->vol, b); }
static void volume_press(float x, float y, bool down) { if (Pl) fig_pill_press(&Pl->vol, x, y, down); }
static void volume_tap(float x, float y) { if (Pl) fig_pill_tap(&Pl->vol, x, y); }
static bool volume_drag(int p, int axis, float dx, float dy, float v) { return Pl && fig_pill_drag(&Pl->vol, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_VOLUME = { .name = "volume", .enter = volume_enter, .step = volume_step, .draw = still, .draw_moving = volume_moving,
                                         .moving_box = volume_box, .press = volume_press, .tap = volume_tap, .drag = volume_drag };

static void bright_enter(void)
{
    pills_alloc(&FIG_SCREEN_BRIGHTNESS);
    if (!Pl) return;
    Pl->brightV = bright_now();
    Pl->bright = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &Pl->brightV, .stops = BRIGHT_AT + fig__bright_least(), .n = BRIGHT_STOPS + 1 - fig__bright_least(),
                               .icon = FIG_ICON_LIGHT_MODE, .format = bright_format, .changed = bright_changed };
    fig_pill_init(&Pl->bright);
}
static void bright_step(float dt) { if (!Pl) return; if (!Pl->bright.st.dragging) Pl->brightV = bright_now(); fig_pill_step(&Pl->bright, dt); }
static void bright_moving(const fig_xf_t *f, float a) { if (Pl) fig_pill_draw(f, a, &Pl->bright); }
static bool bright_box(int b[4]) { return Pl && fig_pill_moving_box(&Pl->bright, b); }
static void bright_press(float x, float y, bool down) { if (Pl) fig_pill_press(&Pl->bright, x, y, down); }
static void bright_tap(float x, float y) { if (Pl) fig_pill_tap(&Pl->bright, x, y); }
static bool bright_drag(int p, int axis, float dx, float dy, float v) { return Pl && fig_pill_drag(&Pl->bright, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_BRIGHTNESS = { .name = "brightness", .enter = bright_enter, .step = bright_step, .draw = still, .draw_moving = bright_moving,
                                             .moving_box = bright_box, .press = bright_press, .tap = bright_tap, .drag = bright_drag };

// ----- Lights (a board with LEDs: leds.c): the disc pill, four stops; the LEDs show each as it's turned to -----

static float lightsV;
static fig_pill_t lightsP;
static void lights_format(float v, char *out, int n) { snprintf(out, n, "%s", LIGHTS_NAME[(int)roundf(v * 3)]); }
static void lights_changed(float v, bool done, void *ctx) { fig__leds_strength_set((int)roundf(v * 3)); }
static const float LIGHTS_AT[4] = { 0, 1 / 3.0f, 2 / 3.0f, 1 };
static void lights_enter(void)
{
    lightsV = fig__leds_strength() / 3.0f;
    lightsP = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &lightsV, .stops = LIGHTS_AT, .n = 4,
                            .icon = FIG_ICON_LIGHTBULB, .format = lights_format, .changed = lights_changed };
    fig_pill_init(&lightsP);
}
static void lights_step(float dt) { fig_pill_step(&lightsP, dt); }
static void lights_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &lightsP); }
static bool lights_box(int b[4]) { return fig_pill_moving_box(&lightsP, b); }
static void lights_press(float x, float y, bool down) { fig_pill_press(&lightsP, x, y, down); }
static void lights_tap(float x, float y) { fig_pill_tap(&lightsP, x, y); }
static bool lights_drag(int p, int axis, float dx, float dy, float v) { return fig_pill_drag(&lightsP, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_LIGHTS = { .name = "lights", .enter = lights_enter, .step = lights_step, .draw = still, .draw_moving = lights_moving,
                                         .moving_box = lights_box, .press = lights_press, .tap = lights_tap, .drag = lights_drag };

// ----- about: cards of facts -----

static fig_list_t *abp;
#define ab (*abp)
static char nameLine[40], systemLine[72];
static const char *const AB[][2] = {
    { "Name", "" },
    { "Device", "" },
    { "Screen", "" },
    { "System", "" },
    { "Apps", "" },
    { "Diagnostics", "" },
    { "Port", "" },
};
static char appsLine[16], screenLine[48], *diagLine;
static bool aboutHasDiag;
#define DIAG_MAX 640
__attribute__((weak)) bool board_diag(char *out, int n) { (void)out; (void)n; return false; }
/// Row i's value (the board's own: board.h)
static const char *about_title(int i)
{
    if (i == (aboutHasDiag ? 7 : 6)) return "Firmware";
    return AB[i - 1][0];
}
static const char *about_value(int i)
{
    if (i == (aboutHasDiag ? 7 : 6)) return "Ported by IDK";
    switch (i) {
    case 1: return nameLine;
    case 2: return board_name();
    case 3: return screenLine;
    case 4: return systemLine;
    case 5: return appsLine;
    case 6: return diagLine;
    default: return "";
    }
}
static void about_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, "About", w / 2, 32); return; }
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    fig_text(&FIG_TYPE_TITLE_MEDIUM, about_title(i), f, 28, 24, th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_LARGE, about_value(i), 358, (aboutHasDiag && i == 6) ? 20 : 4, FIG_TEXT_LEFT), f, 28, 24 + 36 + 4, th->onSurfaceVariant, a);
}
static void about_enter(void)
{
    if (!abp) abp = fig_list_alloc();
    if (!abp) return;
    snprintf(systemLine, sizeof systemLine, FIG_OS_NAME ", %s\nBased on figOS " FIG_OS_VERSION, fig_os_commit());
    snprintf(appsLine, sizeof appsLine, "%d", fig_app_count());              // (the names: Settings › Apps)
    extern const char *link_device_name(void);
    snprintf(nameLine, sizeof nameLine, "%s", link_device_name());
    snprintf(screenLine, sizeof screenLine, "%d \xC3\x97 %d px %s", FIG_W, FIG_H,
             board_caps() & BOARD_CAP_EMISSIVE ? "AMOLED, CO5300" : "IPS LCD, GC9A01");
    if (!diagLine) diagLine = heap_caps_calloc(1, DIAG_MAX, MALLOC_CAP_SPIRAM);
    aboutHasDiag = diagLine && board_diag(diagLine, DIAG_MAX);
    ab.n = aboutHasDiag ? 8 : 7; ab.draw = about_item;
    ab.h[0] = FIG_LIST_HEADER_H; ab.w[0] = FIG_LIST_HEADER_W; ab.r0[0] = 0;
    for (int i = 1; i < ab.n; i++) {
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_LARGE, about_value(i), 358, (aboutHasDiag && i == 6) ? 20 : 4, FIG_TEXT_LEFT);
        ab.h[i] = (int16_t)(24 + 36 + 4 + (t ? t->box_h : 36) + 24); ab.w[i] = FIG_ROW_W; ab.r0[i] = FIG_RADIUS_L;
    }
    fig_list_reset(&ab, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void about_step(float dt) { fig_list_step(&ab, dt); }
static void about_draw(const fig_xf_t *f, float a) { fig_list_draw(&ab, f, a); }
static bool about_drag(int p, int axis, float dx, float dy, float v) { return fig_list_drag(&ab, p, axis, dy); }
const fig_screen_t FIG_SCREEN_ABOUT = { .name = "about", .time = true, .enter = about_enter, .step = about_step, .draw = about_draw, .drag = about_drag };

// ----- Apps: every app; an app's own page (Use as watch face, for an app that can be the face; Open) -----

static rows_t *Ap;                        // the list (PSRAM)
static const fig_app_t *appShown;          // the app page's
extern const fig_screen_t FIG_SCREEN_APP;

static void app_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx)
{
    const fig_app_t *app = ctx;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    if (app->icon_image || app->draw_icon) fig_app_icon(f, a, app, cx, cy, size);
    else { fig_circle(f, cx, cy, size / 2, th->onPrimaryContainer, a); fig_icon(f, app->icon, cx, cy, size * 0.55f, th->primaryContainer, a); }
    fig__set_theme(NULL);
}
static void apps_enter(void)
{
    if (!fig__screen_mem(&Ap, sizeof(rows_t), &FIG_SCREEN_APPS)) return;
    memset(Ap->kind, 0, sizeof Ap->kind);
    Ap->head = "Apps";
    int n = 1;
    const fig_app_t *fa = fig_face_app();
    for (int i = 0; i < fig_app_count() && n < MAXROWS; i++, n++) {
        const fig_app_t *a = fig_app_at(i);
        Ap->app[n] = a;
        Ap->b[n] = (fig_button_t){ .icon = -1, .draw_avatar = app_avatar, .ctx = (void *)a, .label = a->name, .sub = a == fa ? "Face" : NULL };
    }
    rows_layout(Ap, n);
}
static void apps_step(float dt) { if (Ap) fig_list_step(&Ap->L, dt); }
static void apps_draw(const fig_xf_t *f, float a) { if (Ap) fig_list_draw(&Ap->L, f, a); }
static void apps_press(float x, float y, bool d) { if (Ap) fig_list_press(&Ap->L, x, y, d); }
static void apps_tap(float x, float y)
{
    int i = Ap ? fig_list_hit(&Ap->L, x, y) : -1;
    if (i < 1 || i >= Ap->L.n) return;
    fig_sfx(FIG_SFX_CLICK);
    appShown = Ap->app[i];
    fig_nav_push(&FIG_SCREEN_APP, FIG_ENTER_PUSH);
}
static bool apps_drag(int p, int axis, float dx, float dy, float v) { return Ap ? fig_list_drag(&Ap->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APPS = { .name = "apps", .time = true, .enter = apps_enter, .step = apps_step, .draw = apps_draw,
                                       .press = apps_press, .tap = apps_tap, .drag = apps_drag };

extern const fig_screen_t FIG_SCREEN_APP;
static rows_t *Pp;                        // an app's page
static int rowFace = -1, rowOpen = -1;
static int8_t rowPerm[FIG_PERM_KINDS];
/// Where it came from, in Pp->sub[0] (looked up once: the page is filled again each frame).
static void app_fact(const fig_app_t *a)
{
    char *o = Pp->sub[0];
    const size_t cap = sizeof Pp->sub[0];
    snprintf(o, cap, a->optional ? "Part of the watch, from the Store" : fig__wasm_is(a) ? "Installed" : "Part of the watch");
    fig_wasm_info_t *in = fig__wasm_is(a) ? heap_caps_calloc(FIG_WASM_MAX, sizeof *in, MALLOC_CAP_SPIRAM) : NULL;
    const int k = in ? fig__wasm_list(in, FIG_WASM_MAX) : 0;
    for (int i = 0; i < k; i++) if (!strcmp(in[i].id, a->id)) {
        const unsigned long kb = (in[i].size + 1023) / 1024;
        if (in[i].version) snprintf(o, cap, "Installed, %lu KB, build %lu", kb, (unsigned long)in[i].version);
        else snprintf(o, cap, "Installed, %lu KB", kb);
    }
    heap_caps_free(in);
}
static void app_fill(void)
{
    const fig_app_t *a = appShown;
    memset(Pp->kind, 0, sizeof Pp->kind);
    Pp->head = a->name;
    int n = 1;
    rowFace = rowOpen = -1;
    if (a->face_screen || a->face_draw) {
        bool on = fig_face_app() == a;
        rowFace = n;
        Pp->b[n++] = (fig_button_t){ .icon = -1, .label = "Use as face", .sub = on && !a->face_draw ? "Home opens it" : NULL, .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    for (int k = 0; k < FIG_PERM_KINDS; k++) {
        rowPerm[k] = -1;
        fig_perm_t v = fig_permission(a, (fig_perm_kind_t)k);
        if (v == FIG_PERM_ASK) continue;  // it asked: the answer, and the switch to change it
        const char *label, *allowed;
        int icon;
        fig__perm_kind((fig_perm_kind_t)k, &label, &allowed, &icon);
        rowPerm[k] = n;
        Pp->b[n++] = (fig_button_t){ .icon = icon, .label = label, .sub = v == FIG_PERM_ALLOWED ? allowed : "Not allowed",
                                     .trailing = v == FIG_PERM_ALLOWED ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (a->on_open) { rowOpen = n; Pp->b[n++] = (fig_button_t){ .icon = FIG_ICON_PLAY, .label = "Open" }; }
    Pp->b[n++] = (fig_button_t){ .icon = FIG_ICON_INFO, .label = "About", .sub = Pp->sub[0], .kind = FIG_BTN_PLAIN };
    Pp->L.n = n;
}
/// An app's page, from wherever it was asked for (the launcher's long press).
void fig__app_page(const fig_app_t *app) { appShown = app; fig_nav_push(&FIG_SCREEN_APP, FIG_ENTER_PUSH); }
static void app_enter(void)
{
    if (!fig__screen_mem(&Pp, sizeof(rows_t), &FIG_SCREEN_APP) || !appShown) return;
    app_fact(appShown);
    app_fill();
    rows_layout(Pp, Pp->L.n);
}
static void app_step(float dt) { if (!Pp || !appShown) return; int n = Pp->L.n; app_fill(); if (Pp->L.n != n) rows_layout(Pp, Pp->L.n); fig_list_step(&Pp->L, dt); }
static void app_draw(const fig_xf_t *f, float a) { if (Pp && appShown) fig_list_draw(&Pp->L, f, a); }
static void app_press(float x, float y, bool d) { if (Pp) fig_list_press(&Pp->L, x, y, d); }
static void app_tap(float x, float y)
{
    int i = Pp ? fig_list_hit(&Pp->L, x, y) : -1;
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i == rowFace) fig_face_app_set(appShown, fig_face_app() != appShown);   // the user's choice: no question asked
    else if (i == rowOpen) { fig_nav_jump(NULL); if (appShown->on_open && fig_nav_root() != appShown->face_screen) appShown->on_open(); }
    else for (int k = 0; k < FIG_PERM_KINDS; k++) if (i == rowPerm[k])
        fig__perm_set(appShown, (fig_perm_kind_t)k, fig_permission(appShown, (fig_perm_kind_t)k) == FIG_PERM_ALLOWED ? FIG_PERM_DENIED : FIG_PERM_ALLOWED);
}
static bool app_drag(int p, int axis, float dx, float dy, float v) { return Pp ? fig_list_drag(&Pp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APP = { .name = "app settings", .time = true, .enter = app_enter, .step = app_step, .draw = app_draw,
                                      .press = app_press, .tap = app_tap, .drag = app_drag };
