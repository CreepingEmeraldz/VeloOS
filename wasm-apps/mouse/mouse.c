// The watch as a computer's mouse, an app of the Store (not in the firmware). The user picks one of two ways in its menu: Touchpad, a
// finger moves the pointer; Tilt, the wrist does, as a joystick: the further it leans from where it was centred, the faster. The crown
// scrolls. The phone is the Bluetooth mouse the computer sees (fig_mouse_*), so nothing is installed on it. Tilt reads the
// accelerometer (the one Level has).
//   a tap: a click. A tap and the finger down again, or held still: it drags until it is lifted. The button below: the right click.
#include "../util.h"

FIG_APP("mouse", "Mouse", "9BC2E5", "target");
FIG_ICON("mouse.icon");

#define TAP_S 0.22
#define AGAIN_S 0.26                     // after a tap: the finger down again drags
#define HOLD_S 0.45
#define SLOP 9.0f
#define EVERY_S 0.024                    // a message, at most so often (the link takes some forty a second)
enum { TOUCH, TILT };
static const float SPEEDS[] = { 0.6f, 1, 1.6f };
static const char *const SPEED[] = { "Slow", "Normal", "Fast" };

static int mode, speed = 1, state, nlen, edged = -1;
static char pc[40];
static int on, moved, tapped;            // the finger
static float fx, fy, sx, sy, dx, dy;     // dx, dy: not sent yet
static double at, upAt, sentAt, lastT, lookAt;
static int wheel, buttons, told, queue[6], nq;
static spring_t dot;
static int sensing, centred;
static float p0, r0, vx, vy;

static int ready(void) { return state == FIG_MOUSE_ON; }
static void click(int b) { if (nq <= 4) { queue[nq++] = b; queue[nq++] = 0; fig_vibrate(18, 0.5f); } }
static void drop(void) { nq--; for (int i = 0; i < nq; i++) queue[i] = queue[i + 1]; }
static int lim(float v, int m) { return v > m ? m : v < -m ? -m : (int)v; }
static void send(void)
{
    const double t = fig_now();
    if (!ready() || t - sentAt < EVERY_S) return;
    const int b = nq ? queue[0] : buttons, x = lim(dx, 127), y = lim(dy, 127), w = lim(wheel, 20);
    if (!x && !y && !w && b == told) { if (nq) drop(); return; }
    if (fig_mouse_move(x, y, b, w) != FIG_OK) return;            // (the link is busy: it goes with the next)
    dx -= x; dy -= y; wheel -= w; told = b; sentAt = t;
    if (nq) drop();
}
static void look(void)
{
    const int r = fig_mouse_state(pc, sizeof pc);
    state = r < 0 ? r : r & 255; nlen = r < 0 ? 0 : r >> 8;
    if (r == FIG_ERR_NOT_FOUND || (r >= 0 && state == FIG_MOUSE_ASKS && fig_now() - lookAt > 3)) { lookAt = fig_now(); fig_mouse_open(1); }
    const int e = ready() ? 1 : state == FIG_ERR_BUSY ? 2 : 0;
    if (e != edged) { edged = e; if (e == 1) fig_edge_button(FIG_S("Right click"), 0); else if (e) fig_edge_button(FIG_S("Allow"), 0); else fig_edge_button("", 0, 0); }
}
static void bar(void) { if (mode == TILT) fig_top_bar(FIG_S("Tilt"), 0, 0); else fig_top_bar(FIG_S("Touchpad"), 0, 0); }

FIG_EXPORT(enter) void enter(void)
{
    mode = load_int("mode", TOUCH, 0, 1); speed = load_int("speed", 1, 0, 2);
    on = moved = tapped = nq = buttons = told = wheel = sensing = centred = 0; dx = dy = vx = vy = 0; edged = -1;
    fig_swipe_content(1);
    bar();
    lookAt = fig_now();
    fig_mouse_open(1);
    look();
}
static void tilt(float dt)
{
    const int want = mode == TILT && ready();
    float a[3];
    if (want != sensing) { sensing = want; centred = 0; vx = vy = 0; if (want) fig_imu_start(30); else fig_imu_stop(); }
    if (!want || fig_imu_get(a, sizeof a) != 1) return;
    const float p = atan2f(a[1], sqrtf(a[0] * a[0] + a[2] * a[2])) * 57.29578f, r = atan2f(a[0], sqrtf(a[1] * a[1] + a[2] * a[2])) * 57.29578f;
    if (!centred) { p0 = p; r0 = r; centred = 1; }
    float to[2] = { r0 - r, p - p0 };                            // (the right side down: right. The far side down: up)
    for (int i = 0; i < 2; i++) {
        const float m = fabsf(to[i]), d = (m > 35 ? 35 : m) - 3;  // within 3° it stands still
        to[i] = d <= 0 ? 0 : copysignf((d * 14 + d * d * 1.1f) * SPEEDS[speed], to[i]);
    }
    const float k = dt / (dt + 0.09f);
    vx += (to[0] - vx) * k; vy += (to[1] - vy) * k;
    if (vx * vx + vy * vy > 16) { dx += vx * dt; dy += vy * dt; }
}
FIG_EXPORT(step) void step(float dt)
{
    spring(&dot, dt, 1400, 0.9f);
    look();
    tilt(dt);
    if (on && (!moved || mode == TILT) && !buttons && fig_now() - at > HOLD_S) { buttons = 1; fig_vibrate(30, 0.7f); }
    fig_keep_on(on || (ready() && fig_now() - sentAt < 60));
    send();
}
FIG_EXPORT(touch) void touch(int down, float x, float y)
{
    const double t = fig_now();
    if (!ready()) { on = 0; dot.to = 0; return; }
    if (down > 0 && !on) {
        on = 1; moved = 0; at = lastT = t; fx = sx = x; fy = sy = y;
        if (tapped && t - upAt < AGAIN_S) buttons = 1;
        tapped = 0; dot.to = 1;
        return;
    }
    if (down > 0) {
        const float mx = x - fx, my = y - fy, d = sqrtf(mx * mx + my * my);
        float el = (float)(t - lastT);
        if (el < 0.004f) el = 0.004f;
        if (!moved && (x - sx) * (x - sx) + (y - sy) * (y - sy) <= SLOP * SLOP) return;
        if (moved && mode == TOUCH) {
            const float v = d / el / 420, k = (1.1f + (v > 3.2f ? 3.2f : v)) * SPEEDS[speed];     // (slow: to the px. Fast: across the screen)
            dx += mx * k; dy += my * k;
        }
        moved = 1; fx = x; fy = y; lastT = t;
        return;
    }
    if (!on) return;
    on = 0; dot.to = 0;
    if (buttons) buttons = 0;
    else if (!down && (!moved || mode == TILT) && t - at < TAP_S) { click(1); tapped = 1; upAt = t; }
}
FIG_EXPORT(edge_tap) void edge_tap(void) { if (ready()) click(2); else fig_mouse_open(1); }
FIG_EXPORT(rotary) int rotary(int detents) { if (!ready()) return 0; wheel -= detents; return 1; }

// ----- its menu: which way, how fast -----
FIG_EXPORT(menu_count) int menu_count(int m) { return m ? 3 : mode == TILT ? 4 : 3; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    if (m) { fig_menu_row(SPEED[i], LEN(SPEED[i]), "", 0, 0); return FIG_ROW_CHOICE | (i == speed ? FIG_ROW_ON : 0); }
    if (i == TOUCH) { fig_menu_row(FIG_S("Touchpad"), FIG_S("Your finger moves it"), 0); return FIG_ROW_CHOICE | (mode == TOUCH ? FIG_ROW_ON : 0); }
    if (i == TILT) { fig_menu_row(FIG_S("Tilt"), FIG_S("Your wrist moves it"), 0); return FIG_ROW_CHOICE | (mode == TILT ? FIG_ROW_ON : 0); }
    if (i == 2) { fig_menu_row(FIG_S("Speed"), SPEED[speed], LEN(SPEED[speed]), 0); return FIG_ROW_OPENS(1) | FIG_ROW_APART; }
    fig_menu_row(FIG_S("Center"), FIG_S("As you hold it now"), 0);
    return FIG_ROW_ACTION;
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    if (m) { speed = i; save_int("speed", i); return; }
    if (i <= TILT) { mode = i; save_int("mode", i); bar(); }
    centred = 0;
}

static void words(int icon, const char *t, int tn, const char *s, int n)
{
    fig_fill_circle(233, 138, 38, FIG_C_SURFACE_CONTAINER_HIGH, 1);
    fig_icon(icon, 233, 138, 48, FIG_C_PRIMARY, 1);
    fig_text(FIG_T_TITLE_MEDIUM, t, tn, 233, 210, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_text_box(FIG_T_BODY_MEDIUM, s, n, 58, 238, 350, 5, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
}
#define W(icon, t, s) words(icon, FIG_S(t), FIG_S(s))
FIG_EXPORT(draw) void draw(void)
{
    const char *n = nlen ? pc : "Computer";
    const int l = nlen ? nlen : 8;
    switch (state) {
    case FIG_ERR_BUSY: W(FIG_I_LOCK, "Mouse", "It moves the pointer of a computer you pair with your phone"); return;
    case FIG_ERR_DENIED: W(FIG_I_LOCK, "Not allowed", "Turn on Computer's mouse for it in Settings, Apps"); return;
    case FIG_ERR_OFFLINE: W(FIG_I_INFO, "No phone", "Your phone is the mouse the computer sees. Open VeloOS on it"); return;
    case FIG_MOUSE_CANT: W(FIG_I_INFO, "This phone can't", "Its Bluetooth has no mouse in it. Android 9 or newer, and some makers leave it out"); return;
    case FIG_MOUSE_OFF: W(FIG_I_INFO, "Bluetooth is off", "Turn it on, on the phone, and let VeloOS use devices near it"); return;
    case FIG_MOUSE_WAITS: W(FIG_I_ADD, "Pair a computer", "Add your phone in the computer's Bluetooth. Paired already? Remove it there, then add it again"); return;
    case FIG_MOUSE_GOING: words(FIG_I_TIMELAPSE, n, l, FIG_S("Connecting")); return;
    case FIG_MOUSE_ON: break;
    default: W(FIG_I_TIMELAPSE, "Mouse", "Asking your phone"); return;
    }
    fig_text_box(FIG_T_TITLE_MEDIUM, n, l, 83, 104, 300, 1, FIG_ALIGN_CENTER, FIG_C_PRIMARY, 1);
    if (mode == TILT) fig_text_box(FIG_T_LABEL_SMALL, FIG_S("Tilt to move\nTap to click\nHold to drag"), 53, 186, 360, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 0.7f);
    else fig_text_box(FIG_T_LABEL_SMALL, FIG_S("Tap to click\nHold to drag\nCrown to scroll"), 53, 186, 360, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 0.7f);
    if (dot.v > 0.02f) fig_fill_circle(fx, fy, 30 * dot.v, buttons ? FIG_C_TERTIARY : FIG_C_PRIMARY, 0.85f * (dot.v > 1 ? 1 : dot.v));
}
