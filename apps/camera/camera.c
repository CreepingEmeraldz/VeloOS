// The phone's camera from the wrist (the watch has none): what it sees, and its shutter, a timer, the other camera. IDK
// Companion runs the camera and saves the photo on the phone (R1C, core/companion.h). The picture is small and comes about
// once a second: enough to frame with. Memory: only while its screen is open, and the phone's camera closes with it.
#include "camera.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/ui/phone_ui.h"
#include "figos.h"

#define C FIG_REF_C
#define SHOOT_Y 392.0f
#define SHOOT_R 40.0f
#define SIDE_X 112.0f                    // the two small buttons, from the middle
#define SIDE_Y 362.0f
#define SIDE_R 34.0f
#define FLASH_S 0.25

enum { B_NONE = -1, B_SHOOT, B_FLIP, B_TIMER };
static const uint8_t WAITS[] = { 0, 3, 10 };

static struct { bool open; int8_t wait, down; cp_cam_state_t was; double shotAt; } K = { .down = B_NONE };
static const fig_screen_t MAIN;

static bool seeing(const cp_cam_t *c) { return c->state == CP_CAM_READY || c->state == CP_CAM_COUNTING || c->state == CP_CAM_TAKEN; }

static void start(void)
{
    K.open = true;
    K.was = CP_CAM_OPENING;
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
    cp_cam_t c;
    cp_cam(&c);
    if (c.state != CP_CAM_READY) return;
    if (cp_cam_cmd(CP_CAM_SHOOT, WAITS[K.wait]) != FIG_OK) { fig_sfx(FIG_SFX_FAILURE); return; }
    fig_sfx(FIG_SFX_CLICK);
}

static void enter(void) { K.down = B_NONE; start(); }
static void step(float dt)
{
    (void)dt;
    cp_cam_t c;
    cp_cam(&c);
    if (c.state != K.was) {
        if (c.state == CP_CAM_TAKEN) { K.shotAt = fig_now(); fig_sfx(FIG_SFX_SUCCESS); fig_vibrate(40, 0.6f); }
        K.was = c.state;
    }
    fig_screen_keep_on(&CAMERA_APP, seeing(&c));
}

static void round_button(const fig_xf_t *f, float a, float x, bool on, bool down)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, x, SIDE_Y, SIDE_R, on ? th->primary : th->surfaceContainer, a);
    if (down) fig_circle(f, x, SIDE_Y, SIDE_R, th->onSurface, a * 2 * FIG_STATE_PRESSED);
}
static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    cp_cam_t c;
    cp_cam(&c);
    if (c.state == CP_CAM_TOUCH) { fig__phone_page(f, a, FIG_ICON_SMARTPHONE, "Open it on your phone", "Tap the camera notification there"); return; }
    if (c.state == CP_CAM_FAILED || c.state == CP_CAM_OFF) {
        fig__phone_page(f, a, FIG_ICON_SMARTPHONE, cp_err_title(c.err), c.err == CP_ERR_PERMISSION ? "Allow the camera in IDK Companion" : cp_err_text(c.err));
        return;
    }
    if (!seeing(&c) || !c.px) { fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, "Opening the camera", f, C, 290, th->onSurface, a); return; }
    fig__phone_picture(f, a, c.px, c.w, c.h, c.frame);
    if (c.state == CP_CAM_COUNTING) {
        char n[8];
        snprintf(n, sizeof n, "%d", c.count);
        fig_circle(f, C, 200, 84, th->surfaceContainerLow, a * 0.7f);
        fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, n, f, C, 200, th->onSurface, a);
        return;
    }
    if (c.photos) {                      // how many it took, where a clock would be
        char n[24];
        snprintf(n, sizeof n, c.photos == 1 ? "1 photo" : "%d photos", c.photos);
        float w = fig_text_width(&FIG_TYPE_LABEL_SMALL, n) + 2 * FIG_PAD_BUTTON;
        fig_rrect(f, C - w / 2, 34, w, 40, FIG_RADIUS_FULL(40), th->surfaceContainer, a);
        fig_text_mid(&FIG_TYPE_LABEL_SMALL, n, f, C, 54, th->onSurface, a);
    }
    // the shutter: a disc in its ring
    fig_circle(f, C, SHOOT_Y, SHOOT_R + 12, th->surfaceContainer, a);
    fig_circle(f, C, SHOOT_Y, K.down == B_SHOOT ? SHOOT_R - 6 : SHOOT_R, c.state == CP_CAM_TAKEN ? th->primary : th->onSurface, a);
    if (c.state == CP_CAM_TAKEN) fig_icon(f, FIG_ICON_CHECK, C, SHOOT_Y, FIG_ICON_SIZE_M, th->onPrimary, a);
    round_button(f, a, C - SIDE_X, c.front, K.down == B_FLIP);
    fig_icon(f, FIG_ICON_REFRESH, C - SIDE_X, SIDE_Y, FIG_ICON_SIZE_M, c.front ? th->onPrimary : th->onSurface, a);
    round_button(f, a, C + SIDE_X, K.wait > 0, K.down == B_TIMER);
    if (K.wait) {
        char n[8];
        snprintf(n, sizeof n, "%ds", WAITS[K.wait]);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, n, f, C + SIDE_X, SIDE_Y, th->onPrimary, a);
    } else fig_icon(f, FIG_ICON_TIMER, C + SIDE_X, SIDE_Y, FIG_ICON_SIZE_M, th->onSurface, a);
}
// what moves: the wait for its first picture, and the blink of the shutter
static bool waiting(const cp_cam_t *c) { return c->state == CP_CAM_OPENING || (seeing(c) && !c->px); }
static bool blink(void) { return K.was == CP_CAM_TAKEN && fig_now() - K.shotAt < FLASH_S; }
static void moving(const fig_xf_t *f, float a)
{
    cp_cam_t c;
    cp_cam(&c);
    if (waiting(&c)) fig_loading(f, a, C, 200, FIG_LOADING_M, false);
    else if (blink()) {
        float t = (float)((fig_now() - K.shotAt) / FLASH_S);
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), 224 * f->k, FIG_STROKE_RING * f->k, 0, 2 * FIG_PI, fig_theme()->onSurface, a * (1 - t));
    }
}
static bool box(int b[4])
{
    cp_cam_t c;
    cp_cam(&c);
    if (waiting(&c)) return fig_loading_box(C, 200, FIG_LOADING_M, b);
    if (!blink()) return false;
    b[0] = b[1] = 0; b[2] = FIG_REF_W; b[3] = FIG_REF_H;
    return true;
}

static int at(float x, float y)
{
    cp_cam_t c;
    cp_cam(&c);
    if (c.state != CP_CAM_READY && c.state != CP_CAM_TAKEN) return B_NONE;
    const float half = FIG_TARGET_MIN / 2.0f + 4;
    if (fabsf(x - (C - SIDE_X)) < half && fabsf(y - SIDE_Y) < half) return B_FLIP;
    if (fabsf(x - (C + SIDE_X)) < half && fabsf(y - SIDE_Y) < half) return B_TIMER;
    return fabsf(x - C) < SHOOT_R + 18 && y > SHOOT_Y - SHOOT_R - 20 ? B_SHOOT : B_NONE;
}
static void press(float x, float y, bool d) { K.down = d ? (int8_t)at(x, y) : B_NONE; }
static void tap(float x, float y)
{
    int b = at(x, y);
    if (b == B_SHOOT) shoot();
    else if (b == B_FLIP) { fig_sfx(FIG_SFX_CLICK); cp_cam_cmd(CP_CAM_FLIP, 0); }
    else if (b == B_TIMER) { fig_sfx(FIG_SFX_CLICK); K.wait = (int8_t)((K.wait + 1) % 3); }
}
static const char *edge(int *icon, bool *tonal)
{
    (void)icon;
    cp_cam_t c;
    cp_cam(&c);
    *tonal = false;
    return c.state == CP_CAM_FAILED || c.state == CP_CAM_TOUCH || c.state == CP_CAM_OFF ? "Try again" : NULL;
}
static const fig_screen_t MAIN = { .name = "camera", .app = &CAMERA_APP, .enter = enter, .step = step, .draw = draw, .draw_moving = moving, .moving_box = box,
                                   .press = press, .tap = tap, .edge_action = edge, .edge_tap = start };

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

const fig_app_t CAMERA_APP = { .id = "camera", .name = "Camera", .icon = FIG_ICON_CENTER_FOCUS, .draw_icon = draw_icon, .seed = 0xFFB0CF,
                               .on_open = on_open, .on_frame = on_frame, .on_lock = stop };
