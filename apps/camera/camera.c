// The phone's camera from the wrist (the watch has none): what it sees, photos and videos, its zoom (the crown), its light,
// a timer, the other camera. IDK Companion runs the camera and saves on the phone (R1C, core/companion.h). The phone's own
// camera app can be opened from here too, but Android lets no app see through another one: nothing shows then.
// Memory: only while its screen is open, and the phone's camera closes with it.
#include "camera.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "figos.h"

#define C FIG_REF_C
#define SHOOT_Y 390.0f
#define SHOOT_R 40.0f
#define SIDE_X 112.0f                    // the two small buttons, from the middle
#define SIDE_Y 360.0f
#define SIDE_R 34.0f
#define CHIP_Y 104.0f                    // the line under the top bar: the zoom, the video's time, what was saved
#define FLASH_S 0.25
#define ZOOM_MAX 80                      // × 10

enum { B_NONE = -1, B_SHOOT, B_FLIP, B_TIMER };
static const uint8_t WAITS[] = { 0, 3, 10 };

static struct {
    bool open;
    int8_t wait, down;
    cp_cam_state_t was;
    double shotAt, savedAt, zoomAt, sentAt;      // savedAt: "1 photo" shows; zoomAt: the zoom was turned; sentAt: the phone told
    int zoom, zoom0, told;
    bool video;                          // what was saved last was one
} K = { .down = B_NONE };
static const fig_screen_t MAIN;

static bool seeing(const cp_cam_t *c) { return c->state == CP_CAM_READY || c->state == CP_CAM_COUNTING || c->state == CP_CAM_TAKEN || c->state == CP_CAM_RECORDING; }
static cp_cam_t cam(void) { cp_cam_t c; cp_cam(&c); return c; }

static void start(void)
{
    K.open = true;
    K.was = CP_CAM_OPENING;
    K.zoom = K.told = 10;
    K.savedAt = K.zoomAt = 0;
    cp_cam_cmd(CP_CAM_OPEN, 0);
}
static void stop(void)
{
    if (!K.open) return;
    K.open = false;
    cp_cam_cmd(CP_CAM_CLOSE, 0);
}
static void shoot(void)
{
    const cp_cam_t c = cam();
    int e = FIG_ERR_BUSY;
    if (c.state == CP_CAM_RECORDING) e = cp_cam_cmd(CP_CAM_RECORD, 0);
    else if (c.state == CP_CAM_READY) e = c.video ? cp_cam_cmd(CP_CAM_RECORD, 1) : cp_cam_cmd(CP_CAM_SHOOT, WAITS[K.wait]);
    else return;
    fig_sfx(e == FIG_OK ? FIG_SFX_CLICK : FIG_SFX_FAILURE);
}
static void zoom_to(int z)
{
    z = z < 10 ? 10 : z > ZOOM_MAX ? ZOOM_MAX : z;
    if (z != K.zoom) K.zoomAt = fig_now();
    K.zoom = z;
}

static void enter(void) { K.down = B_NONE; start(); }
static void step(float dt)
{
    (void)dt;
    const cp_cam_t c = cam();
    const double t = fig_now();
    if (c.state != K.was) {
        if (c.state == CP_CAM_TAKEN || K.was == CP_CAM_RECORDING) {
            K.video = K.was == CP_CAM_RECORDING;
            K.savedAt = t;
            if (!K.video) K.shotAt = t;
            fig_sfx(FIG_SFX_SUCCESS); fig_vibrate(40, 0.6f);
        } else if (c.state == CP_CAM_RECORDING) fig_vibrate(40, 0.6f);
        K.was = c.state;
    }
    if (seeing(&c) && K.zoom != K.told && t - K.sentAt >= 0.15 && cp_cam_cmd(CP_CAM_ZOOM, K.zoom) == FIG_OK) { K.told = K.zoom; K.sentAt = t; }
    fig_screen_keep_on(&CAMERA_APP, seeing(&c));
}

static void round_button(const fig_xf_t *f, float a, float x, bool on, bool down)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, x, SIDE_Y, SIDE_R, on ? th->primary : th->surfaceContainer, a);
    if (down) fig_circle(f, x, SIDE_Y, SIDE_R, th->onSurface, a * 2 * FIG_STATE_PRESSED);
}
static void chip(const fig_xf_t *f, float a, const char *s, bool live)
{
    const fig_theme_t *th = fig_theme();
    const float w = fig_text_width(&FIG_TYPE_LABEL_MEDIUM, s) + 2 * FIG_PAD_BUTTON, h = 44;
    fig_rrect(f, C - w / 2, CHIP_Y - h / 2, w, h, FIG_RADIUS_FULL(h), live ? th->errorContainer : th->surfaceContainer, a);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, s, f, C, CHIP_Y, live ? th->onErrorContainer : th->onSurface, a);
}
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    const cp_cam_t c = cam();
    const double t = fig_now();
    char n[24];
    if (c.state == CP_CAM_TOUCH) { fig__phone_page(f, a, FIG_ICON_SMARTPHONE, "Open it on your phone", "Tap the camera notification there"); return; }
    if (c.state == CP_CAM_OWN) { fig__phone_page(f, a, FIG_ICON_SMARTPHONE, "Open on your phone", "The phone's camera app shows only there"); return; }
    if (c.state == CP_CAM_FAILED || c.state == CP_CAM_OFF) {
        fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(c.err), c.err == CP_ERR_PERMISSION ? "Allow the camera in VeloOS on the phone" : cp_err_text(c.err));
        return;
    }
    if (!seeing(&c) || !c.px) { fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Opening the camera", f, C, 290, th->onSurface, a); return; }
    fig__phone_picture(f, a, c.px, c.w, c.h, c.frame);
    if (c.state == CP_CAM_COUNTING) {
        snprintf(n, sizeof n, "%d", c.count);
        fig_circle(f, C, 200, 84, th->surfaceContainerLow, a * 0.7f);
        fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, n, f, C, 200, th->onSurface, a);
        return;
    }
    const bool rec = c.state == CP_CAM_RECORDING;
    if (K.zoomAt > 0 && t - K.zoomAt < 1.2) { snprintf(n, sizeof n, "%d.%d\u00D7", K.zoom / 10, K.zoom % 10); chip(f, a, n, false); }
    else if (rec) { snprintf(n, sizeof n, "%d:%02d", c.count / 60, c.count % 60); chip(f, a, n, true); }
    else if (K.savedAt > 0 && t - K.savedAt < 3) {
        if (K.video) snprintf(n, sizeof n, "Video saved"); else snprintf(n, sizeof n, c.photos == 1 ? "1 photo" : "%d photos", c.photos);
        chip(f, a, n, false);
    }
    // the shutter: a disc in its ring; red for a video, a square while it records
    const fig_color_t ink = c.video || rec ? th->error : c.state == CP_CAM_TAKEN ? th->primary : th->onSurface;
    fig_circle(f, C, SHOOT_Y, SHOOT_R + 12, th->surfaceContainer, a);
    if (rec) fig_rrect(f, C - 22, SHOOT_Y - 22, 44, 44, FIG_SPACE_S, ink, a);
    else fig_circle(f, C, SHOOT_Y, K.down == B_SHOOT ? SHOOT_R - 6 : SHOOT_R, ink, a);
    if (c.state == CP_CAM_TAKEN) fig_icon(f, FIG_ICON_CHECK, C, SHOOT_Y, FIG_ICON_SIZE_M, th->onPrimary, a);
    if (rec) return;                     // (a video goes on with the camera and the light it began with)
    round_button(f, a, C - SIDE_X, c.front, K.down == B_FLIP);
    fig_icon(f, FIG_ICON_REFRESH, C - SIDE_X, SIDE_Y, FIG_ICON_SIZE_M, c.front ? th->onPrimary : th->onSurface, a);
    if (c.video) {                       // a light for a video, a timer for a photo
        round_button(f, a, C + SIDE_X, c.lamp, K.down == B_TIMER);
        fig_icon(f, FIG_ICON_BOLT, C + SIDE_X, SIDE_Y, FIG_ICON_SIZE_M, c.lamp ? th->onPrimary : th->onSurface, a);
        return;
    }
    round_button(f, a, C + SIDE_X, K.wait > 0, K.down == B_TIMER);
    if (K.wait) {
        snprintf(n, sizeof n, "%ds", WAITS[K.wait]);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, n, f, C + SIDE_X, SIDE_Y, th->onPrimary, a);
    } else fig_icon(f, FIG_ICON_TIMER, C + SIDE_X, SIDE_Y, FIG_ICON_SIZE_M, th->onSurface, a);
}
// what moves: the wait for its first picture, and the blink of the shutter
static bool waiting(const cp_cam_t *c) { return c->state == CP_CAM_OPENING || (seeing(c) && !c->px); }
static bool blink(void) { return K.was == CP_CAM_TAKEN && fig_now() - K.shotAt < FLASH_S; }
static void moving(const fig_xf_t *f, float a)
{
    const cp_cam_t c = cam();
    if (waiting(&c)) fig_loading(f, a, C, 200, FIG_LOADING_M, false);
    else if (blink()) {
        float t = (float)((fig_now() - K.shotAt) / FLASH_S);
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 224 * f->k, FIG_STROKE_RING * f->k, 0, 2 * FIG_PI, fig_theme()->onSurface, a * (1 - t));
    }
}
static bool box(int b[4])
{
    const cp_cam_t c = cam();
    if (waiting(&c)) return fig_loading_box(C, 200, FIG_LOADING_M, b);
    if (!blink()) return false;
    b[0] = b[1] = 0; b[2] = FIG_REF_W; b[3] = FIG_REF_H;
    return true;
}

static int at(float x, float y)
{
    const cp_cam_t c = cam();
    if (!c.px || (c.state != CP_CAM_READY && c.state != CP_CAM_TAKEN && c.state != CP_CAM_RECORDING)) return B_NONE;
    const float half = FIG_TARGET_MIN / 2.0f + 4;
    if (c.state != CP_CAM_RECORDING && fabsf(y - SIDE_Y) < half) {
        if (fabsf(x - (C - SIDE_X)) < half) return B_FLIP;
        if (fabsf(x - (C + SIDE_X)) < half) return B_TIMER;
    }
    return fabsf(x - C) < SHOOT_R + 18 && y > SHOOT_Y - SHOOT_R - 20 ? B_SHOOT : B_NONE;
}
static void press(float x, float y, bool d) { K.down = d ? (int8_t)at(x, y) : B_NONE; }
static void tap(float x, float y)
{
    const int b = at(x, y);
    if (b == B_SHOOT) { shoot(); return; }
    if (b == B_NONE) return;
    fig_sfx(FIG_SFX_CLICK);
    const cp_cam_t c = cam();
    if (b == B_FLIP) { cp_cam_cmd(CP_CAM_FLIP, 0); K.zoom = K.told = 10; }
    else if (c.video) cp_cam_cmd(CP_CAM_LAMP, !c.lamp);
    else K.wait = (int8_t)((K.wait + 1) % 3);
}
static bool rotary(int d)
{
    const cp_cam_t c = cam();
    if (!seeing(&c)) return false;
    const int was = K.zoom;
    zoom_to(K.zoom + d * (K.zoom < 20 ? 1 : 2));
    fig_rotary_level((float)(K.zoom - 10) / (ZOOM_MAX - 10));
    return K.zoom != was;
}
static bool drag(int p, int axis, float dx, float dy, float v)      // up: nearer
{
    (void)dx; (void)v;
    const cp_cam_t c = cam();
    if (axis != 1 || !seeing(&c)) return false;
    if (p == FIG_DRAG_BEGIN) { K.zoom0 = K.zoom; K.down = B_NONE; }
    zoom_to((int)((float)K.zoom0 * powf(2, -dy / 120) + 0.5f));
    return true;
}

// ----- the top bar's blind: photos or videos, the light, the phone's own camera app -----

static int m_n(void) { return 4; }
static void m_item(int i, fig_menu_item_t *o)
{
    const cp_cam_t c = cam();
    if (i < 2) { o->kind = FIG_MENU_CHOICE; o->label = i ? "Video" : "Photo"; o->icon = i ? FIG_ICON_PLAY : FIG_ICON_CENTER_FOCUS; o->checked = c.video == (i == 1); }
    else if (i == 2) { o->kind = FIG_MENU_SWITCH; o->label = "Light"; o->on = c.lamp; o->apart = true; }
    else { o->kind = FIG_MENU_ACTION; o->label = "Phone's camera"; o->sub = "Opens there"; o->icon = FIG_ICON_OPEN_IN_NEW; }
}
static void m_pick(int i)
{
    const cp_cam_t c = cam();
    if (i < 2) { if (c.video != (i == 1)) cp_cam_cmd(CP_CAM_VIDEO, i); }
    else if (i == 2) cp_cam_cmd(CP_CAM_LAMP, !c.lamp);
    else cp_cam_cmd(CP_CAM_OPEN_OWN, 0);
}
static const fig_menu_t MODES = { .app = &CAMERA_APP, .title = "Camera", .count = m_n, .item = m_item, .pick = m_pick };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    const cp_cam_t c = cam();
    if (!c.px || (c.state != CP_CAM_READY && c.state != CP_CAM_TAKEN)) return NULL;
    b = (fig_top_bar_t){ .n = 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = c.video ? FIG_ICON_PLAY : FIG_ICON_CENTER_FOCUS, .label = c.video ? "Video" : "Photo", .menu = &MODES } } };
    return &b;
}

static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    const cp_cam_t c = cam();
    *tonal = false;
    return c.state == CP_CAM_OWN ? "See it here" : c.state == CP_CAM_FAILED || c.state == CP_CAM_TOUCH || c.state == CP_CAM_OFF ? "Try again" : NULL;
}
static const fig_screen_t MAIN = { .name = "camera", .app = &CAMERA_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving, .moving_box = box,
                                   .press = press, .tap = tap, .drag = drag, .rotary = rotary, .top_bar = bar, .edge_action = edge, .edge_tap = start };

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_frame(float dt) { (void)dt; if (K.open && !fig_nav_on_stack(&MAIN)) stop(); }

static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(CAMERA_APP.seed);
    const float r = d / 2;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_rrect(f, cx - 0.22f * r, cy - 0.50f * r, 0.44f * r, 0.30f * r, 0.10f * r, th->onPrimary, a);
    fig_rrect(f, cx - 0.58f * r, cy - 0.36f * r, 1.16f * r, 0.84f * r, 0.20f * r, th->onPrimary, a);
    fig_circle(f, cx, cy + 0.06f * r, 0.28f * r, th->primary, a);
    fig_circle(f, cx, cy + 0.06f * r, 0.15f * r, th->onPrimary, a);
}

const fig_app_t CAMERA_APP = { .id = "camera", .name = "Camera", .icon = FIG_ICON_CENTER_FOCUS, .draw_icon = draw_icon, .seed = 0xFFB0CF, .optional = true,
                               .on_open = on_open, .on_frame = on_frame, .on_lock = stop };
