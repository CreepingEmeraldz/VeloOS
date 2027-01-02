// figOS's board on the Watch Pro 2: the panel is view 16's surface, touch, crown and the button come as events from
// the stock bridge (firmware/shell), time and battery from the stock. What the watch lacks (LEDs, speaker, mics, a second button) reads
// as absent. The phone's Bluetooth link and its notifications come from the stock as well.
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include <string.h>
#include <time.h>

#include "audio.h"
#include "board.h"
#include "companion.h"
#include "console.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "fig_clock.h"
#include "fig_console.h"
#include "fig_wasm.h"
#include "fig_gfx.h"
#include "fig_notify.h"
#include "phone_apps.h"
#include "phone_names.h"
#include "fig_store_int.h"
#include "gpu_draw.h"
#include "figos.h"
#include "freertos/task.h"
#include "gfx.h"
#include "mic.h"
#include "pm.h"
#include "secret.h"
#include "settings.h"
#include "voice_clip.h"
#include "fig_version.h"
#include "store.h"
#include "wp2.h"
#include "wp2_platform.h"
#include "text.h"

// ----- the CPU clock: the stock's DVFS keeps the core at 94 MHz on the face (level 30); figOS draws on the CPU, so it
// takes the top level, 60 (187 MHz on the watch, 128 in the emulator), once and never gives it back. Each step down
// retimes the PSRAM (clock, delay chain, 0x38000000) while the CPU runs from it, and on the watch one now and then goes
// wrong: figOS gave the level back after a second without a frame, three steps each time, and crashed there at random
// (pc 0x44C = 1100, the new voltage in mV; lr 0x38000061). With 60 held no one's request moves the clock.
// ponytail: costs battery with the screen off (deep sleep stops the clocks anyway); if it shows, give it back only there.
// While the stock has the levels locked the call does nothing and answers 0 as if it had: the next frame asks again.
#define DVFS_LOCKED (*(volatile const uint8_t *)0x380530FBu)
static void hold_clock(void)
{
    static bool held;
    if (held || DVFS_LOCKED) return;
    held = true;
    ((int (*)(int, const char *))0x10121D91)(60, "figos");   // soc_dvfs_set_level
}

volatile uint32_t wp2_pauses;   // PAUSEs seen (a stall that spans one isn't one: board.c stall_check)

// ----- input: the bridge's events turned into the state figOS polls once a frame -----
static struct {
    // what the finger did, one entry a frame (board_touch), moves merged into one: a lift and the next touch within one
    // slow frame read as the finger jumping there, a scroll where a tap was
    struct { int16_t x, y; bool on, start; uint16_t ms; } q[16];
    int qn;
    bool on, cancel;                // what figOS saw last; a pause took the finger, its lift never comes
    int x0, y0;                     // the down point
    uint32_t t0; int far;           // when, and how far from it the finger went (px)
    bool drag;                      // the finger left TAP_ZONE: points pass as they come
    int knob, crown;                // detents for figOS; crown steps not yet a detent
    uint32_t button_until;          // the button press reads as held until then (the stock sends presses, not holds)
    uint32_t button_at; bool twice; // the last press not yet one of two; two came (board_top_twice)
    bool paused;
} in;

#define BUTTON_HOLD_MS 120
#define BUTTON_TWICE_MS 340     // (the stock tells a press as the crown comes up; os.c acts on one press after 300 ms)
#define KNOB_DIV 3
// ponytail: the CST820 drifts 10-20 px under a resting finger and on lift; figOS's slop is 16 px, so a tap read as a
// small scroll. Till the finger leaves this zone figOS sees the down point. A drag starts with a TAP_ZONE jump.
#define TAP_ZONE 24

static bool finger(void) { return in.qn ? in.q[in.qn - 1].on : in.on; }   // down, as the stock last said
static uint16_t touch_ms;       // when the event being read happened (wp2_millis' low half)
static void touch_push(bool on, bool start, int x, int y)
{
    if (on && !start && in.qn && in.q[in.qn - 1].on && !in.q[in.qn - 1].start) in.qn--;
    if (in.qn == 16) memmove(in.q, in.q + 1, sizeof in.q[0] * --in.qn);
    in.q[in.qn].x = (int16_t)x; in.q[in.qn].y = (int16_t)y; in.q[in.qn].on = on; in.q[in.qn].ms = touch_ms; in.q[in.qn++].start = start;
}
// the last touches, ms down / px away (Diagnostics): what TAP_ZONE is tuned by
static struct { uint16_t ms, px; } touches[6];
static void touch_at(int x, int y)
{
    int dx = x - in.x0, dy = y - in.y0;
    int d = (int)sqrtf((float)(dx * dx + dy * dy));
    if (d > in.far) in.far = d;
    if (d > TAP_ZONE) in.drag = true;
    if (in.drag) touch_push(true, false, x, y);
}

// `drag X0 Y0 X1 Y1 MS`: a finger of the console's, for a measurement with nobody at the watch
static struct { int x0, y0, x1, y1; uint32_t t0, ms; bool on; } dragging;
static void drag_cmd(const char *a, const char *rest)
{
    int v[5];
    if (!a || !rest || sscanf(rest, "%d %d %d %d", v + 1, v + 2, v + 3, v + 4) != 4 || v[4] < 1 || finger()) { printf("@ERR drag X0 Y0 X1 Y1 MS\n"); return; }
    dragging = (typeof(dragging)){ in.x0 = atoi(a), in.y0 = v[1], v[2], v[3], wp2_millis(), (uint32_t)v[4], true };
    in.drag = false; in.far = 0;
    touch_ms = (uint16_t)dragging.t0;
    touch_push(true, true, in.x0, in.y0);
}
static void drag_step(void)
{
    if (!dragging.on) return;
    uint32_t now = wp2_millis(), t = now - dragging.t0;
    int k = t < dragging.ms ? (int)t : (int)dragging.ms, n = (int)dragging.ms;
    touch_ms = (uint16_t)(dragging.t0 + k);
    touch_at(dragging.x0 + (dragging.x1 - dragging.x0) * k / n, dragging.y0 + (dragging.y1 - dragging.y0) * k / n);
    if (t >= dragging.ms) { dragging.on = false; touch_push(false, false, 0, 0); }
}

// ----- the phone: its notifications as figOS's own, from the stock's message list (ANCS or the phone app fill it).
// The stock opens no popup for them in the figOS firmware (firmware.toml no_message_popup): figOS wakes the screen and
// buzzes itself, not under the stock's do-not-disturb. Never logged: notification contents are personal data -----
#define NOTE_POLL_MS 250
#define SLEEP_POLL_MS 2000 // the screen off or on the always-on face: few wakeups, a notification up to 2 s later
#define SHOCK_POLL_MS 160  // watching for a fall: the accelerometer's batches are 200 ms each
#define PIC_POLL_MS 4      // a picture's parts are coming: the phone waits for its answer to three before it sends three more
#define LINK_POLL_MS 20    // the phone sending (an answer, the queue, an install): the stub's inbox holds 4 messages
#define AUDIO_POLL_MS 10   // while sound plays or the mic records: the shell's rings hold ~190 ms and ~250 ms
#define WAKE_MS 5000
#define HEALTH 0x29                 // the stock's own health reminders: their popup stays the stock's
// s cut to under n bytes at a character's start, a sequence the stock cut short dropped too: figOS shows a broken one
// as U+FFFD (Cyrillic is 2 bytes a letter, emoji 4)
static void utf8_cut(char *s, size_t n)
{
    size_t k = strlen(s);
    if (k >= n) k = n - 1;
    size_t i = k;
    while (i > 0 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) i--;         // back over continuation bytes
    if (i > 0 && (uint8_t)s[i - 1] >= 0xC0) {                         // a lead byte: is its sequence whole?
        uint8_t c = (uint8_t)s[i - 1];
        size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        if (k - (i - 1) < need) k = i - 1;
    }
    s[k] = 0;
}

// The app a message came from. One the stock doesn't know (type 0xFF) carries its bundle id at its end, e[3] bytes up to
// e[251] (firmware/stub message()): it gets that app's name, with the bell. The notifications keep the pointer.
static const fig_app_t *note_app(const uint8_t *e)
{
    const fig_app_t *app = phone_app(e[1]);
    char id[64], name[24];
    if (e[1] != 0xFF || !e[3] || e[3] >= sizeof id) return app;
    memcpy(id, e + 251 - e[3], e[3]);
    id[e[3]] = 0;
    phone_name(id, name, sizeof name);
    return phone_named(app, name);
}

static void post(uint8_t *e, bool live)
{
    e[0x43] = e[251] = 0;
    char *title = (char *)e + 8, *text = (char *)e + 0x44;
    utf8_cut(title, 0x3C);
    utf8_cut(text, 184);
    const fig_app_t *app = e[0] ? note_app(e) : NULL;   // (a goal's, goal_note: the watch's own)
    if (!title[0]) snprintf(title, 0x3C, "%s", app ? app->name : "Notification");
    if (live) { extern void fig__wake_now(void); fig__wake_now(); fig_notify(app, title, text, NULL, NULL); }   // (figOS's own screen-off too)
    else fig_note_keep(app, title, text, (time_t)(e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24));   // (UTC seconds)
}

// A daily goal met: the stock's goal check (0x100C9BD4) opens no popup in this firmware (pack.py GOAL_POPUPS); it
// still sets the goal's byte in 0x38048D0E ([0] steps, [2] calories, [3] the third goal, [4] stand hours: 1 once met
// today) and fills 0x38019D54 (u8 kind, u32 goal at +4, u32 value at +8). A byte gone 0 → 1 becomes an entry for
// notes_poll, as a phone message is; the first look only notes them.
static bool goal_note(uint8_t *e)
{
    static const char *const WHAT[5] = { "%u steps", NULL, "%u kcal", "Activity goal: %u", "Stood %u hours" };
    static uint8_t was[5];
    static bool started;
    const volatile uint8_t *f = (const volatile uint8_t *)0x38048D0E;
    int hit = -1;
    for (int i = 0; i < 5; i++) {
        if (WHAT[i] && f[i] && !was[i] && started) hit = i;
        was[i] = f[i];
    }
    started = true;
    if (hit < 0) return false;
    uint32_t goal;
    memcpy(&goal, (const void *)(0x38019D54 + 4), 4);
    memset(e, 0, 252);
    int64_t now = wp2_unix_time();
    memcpy(e + 4, &now, 4);
    snprintf((char *)e + 8, 0x3C, "Goal reached");
    snprintf((char *)e + 0x44, 120, WHAT[hit], (unsigned)goal);
    return true;
}

// The stock drops an app's notifications unless its type's bit is set in this mask (user block 0 + 0xA24: Nothing X's
// switches; the default is only the apps the stock doesn't know). figOS shows every app's: what the phone sends is chosen
// on the phone. Set at each poll: the phone app writes the mask whole when it connects.
static void filter_open(void)
{
    volatile uint8_t *mask = (volatile uint8_t *)0x3800821C;
    for (int i = 0; i < 32; i++) if (mask[i] != 0xFF) mask[i] = 0xFF;
}

// For LINK_AWAKE_MS after a message from the phone the link is polled fast, and figOS paused still runs its tasks (link_poll)
static uint32_t link_until;
static bool link_awake(void) { return (int32_t)(link_until - wp2_millis()) > 0; }
static bool audio_busy(void);
static uint32_t woke;                                   // notes_poll: when the wake lock was taken (| 1), 0: none held
// the screen off or showing the always-on face, and nothing under way that needs figOS sooner
static bool shock_on(void);
static int32_t shock_step(void);
static void shock_poll(void);
static bool asleep_now(void) { return (in.paused || wp2_ambient()) && !woke && !link_awake() && !audio_busy(); }

// The companion's own (R1K, core/companion.c) need no app of the maker's on the phone. They wake the panel as the stock's do.
bool board_notes(void) { return true; }
#define WAKE_LOCK() ((void (*)(uint32_t))0x101B59A9)(0x105)

// On the charger with the panel dark: the stock's own charging view opens no more (pack.py CHARGE_POPUPS), figOS's motion
// does (sys/charge.c), and it needs the panel on
static bool plugged_now(void)
{
    static int8_t was = -1;
    bool usb = false, chg = false;
    int pct = wp2_battery(&usb, &chg);
    if (pct < 0) return false;
    bool on = usb || chg, came = on && was == 0;
    was = on;
    return came;
}

// true when it posted a card (the frame loop should draw it)
static bool notes_poll(void)
{
    static uint32_t at;
    static bool started, pending, asked;
    cp_note_t phone;
    static uint8_t e[252];
    // the lock goes once the card is up, or after WAKE_MS whatever happened (a stock view on top): never held for good
    // From the AOD figOS isn't paused: it waits for the wake as well (late-resume clears the AOD flag). Posted before
    // it, the lock went at once and the buzz went to a motor the sleeping system didn't run.
    bool awake = !in.paused && !wp2_ambient();
    if (woke && (awake || wp2_millis() - woke > WAKE_MS)) { woke = 0; ((void (*)(uint32_t))0x100C1859)(0x105); }
    if (pending && !in.paused && (awake || !woke)) { pending = false; post(e, true); return true; }   // the card
    if (!pending && cp_note_next(&phone)) {
        extern bool fig__dnd_now(void);
        if (!phone.silent && !fig__dnd_now()) {
            if (!asked) { asked = true; WAKE_LOCK(); woke = wp2_millis() | 1; }
            if (in.paused || (!awake && woke)) return false;   // (the wake is on its way; past WAKE_MS it's shown as figOS runs)
        }
        asked = false;
        fig_note_phone(&phone, true);
        cp_note_done();
        return true;
    }
    const bool slow = asleep_now();
    if (wp2_millis() - at < (slow ? SLEEP_POLL_MS - 50 : NOTE_POLL_MS)) return false;
    at = wp2_millis();
    if (plugged_now() && !awake && !woke) { WAKE_LOCK(); woke = wp2_millis() | 1; }
    filter_open();
    if (!started) {                                     // what came before figOS: in the list, oldest first, quietly
        started = true;
        for (int r = 10; r >= 1; r--) if (wp2_message(r, e) && e[1] != HEALTH) post(e, false);
    }
    bool got = !pending && wp2_note(e);
    if (!pending && !got && slow) { wp2_sleep(20); got = wp2_note(e); }   // (it wants the same bytes twice: not a second later)
    if (pending || !((got && e[1] != HEALTH) || goal_note(e))) return false;
    if (e[0]) {                                         // the companion has brought it already: not twice
        char title[0x3C], text[184];
        memcpy(title, e + 8, sizeof title); memcpy(text, e + 0x44, sizeof text);
        title[sizeof title - 1] = text[sizeof text - 1] = 0;
        if (fig_note_twin(title, text)) return false;
    }
    extern bool fig__dnd_now(void);
    if (fig__dnd_now()) { post(e, false); return false; }
    // the panel on: a full wake lock under the message box's id 0x105 (0x101B59A8, as wp2_keep_screen_on;
    // its release 0x100C1858 restarts the auto-sleep time), the stock's late-resume then RESUMEs figOS
    WAKE_LOCK();
    woke = wp2_millis() | 1;
    pending = true;                                     // posted once figOS runs again (now, or at the wake's RESUME)
    return notes_poll();
}
// Nothing X (the stock's link flag) or FMC Companion; the music goes over the stock's own protocol and needs the first
bool board_phone_link(void) { return !wp2_bt_off() && (wp2_phone_link() || wp2_host_link()); }
int board_phone_rpc(const void *msg, int n)
{
    int r = wp2_link_send(msg, (uint32_t)n);
    return r == 0 ? FIG_OK : r == -11 ? FIG_ERR_BUSY : FIG_ERR_OFFLINE;   // (-107: no host listens)
}
bool board_companion_link(void) { return wp2_host_link(); }

// ----- R1H, the watch's telemetry: docs/r1-extensions.md. The rest of the companion's messages are core/companion.c's -----
static void r1_send_telemetry(void)
{
    bool chg = false, usb = false;
    int bat = board_battery(&usb, &chg);
    if (bat < 0) bat = 0;
    if (bat > 100) bat = 100;

    fig_health_day_t d;
    fig_sleep_t sl;
    memset(&d, 0, sizeof d);
    memset(&sl, 0, sizeof sl);
    board_health(&d, &sl);
    uint32_t steps = d.steps > 0 ? (uint32_t)d.steps : 0;
    uint16_t kcal = d.kcal > 0 ? (uint16_t)(d.kcal > 65535 ? 65535 : d.kcal) : 0;
    bool worn = false;
    int hr = board_hr_read(&worn);
    if (hr <= 0 && d.hr_last > 0) hr = d.hr_last;
    if (hr < 0) hr = 0;
    if (hr > 255) hr = 255;

    uint8_t p10[12] = { 'R', '1', 'H', 0x10, (uint8_t)bat, (uint8_t)(chg ? 1 : 0),
                        (uint8_t)(steps & 0xFF), (uint8_t)((steps >> 8) & 0xFF),
                        (uint8_t)((steps >> 16) & 0xFF), (uint8_t)((steps >> 24) & 0xFF),
                        (uint8_t)(kcal & 0xFF), (uint8_t)((kcal >> 8) & 0xFF) };
    cp_send(p10, (int)sizeof p10);

    uint32_t by_k[4] = { 0, 0, 0, 0 }, sum_s = 0;
    if (sl.valid) {
        int ns = sl.n < FIG_SLEEP_STAGES ? sl.n : FIG_SLEEP_STAGES;
        for (int i = 0; i < ns; i++) {
            uint32_t sec = sl.stage[i].seconds <= 86400u ? sl.stage[i].seconds : 0;
            by_k[sl.stage[i].kind & 3] += sec;
            sum_s += sec;
        }
    }
    uint32_t asleep_s = by_k[1] + by_k[2] + by_k[3];
    uint8_t eff = sum_s > 0 ? (uint8_t)((asleep_s * 100u + sum_s / 2) / sum_s) : 0;
    uint16_t am = (uint16_t)(asleep_s / 60u);
    uint16_t dm = (uint16_t)(by_k[3] / 60u), lm = (uint16_t)(by_k[2] / 60u);
    uint16_t rm = (uint16_t)(by_k[1] / 60u), wm = (uint16_t)(by_k[0] / 60u);
    uint8_t p11[15] = { 'R', '1', 'H', 0x11,
                        (uint8_t)(am & 0xFF), (uint8_t)((am >> 8) & 0xFF), eff,
                        (uint8_t)(dm & 0xFF), (uint8_t)((dm >> 8) & 0xFF),
                        (uint8_t)(lm & 0xFF), (uint8_t)((lm >> 8) & 0xFF),
                        (uint8_t)(rm & 0xFF), (uint8_t)((rm >> 8) & 0xFF),
                        (uint8_t)(wm & 0xFF), (uint8_t)((wm >> 8) & 0xFF) };
    cp_send(p11, (int)sizeof p11);

    board_mem_stats_t ms = { 0 };
    board_mem_stats(&ms);
    board_nand_info_t ni = { 0 };
    board_nand_scan(&ni);
    uint8_t wcnt = (uint8_t)fig__wasm_count();
    uint8_t leg = ni.legacy_count > 255 ? 255 : (uint8_t)ni.legacy_count;
    uint16_t hf = (uint16_t)(ms.free_kb > 65535 ? 65535 : ms.free_kb);
    uint16_t ht = (uint16_t)(ms.total_kb > 65535 ? 65535 : ms.total_kb);
    uint16_t nf = (uint16_t)(ni.free_kb > 65535 ? 65535 : ni.free_kb);
    uint16_t nt = (uint16_t)(ni.total_kb > 65535 ? 65535 : ni.total_kb);
    const uint32_t fw = FIG_FW_BUILD;                    // which firmware this is: the phone looks for a newer one
    uint8_t p12[19] = { 'R', '1', 'H', 0x12,
                        (uint8_t)(hf & 0xFF), (uint8_t)((hf >> 8) & 0xFF),
                        (uint8_t)(ht & 0xFF), (uint8_t)((ht >> 8) & 0xFF),
                        (uint8_t)(nf & 0xFF), (uint8_t)((nf >> 8) & 0xFF),
                        (uint8_t)(nt & 0xFF), (uint8_t)((nt >> 8) & 0xFF),
                        leg, wcnt, (uint8_t)hr,
                        (uint8_t)fw, (uint8_t)(fw >> 8), (uint8_t)(fw >> 16), (uint8_t)(fw >> 24) };
    cp_send(p12, (int)sizeof p12);
}

// ----- a call from the watch: the stock firmware's own way (1.0.0.73), Bluetooth hands-free to the phone. Its dialler
// first asks these in this order; the call's screen, its microphone and its speaker are the stock's too -----
#define WP2_HFP_JOINED  0x101D5DABu       // int (void): the hands-free link to the phone is up
#define WP2_CALL_NAME   0x100E4D71u       // void (const char *name, int len, int): what its call screen shows
#define WP2_CALL_DIAL   0x101D0B15u       // int (const char *number): 0 it dials, -1 it can't now
int board_call(const char *number, const char *name)
{
    static char num[24], who[22];         // (the stock's task reads the number after this returns)
    if (!number || !number[0] || strlen(number) >= sizeof num) return FIG_ERR_ARG;
    if (!((int (*)(void))WP2_HFP_JOINED)()) return FIG_ERR_OFFLINE;
    snprintf(num, sizeof num, "%s", number);
    int n = 0;                            // its name, at a whole character
    for (const char *p = name && name[0] ? name : num; *p; ) {
        int k = 1;
        while (((uint8_t)p[k] & 0xC0) == 0x80) k++;
        if (n + k > (int)sizeof who - 1) break;
        memcpy(who + n, p, (size_t)k);
        n += k; p += k;
    }
    who[n] = 0;
    ((void (*)(const char *, int, int))WP2_CALL_NAME)(who, n, 0);
    return ((int (*)(const char *))WP2_CALL_DIAL)(num) == 0 ? FIG_OK : FIG_ERR_BUSY;
}

static uint32_t le32(const uint8_t *p);
// ----- Safe /NAND:/wp2apps/ legacy storage inspector & cleanup (0 B .bss) -----
// Verified JX402 1.0.0.73 stock FS entry points (cmf-watch-sdk fw/wp2-core/src/stock.rs).
#define WP2_FS_FIND_MOUNT 0x10106FA1u
#define WP2_FS_STATVFS    0x101BF769u
#define WP2_FS_OPENDIR    0x10107D09u
#define WP2_FS_READDIR    0x10107E09u
#define WP2_FS_CLOSEDIR   0x10107AE9u
#define WP2_DIRENT_BYTES  264
#define WP2_LEGACY_MAX    32

static bool wp2_nand_is_protected(const char *name)
{
    if (!name || !name[0]) return true;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return true;
    for (const char *p = name; *p; p++) {
        if (*p == '/' || *p == '\\') return true;
    }
    static const char *const KEEP[] = {
        "S.pkg", "S.dat", "FSTORE.bin", "FREC.bin", "W.pkg", "M.pkg", "M.new",
    };
    for (size_t i = 0; i < sizeof KEEP / sizeof KEEP[0]; i++) {
        if (!strcasecmp(name, KEEP[i])) return true;
    }
    return false;
}

static bool nand_read(board_nand_info_t *out)
{
    memset(out, 0, sizeof *out);

    uint32_t mp = 0;
    int (*fs_find_mount)(uint32_t *, const char *, size_t *) = (void *)(uintptr_t)WP2_FS_FIND_MOUNT;
    if (fs_find_mount(&mp, "/NAND:", NULL) == 0 && mp >= 0x38000000u && mp < 0x38800000u) {
        uint32_t sv[4] = { 0 };
        int (*fs_statvfs)(uint32_t, const char *, uint32_t *) = (void *)(uintptr_t)WP2_FS_STATVFS;
        if (fs_statvfs(mp, "/NAND:", sv) == 0 && sv[1] > 0 && sv[3] <= sv[2]) {
            out->total_kb = (uint32_t)(((uint64_t)sv[1] * sv[2]) / 1024u);
            out->free_kb = (uint32_t)(((uint64_t)sv[1] * sv[3]) / 1024u);
        }
    }

    int (*fs_opendir)(uint32_t *, const char *) = (void *)(uintptr_t)WP2_FS_OPENDIR;
    int (*fs_readdir)(uint32_t *, uint32_t *) = (void *)(uintptr_t)WP2_FS_READDIR;
    int (*fs_closedir)(uint32_t *) = (void *)(uintptr_t)WP2_FS_CLOSEDIR;

    uint32_t dir[4] = { 0 };
    if (fs_opendir(dir, "/NAND:/wp2apps") < 0) return out->total_kb > 0;

    uint32_t *entry = heap_caps_calloc(1, WP2_DIRENT_BYTES, MALLOC_CAP_SPIRAM);
    if (!entry) { fs_closedir(dir); return out->total_kb > 0; }

    uint64_t legacy_bytes = 0;
    for (int iter = 0; iter < 128; iter++) {
        memset(entry, 0, WP2_DIRENT_BYTES);
        int rc = fs_readdir(dir, entry);
        const uint8_t *raw = (const uint8_t *)entry;
        if (rc < 0 || raw[1] == 0) break;
        if (raw[0] != 0) continue;   // regular files only
        char name[96];
        snprintf(name, sizeof name, "%.95s", (const char *)(raw + 1));
        if (wp2_nand_is_protected(name)) continue;
        uint32_t sz = le32(raw + 0x104);
        out->legacy_count++;
        legacy_bytes += sz;
    }
    fs_closedir(dir);
    heap_caps_free(entry);
    out->legacy_kb = (uint32_t)((legacy_bytes + 1023u) / 1024u);
    return true;
}

/// The last answer, for half an hour: reading the file system takes a tenth of a second and more, which the pages that show it
/// stood still for as they opened. (VeloOS's own files there never change their size.)
static int64_t nandAt;
bool board_nand_scan(board_nand_info_t *out)
{
    static board_nand_info_t last;
    static bool ok;
    if (!out) return false;
    const int64_t now = esp_timer_get_time();
    if (!nandAt || now - nandAt > 30 * 60 * 1000000ll) { ok = nand_read(&last); nandAt = now; }
    *out = last;
    return ok;
}
bool board_nand_tidies(void) { return true; }            // (sys/storage_ui.c: by itself, once a start)
int board_nand_clean_legacy(uint32_t *freed_kb)
{
    nandAt = 0;
    if (freed_kb) *freed_kb = 0;
    typedef struct { char name[64]; uint32_t size; } leg_t;
    leg_t *list = heap_caps_calloc(WP2_LEGACY_MAX, sizeof *list, MALLOC_CAP_SPIRAM);
    uint32_t *entry = heap_caps_calloc(1, WP2_DIRENT_BYTES, MALLOC_CAP_SPIRAM);
    if (!list || !entry) {
        heap_caps_free(list);
        heap_caps_free(entry);
        return -1;
    }

    int (*fs_opendir)(uint32_t *, const char *) = (void *)(uintptr_t)WP2_FS_OPENDIR;
    int (*fs_readdir)(uint32_t *, uint32_t *) = (void *)(uintptr_t)WP2_FS_READDIR;
    int (*fs_closedir)(uint32_t *) = (void *)(uintptr_t)WP2_FS_CLOSEDIR;

    uint32_t dir[4] = { 0 };
    if (fs_opendir(dir, "/NAND:/wp2apps") < 0) {
        heap_caps_free(list);
        heap_caps_free(entry);
        return 0;
    }

    int found = 0;
    for (int iter = 0; iter < 128 && found < WP2_LEGACY_MAX; iter++) {
        memset(entry, 0, WP2_DIRENT_BYTES);
        int rc = fs_readdir(dir, entry);
        const uint8_t *raw = (const uint8_t *)entry;
        if (rc < 0 || raw[1] == 0) break;
        if (raw[0] != 0) continue;   // regular files only
        char name[64];
        snprintf(name, sizeof name, "%.63s", (const char *)(raw + 1));
        if (wp2_nand_is_protected(name)) continue;
        snprintf(list[found].name, sizeof list[found].name, "%s", name);
        list[found].size = le32(raw + 0x104);
        found++;
    }
    fs_closedir(dir);   // close directory BEFORE unlinking any FAT entry

    int deleted = 0;
    uint64_t freed_bytes = 0;
    for (int i = 0; i < found; i++) {
        if (wp2_nand_is_protected(list[i].name)) continue;
        char path[96];
        snprintf(path, sizeof path, "/NAND:/wp2apps/%s", list[i].name);
        if (wp2_file_remove(path) == 0) {
            deleted++;
            freed_bytes += list[i].size;
        }
    }
    heap_caps_free(list);
    heap_caps_free(entry);
    if (freed_kb) *freed_kb = (uint32_t)((freed_bytes + 1023u) / 1024u);
    return deleted;
}

// ----- the console over BLE: each host message (MSG) is one line of figOS's console (fig_console_add's commands:
// `app begin SIZE CRC [VERSION]`, `app data OFFSET BASE64`, `app end`, `app remove ID`, `app list`), run on figOS's thread; the
// answers are the console's "@…" lines, sent back as EVENTs (syscalls.c _write). ponytail: a line is one message
// (128 bytes), no continuation -----
#define CMD_MAX 48                  // figOS and the watch's apps register ~35
static struct { const char *name; fig_console_fn fn; } cmds[CMD_MAX];
static int ncmds;
void fig_console_add(const char *name, fig_console_fn fn)
{
    for (int i = 0; i < ncmds; i++) if (!strcmp(cmds[i].name, name)) { cmds[i].fn = fn; return; }
    if (ncmds < CMD_MAX) { cmds[ncmds].name = name; cmds[ncmds].fn = fn; ncmds++; }
    else ESP_LOGW("console", "no room for %s", name);
}
// true when a line came (the frame loop should run: an install waits for it, fig__wasm_frame). For LINK_AWAKE_MS after
// a line, figOS paused (the screen off) still runs its tasks (wp2_input_poll): the console's request is done on the
// frame loop, which a paused wait never let run (the answer to `app list` with the screen off never came)
#define LINK_AWAKE_MS 2000
static void phone_time(const uint8_t *m);
static uint32_t pic_until;                                  // a part came just now
static bool link_poll(void)
{
    wp2_bt_tick();
    char line[129];
    bool any = false;
    int n;
    while ((n = wp2_link_recv(line, sizeof line - 1)) > 0) {
        line[n] = 0;
        // a part of a picture that isn't whole yet: no frame for it (one after every three parts took longer than the parts)
        if (n > 4 && !memcmp(line, "R1J\x10", 4) && cp_msg(line, n)) {
            const uint32_t t = wp2_millis();
            const bool more = cp_pic_arriving();
            link_until = t + LINK_AWAKE_MS; pic_until = more ? (t + 200) | 1 : 0;
            any |= !more;
            continue;
        }
        any = true;
        if (n >= 2 && line[0] == 'R' && line[1] == '1') {   // the phone's services answering an app: no console line
            if (n == 11 && line[2] == 'T') phone_time((const uint8_t *)line + 3);
            else if (n == 4 && line[2] == 'F') wp2_find_answer(line[3]);
            else if (n >= 4 && line[2] == 'H' && line[3] == 0x01) r1_send_telemetry();
            else if (!cp_msg(line, n)) fig__wasm_phone(line, n);
            link_until = wp2_millis() + LINK_AWAKE_MS;
            continue;
        }
        if (n >= 3 && line[0] == 'W' && line[1] == '1') { fig__wasm_phone(line, n); link_until = wp2_millis() + LINK_AWAKE_MS; continue; }      // an app's own, from its maker's on the phone
        char *cmd = strtok(line, " "), *a = strtok(NULL, " "), *b = strtok(NULL, "");
        int i = 0;
        for (; cmd && i < ncmds; i++) if (!strcmp(cmd, cmds[i].name)) { cmds[i].fn(a, b); break; }
        if (cmd && i == ncmds) printf("@ERR %s: no such command\n", cmd);
        fflush(stdout);
        link_until = wp2_millis() + LINK_AWAKE_MS;
    }
    return any;
}

// ----- a figOS app from the phone's store: the stub keeps its package (KIND_WASM: a WP2A header, then the module;
// cmf-watch-sdk docs/figos-apps.md) in W.pkg and says `pkg` on the console; the module is installed as the console's
// `app end` does (its @APP line goes to the host) and the file deleted. Looked for at the start too: one that came
// while figOS didn't run -----
#define PKG_PATH "/NAND:/wp2apps/W.pkg"
#define PKG_HEAD 64
static bool pkg_due = true;
static void pkg_cmd(const char *a, const char *rest) { (void)a; (void)rest; pkg_due = true; }

// ----- the console's sramtest and fps (firmware/wasm.py console …): is figOS's drawing slowed by its code being in
// PSRAM, fetched through the cache the frame also streams through? One blend loop, as a span fill does over a whole
// frame, timed from the image and from a copy in the UI thread's stack (firmware/shell/src/bench.rs) -----
struct bench { uint8_t *px; uint32_t n; uint32_t reps; };
#define BENCH_COPY 512                     // bytes of bench_blend copied: its code and literal pool (arm-none-eabi-nm -S)
// no calls out (it runs from a copy, where a bl would land elsewhere): no memset/memcpy made of its loops
__attribute__((noinline, used, section(".text.wp2bench"), optimize("no-tree-loop-distribute-patterns")))
static void bench_blend(const struct bench *b)
{
    for (uint32_t r = 0; r < b->reps; r++) {
        uint8_t *p = b->px, *e = b->px + b->n;
        uint32_t a = 96 + r, ia = 256 - a;
        for (; p < e; p += 3) {
            p[0] = (uint8_t)((p[0] * ia + 0xD9 * a) >> 8);
            p[1] = (uint8_t)((p[1] * ia + 0x77 * a) >> 8);
            p[2] = (uint8_t)((p[2] * ia + 0x57 * a) >> 8);
        }
    }
}
static void sramtest_cmd(const char *a, const char *rest)
{
    (void)rest;
    static struct bench b;
    b.reps = a && atoi(a) > 0 ? (uint32_t)atoi(a) : 4;
    b.n = FIG_W * FIG_H * 3;                                       // a whole frame: more than any cache holds
    b.px = heap_caps_malloc(b.n, MALLOC_CAP_SPIRAM);
    if (!b.px) { printf("@ERR sramtest: no memory for a frame\n"); return; }
    memset(b.px, 0x40, b.n);
    uint32_t r[3];
    if (!wp2_bench_start((uint32_t)(uintptr_t)bench_blend, BENCH_COPY, (uint32_t)(uintptr_t)&b)) {
        printf("@ERR sramtest: busy\n");
    } else {
        // ponytail: figOS's frame loop waits here (a test command; the UI thread is blocked while it runs anyway)
        uint32_t until = wp2_millis() + 30000;
        while (!wp2_bench_result(r) && (int32_t)(until - wp2_millis()) > 0) vTaskDelay(10);
        if ((int32_t)(until - wp2_millis()) <= 0) printf("@ERR sramtest: no answer from the UI thread\n");
        else printf("@SRAM image %lu ms, copy %lu ms (copy at 0x%08lx; %lu passes over %lu KB)\n", (unsigned long)r[0],
                    (unsigned long)r[1], (unsigned long)r[2], (unsigned long)b.reps, (unsigned long)(b.n / 1024));
    }
    heap_caps_free(b.px);
}
#include "shapes.h"
// ----- the console's detest [W [H [N]]]: a rectangle inside a frame-wide RGB888 buffer filled N times by the stock's
// Display Engine and N times by a loop here. Answers: does the engine take RGB888 as its target (the bytes read back,
// nothing written outside the rectangle), and what a fill costs against the loop -----
static void detest_cmd(const char *a, const char *rest)
{
    int w = FIG_W, h = FIG_H, n = 20;                      // N ≤ 100: figOS waits here, and 20 s of silence is a hang (main.rs)
    if (a && atoi(a) > 0) w = atoi(a);
    if (rest) sscanf(rest, "%d %d", &h, &n);
    if (w < 2 || w > FIG_W || h < 1 || h > FIG_H || n < 1 || n > 100) { printf("@ERR detest [W 2..%d [H 1..%d [N 1..100]]]\n", FIG_W, FIG_H); return; }
    uint32_t pitch = FIG_W * 3, rows = (uint32_t)h + 2, x0 = (uint32_t)(FIG_W - w) / 2;   // a row above and below as guards
    uint8_t *px = heap_caps_malloc(pitch * rows, MALLOC_CAP_SPIRAM);
    if (!px) { printf("@ERR detest: no memory\n"); return; }
    memset(px, 0x40, pitch * rows);
    uint8_t *at = px + pitch + x0 * 3;
    int32_t o[8];
    wp2_de_fill(at, pitch, (uint32_t)w, (uint32_t)h, 0xFF112233u, (uint32_t)n, o);      // r 11, g 22, b 33
    uint32_t in = 0, out = 0;                              // pixels of the rectangle not all three bytes of the colour; bytes changed outside it
    for (uint32_t y = 0; y < rows; y++)
        for (uint32_t x = 0; x < (uint32_t)FIG_W; x++) {
            const uint8_t *p = px + y * pitch + x * 3;
            bool inside = y >= 1 && y <= (uint32_t)h && x >= x0 && x < x0 + (uint32_t)w;
            if (!inside) out += (p[0] != 0x40) + (p[1] != 0x40) + (p[2] != 0x40);
            else if (!(p[1] == 0x22 && ((p[0] == 0x11 && p[2] == 0x33) || (p[0] == 0x33 && p[2] == 0x11)))) in++;
        }
    printf("@DE formats 0x%lx%s, state 0x%lx, open %ld, fill %ld, poll %ld\n", (unsigned long)o[0], o[0] & 1 ? " (RGB888)" : "",
           (unsigned long)o[1], (long)o[2], (long)o[3], (long)o[4]);
    printf("@DE %dx%d: bytes %02x %02x %02x (%s), %lu px wrong, %lu bytes outside\n", w, h, at[0], at[1], at[2],
           at[0] == 0x11 ? "R G B" : at[0] == 0x33 ? "B G R" : "not the colour", (unsigned long)in, (unsigned long)out);
    // the same N times as the renderer does it, its loop (shapes.c fill_rgb) and memset (the frame's clear), and as it
    // would call the engine: an instance opened, the rows' cache synced, the fill waited for
    uint32_t t = wp2_millis();
    for (int i = 0; i < n; i++)
        for (int y = 0; y < h; y++) shape__fill_px(at + (uint32_t)y * pitch, w, (uint8_t)i, 0x22, 0x33);
    uint32_t soft = wp2_millis() - t;
    t = wp2_millis();
    for (int i = 0; i < n; i++)
        for (int y = 0; y < h; y++) memset(at + (uint32_t)y * pitch, i & 1, (size_t)w * 3);
    uint32_t set = wp2_millis() - t;
    int32_t bad = 0;
    t = wp2_millis();
    for (int i = 0; i < n; i++) {
        at[0] = (uint8_t)i;                                // (a dirty line in the cache, as after drawing)
        bad += wp2_de_rect(at, pitch, (uint32_t)w, (uint32_t)h, 0xFF112233u, false) != 0;
    }
    uint32_t call = wp2_millis() - t;
    printf("@DE %d fills: engine %ld ms (%.2f each, slowest %ld); one cache sync %ld ms\n", n, (long)o[5], (double)o[5] / n, (long)o[6], (long)o[7]);
    printf("@DE each: a call of the engine %.2f ms (%ld refused), the shapes' loop %.2f, memset %.2f\n", (double)call / n, (long)bad,
           (double)soft / n, (double)set / n);
    heap_caps_free(px);
}
// ----- the console's deblend [W [H [N]]]: the engine's blends in place against the loops they would replace, on a grey
// rectangle inside a frame-wide buffer. A colour at half alpha against the shapes' blend_run; an A8 mask in a colour
// against gfx_cov_row's loop, the mask once like text (6 px of gap, an edge, 2 px full, an edge) and once all edges.
// For each: the engine's bytes and the loop's for the same pixels (the worst difference of a channel), then the times -----
static void deblend_cmd(const char *a, const char *rest)
{
    int w = FIG_W, h = FIG_H, n = 10;
    if (a && atoi(a) > 0) w = atoi(a);
    if (rest) sscanf(rest, "%d %d", &h, &n);
    if (w < 16 || w > FIG_W || h < 2 || h > FIG_H || n < 1 || n > 50) { printf("@ERR deblend [W 16..%d [H 2..%d [N 1..50]]]\n", FIG_W, FIG_H); return; }
    uint32_t pitch = FIG_W * 3, x0 = (uint32_t)(FIG_W - w) / 2;
    uint8_t *px = heap_caps_malloc(pitch * (uint32_t)h, MALLOC_CAP_SPIRAM), *mask = heap_caps_malloc((size_t)w * h, MALLOC_CAP_SPIRAM);
    static uint8_t row[FIG_W * 3], cov[2][FIG_W];           // (one command at a time; .bss is PSRAM here)
    if (!px || !mask) { printf("@ERR deblend: no memory\n"); heap_caps_free(px); heap_caps_free(mask); return; }
    uint8_t *at = px + x0 * 3;
    static const uint8_t like_text[10] = { 0, 0, 0, 0, 0, 0, 96, 255, 255, 160 };
    for (int x = 0; x < w; x++) { cov[0][x] = like_text[x % 10]; cov[1][x] = (uint8_t)(1 + x * 253 / (w - 1)); }
    const uint32_t rgb = 0xFF8000;                          // r FF, g 80, b 00
    for (int k = 0; k < 3; k++) {                           // 0 the colour at alpha 128; 1 the text-like mask; 2 the mask of edges
        if (k) for (int y = 0; y < h; y++) memcpy(mask + (size_t)y * w, cov[k - 1], (size_t)w);
        // once each on the same grey: are the engine's pixels the loop's?
        memset(px, 0x40, pitch * (uint32_t)h);
        int32_t e = wp2_de_blend(at, pitch, (uint32_t)w, (uint32_t)h, (k ? 0xFF000000u : 0x80000000u) | rgb, k ? mask : NULL, (uint32_t)w);
        memset(row, 0x40, sizeof row);
        if (k) gfx__cov_px(row, cov[k - 1], w, rgb, 256);
        else shape__blend_px(row, w, 0xFF, 0x80, 0x00, 128);
        int worst = 0, rows = 0, mid = k == 1 ? 7 : w / 2;  // (a pixel to show: under a full part of the text-like mask)
        for (int i = 0; i < w * 3; i++) { int d = abs(at[i] - row[i]); if (d > worst) worst = d; }
        for (int y = 1; y < h; y++) rows += memcmp(at, at + (uint32_t)y * pitch, (size_t)w * 3) != 0;
        printf("@DEB %s %dx%d: answer %ld, engine %02x %02x %02x, loop %02x %02x %02x, worst difference %d, %d rows differ from the first\n",
               k == 0 ? "alpha" : k == 1 ? "text" : "edges", w, h, (long)e, at[mid * 3], at[mid * 3 + 1], at[mid * 3 + 2],
               row[mid * 3], row[mid * 3 + 1], row[mid * 3 + 2], worst, rows);
        // N times each: the grey again before each pass, outside the time (a blend's cost doesn't depend on what's under it, but the
        // shapes' loop stores without blending over black, and a blend repeated ends as the colour)
        uint32_t eng = 0, loop = 0;
        int32_t bad = 0;
        for (int i = 0; i < n; i++) {
            memset(px, 0x40 + i, pitch * (uint32_t)h);
            uint32_t t = wp2_millis();
            bad += wp2_de_blend(at, pitch, (uint32_t)w, (uint32_t)h, (k ? 0xFF000000u : 0x80000000u) | rgb, k ? mask : NULL, (uint32_t)w) != 0;
            eng += wp2_millis() - t;
            memset(px, 0x40 + i, pitch * (uint32_t)h);
            t = wp2_millis();
            for (int y = 0; y < h; y++) {
                if (k) gfx__cov_px(at + (uint32_t)y * pitch, mask + (size_t)y * w, w, rgb, 256);
                else shape__blend_px(at + (uint32_t)y * pitch, w, 0xFF, 0x80, 0x00, 128);
            }
            loop += wp2_millis() - t;
        }
        printf("@DEB %s each: engine %.2f ms (%ld refused), loop %.2f ms\n", k == 0 ? "alpha" : k == 1 ? "text" : "edges",
               (double)eng / n, (long)bad, (double)loop / n);
    }
    heap_caps_free(px);
    heap_caps_free(mask);
}
// ----- the console's awake S: the panel kept on for S seconds (0: let go), so a measurement can run with nobody at the
// watch: asleep on a table the stock deletes the face's view, and the console has nobody to answer -----
static bool screen_want;
static uint32_t awake_until;
static void screen_apply(void)
{
    if (awake_until && (int32_t)(awake_until - wp2_millis()) <= 0) awake_until = 0;
    wp2_keep_screen_on(screen_want || awake_until);
}
static void awake_cmd(const char *a, const char *rest)
{
    (void)rest;
    int s = a ? atoi(a) : 0;
    awake_until = s > 0 ? (wp2_millis() + (uint32_t)(s > 900 ? 900 : s) * 1000) | 1 : 0;
    screen_apply();
    printf("@AWAKE %d s\n", s > 900 ? 900 : s > 0 ? s : 0);
}
// ----- cached text layers blended by the Display Engine, a call a layer (gfx_hw_cov; design/os/performance.md). The
// console's `de on|off`; `de`: what it took since the last `de`. On at boot, with a guard, since it has not been measured
// in real frames yet: the setting de.try counts the boots that used it and did not stay up 5 minutes (a crash or a
// hang in the engine restarts the watch), and after two of them it stays off until `de on`. Off in safe mode -----
#define DE_HEALTHY_MS 15000u
bool fig_safe_mode(void);                   // (sys/recovery.h)
static bool de_on;
static int8_t de_state = -1;                 // −1 not decided this boot, 0 off, 1 on and counted, 2 on and proved
static uint32_t de_calls, de_px, de_refused, blend_calls, blend_refused;
static void de_tick(void)                    // the event loop: up long enough, the count is cleared
{
    if (de_state == 1 && de_on && wp2_millis() > DE_HEALTHY_MS) { settings_set("de.try", "0"); de_state = 2; }
}
static bool de_ready(void)
{
    if (de_state < 0) {
        char fw[16] = "", cur_fw[16] = "", v[4] = "";
        snprintf(cur_fw, sizeof cur_fw, "%lu", (unsigned long)FIG_FW_BUILD);
        if (!settings_get("de.fw", fw, sizeof fw) || strcmp(fw, cur_fw)) {
            settings_set("de.try", "0");
            settings_set("de.fw", cur_fw);
        } else {
            settings_get("de.try", v, sizeof v);
        }
        const int tries = atoi(v);
        de_on = !fig_safe_mode() && tries < 2;
        if (!de_on && !fig_safe_mode()) {                    // said once a firmware
            char told[16] = "";
            settings_get("de.told", told, sizeof told);
            if (strcmp(told, cur_fw)) { settings_set("de.told", cur_fw); fig__gpu_note("Went down twice with the Display Engine. The CPU draws now.", true); }
        }
        if (de_on) { v[0] = (char)('1' + tries); v[1] = 0; settings_set("de.try", v); }
        de_state = de_on;
    }
    return de_on;
}
static bool de_cov(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha)
{
    if (!de_ready()) return false;
    // ponytail: only what deblend proved on the watch: an even width, the mask's address a multiple of 4. A text layer of
    // an odd width (most are) stays the loop's until deblend runs odd widths and offset masks on a watch.
    // Skip DE DMA for small icons/badges (<= 48x48): CPU blend breaks even or beats DMA at tiny sizes.
    if ((w <= 48 && h <= 48) || (w & 1) || ((uintptr_t)cov & 3)) return false;
    const uint32_t a = alpha >= 256 ? 255 : (uint32_t)alpha;
    if (wp2_de_blend(px, FIG_W * 3, (uint32_t)w, (uint32_t)h, a << 24 | rgb, (uint8_t *)(uintptr_t)cov, (uint32_t)w)) { de_refused++; return false; }
    de_calls++;
    de_px += (uint32_t)(w * h);
    return true;
}
static bool de_blend(uint8_t *px, int w, int h, uint32_t argb)
{
    if (!de_ready()) return false;
    if (w < 4 || h < 4 || w > FIG_W || h > FIG_H) return false;
    if (wp2_de_blend(px, FIG_W * 3, (uint32_t)w, (uint32_t)h, argb, NULL, 0)) { blend_refused++; return false; }
    blend_calls++;
    return true;
}
// ----- RGB565 pictures stretched and blended by the engine (gfx_hw_img565: a transition's two screens, the phone's
// pictures), and a frame turned into one (gfx_hw_to565). What the engine calls the format, and whether it gets it right,
// is tried once a boot on a small picture; else the CPU does it. `de` says how it went -----
static uint32_t img565_fmt, img565_calls, img565_refused, img565_px, img565_ms;
static int8_t img565_state;                    // 0 not tried, 1 right, -1 wrong or refused
static int32_t img565_said;
static uint32_t to565_calls;
static int8_t to565_state;
static int32_t img565(uint8_t *dst, int dw, int dh, const uint16_t *src, int spitch_px, int sw, int sh, uint32_t fmt, int alpha, bool over, bool fresh)
{
    const struct wp2_de_px to = { dst, FIG_W * 3, (uint32_t)dw, (uint32_t)dh, 1 }, from = { (void *)(uintptr_t)src, (uint32_t)spitch_px * 2, (uint32_t)sw, (uint32_t)sh, fmt };
    return wp2_de_copy(&to, &from, (uint32_t)alpha, over, fresh, 0);
}
static void img565_try(void);
// a moving list's row or icon, scaled by the engine as the stock's own; the picture goes to memory once
bool board_picture(uint8_t *px, int pitch, int w, int h, const uint16_t *src, int spitch, int sw, int sh, int alpha, bool fresh)
{
    if (!de_ready()) return false;
    if (!img565_state) img565_try();
    if (img565_state <= 0) return false;
    const struct wp2_de_px to = { px, (uint32_t)pitch, (uint32_t)w, (uint32_t)h, 1 }, from = { (void *)(uintptr_t)src, (uint32_t)spitch * 2, (uint32_t)sw, (uint32_t)sh, img565_fmt };
    return !wp2_de_put(&to, &from, (uint32_t)alpha, fresh, fig__picture_back(alpha));
}
void board_pictures_begin(uint8_t *px, size_t n) { wp2_de_begin(px, (uint32_t)n); }
bool board_pictures_done(void) { return !wp2_de_done(); }
bool board_pictures_room(void) { return wp2_de_room(); }
static void img565_try(void)
{
    enum { SW = 24, SH = 24, DW = 32, DH = 28, RW = 48, RH = 36, PITCH = FIG_W * 3 };
    static const uint32_t FMTS[4] = { 0x20u, 0x10u, 0x04u, 0x02u };
    uint16_t *src = heap_caps_malloc(SW * SH * 2, MALLOC_CAP_SPIRAM);
    uint8_t *dst = heap_caps_malloc(PITCH * RH, MALLOC_CAP_SPIRAM);
    if (!src || !dst) { heap_caps_free(src); heap_caps_free(dst); return; }
    for (int y = 0; y < SH; y++) {
        for (int x = 0; x < SW; x++) {
            uint16_t c = (y < SH / 2) ? (x < SW / 2 ? 0xF800u : 0x07E0u) : (x < SW / 2 ? 0x001Fu : 0xFFFFu);
            src[y * SW + x] = c;
        }
    }
    int32_t last_e = -1;
    int best_worst = 255;
    uint32_t found = 0;
    for (size_t k = 0; k < sizeof FMTS / sizeof FMTS[0]; k++) {
        memset(dst, 0x40, PITCH * RH);
        uint8_t *at = dst + 4 * PITCH + 8 * 3;
        int32_t e = img565(at, DW, DH, src, SW, SW, SH, FMTS[k], 255, false, true);
        last_e = e;
        if (e == -5) { img565_state = -1; img565_said = e; ESP_LOGI("de", "rgb565 picture timeout"); return; }
        if (e) continue;
        int guard_bad = 0;
        for (int y = 0; y < RH; y++) {
            for (int x = 0; x < RW; x++) {
                bool in = (x >= 8 && x < 8 + DW && y >= 4 && y < 4 + DH);
                if (in) continue;
                const uint8_t *p = dst + y * PITCH + x * 3;
                if (p[0] != 0x40 || p[1] != 0x40 || p[2] != 0x40) guard_bad++;
            }
        }
        static const struct { int x, y; uint8_t r, g, b; } PTS[4] = {
            { 8 + 7, 4 + 6, 255, 0, 0 },
            { 8 + 24, 4 + 6, 0, 255, 0 },
            { 8 + 7, 4 + 21, 0, 0, 255 },
            { 8 + 24, 4 + 21, 255, 255, 255 },
        };
        int worst = guard_bad ? 255 : 0;
        for (int i = 0; i < 4; i++) {
            const uint8_t *p = dst + PTS[i].y * PITCH + PTS[i].x * 3;
            int dr = abs((int)p[0] - PTS[i].r), dg = abs((int)p[1] - PTS[i].g), db = abs((int)p[2] - PTS[i].b);
            if (dr > worst) worst = dr;
            if (dg > worst) worst = dg;
            if (db > worst) worst = db;
        }
        if (worst < best_worst) best_worst = worst;
        if (!guard_bad && worst <= 16) { found = FMTS[k]; break; }
    }
    static int8_t tries;
    img565_said = found ? best_worst : last_e;
    if (!found && (last_e == -3 || last_e == -4) && ++tries < 6) {
        heap_caps_free(src); heap_caps_free(dst); return;
    }
    img565_fmt = found;
    img565_state = found ? 1 : -1;
    ESP_LOGI("de", "rgb565 picture through the engine: fmt 0x%lx (%ld)", (unsigned long)found, (long)img565_said);
    heap_caps_free(src);
    heap_caps_free(dst);
}
// How many rows of a picture, from its first, the engine has read since the CPU wrote them (by address and version; the last
// few pictures): those are in the memory, not only in the CPU's cache
static struct { const void *base; uint32_t ver; int rows; } seen[8];
static uint8_t seen_at;
static int seen_i(const void *base, uint32_t ver)
{
    for (int i = 0; i < 8; i++) if (seen[i].base == base && seen[i].ver == ver) return i;
    return -1;
}
static bool de_img565(uint8_t *dst, int dw, int dh, const uint16_t *src, int spitch_px, int sw, int sh, int alpha, bool over_bg, const void *base, uint32_t ver)
{
    if (!de_ready()) return false;
    if (!img565_state) img565_try();
    if (img565_state <= 0 || !src || !dst) return false;
    if (dw < 8 || dh < 8 || sw < 4 || sh < 4 || sw > 512 || sh > 512 || spitch_px < sw || ((uintptr_t)src & 1)) return false;
    if (alpha <= 0) return true;
    const int off = (int)(src - (const uint16_t *)base), end = off / spitch_px + sh, i = seen_i(base, ver);
    const bool fresh = i < 0 || end > seen[i].rows;
    const uint32_t t = wp2_millis();
    const int32_t e = img565(dst, dw, dh, src, spitch_px, sw, sh, img565_fmt, alpha > 255 ? 255 : alpha, over_bg, fresh);
    if (e) { img565_refused++; if (e == -5) img565_said = e; return false; }   // (-1, -5: till the engine is through, de.rs)
    if (fresh && !off && sw == spitch_px) {
        int at = i;
        for (int j = 0; at < 0 && j < 8; j++) if (seen[j].base == base) at = j;
        if (at < 0) at = seen_at++ & 7;
        seen[at].base = base; seen[at].ver = ver; seen[at].rows = end;
    }
    img565_calls++; img565_px += (uint32_t)(dw * dh); img565_ms += wp2_millis() - t;
    return true;
}
static int32_t to565(uint16_t *dst, int dw, int dh, const uint8_t *src, int sw, int sh)
{
    const struct wp2_de_px to = { dst, (uint32_t)dw * 2, (uint32_t)dw, (uint32_t)dh, img565_fmt }, from = { (void *)(uintptr_t)src, FIG_W * 3, (uint32_t)sw, (uint32_t)sh, 1 };
    return wp2_de_copy(&to, &from, 255, false, true, 0);
}
static void to565_try(void)                    // the same four squares the other way, at one size and shrunk
{
    enum { N = 48, PITCH = FIG_W * 3 };
    static const uint16_t WANT[4] = { 0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu };
    uint8_t *src = heap_caps_malloc(PITCH * N, MALLOC_CAP_SPIRAM);
    uint16_t *dst = heap_caps_malloc(N * (N + 2) * 2, MALLOC_CAP_SPIRAM);
    if (!src || !dst) { heap_caps_free(src); heap_caps_free(dst); return; }
    memset(src, 0, PITCH * N);
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        const uint16_t c = WANT[(y >= N / 2) * 2 + (x >= N / 2)];
        uint8_t *q = src + y * PITCH + x * 3;
        q[0] = c >> 11 ? 255 : 0; q[1] = c >> 5 & 63 ? 255 : 0; q[2] = c & 31 ? 255 : 0;
    }
    int32_t e = 0;
    bool right = true;
    for (int k = 0; k < 2 && right; k++) {
        const int w = k ? 36 : N;
        for (int i = 0; i < N * (N + 2); i++) dst[i] = 0x1234;
        if ((e = to565(dst + N, w, w, src, N, N)) != 0) break;
        for (int q = 0; q < 4; q++) right &= dst[N + (q / 2 ? w * 3 / 4 : w / 4) * w + (q & 1 ? w * 3 / 4 : w / 4)] == WANT[q];
        for (int i = 0; i < N; i++) right &= dst[i] == 0x1234 && dst[N + w * w + i] == 0x1234;
    }
    static int8_t tries;
    if ((e == -3 || e == -4) && ++tries < 6) { heap_caps_free(src); heap_caps_free(dst); return; }     // (busy: again later)
    to565_state = !e && right ? 1 : -1;
    ESP_LOGI("de", "a frame into rgb565: %s (%ld)", to565_state > 0 ? "right" : e ? "refused" : "wrong", (long)e);
    if (e == -5) return;                       // (it may still write there: they stay)
    heap_caps_free(src);
    heap_caps_free(dst);
}
static bool de_to565(uint16_t *dst, int dw, int dh, const uint8_t *src)
{
    if (!de_ready()) return false;
    if (!img565_state) img565_try();
    if (img565_state > 0 && !to565_state) to565_try();
    if (img565_state <= 0 || to565_state <= 0) return false;
    const int32_t e = to565(dst, dw, dh, src, FIG_W, FIG_H);
    if (e) { if (e == -1 || e == -5) to565_state = -1; return false; }
    to565_calls++;
    return true;
}
static void de_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) {
        de_on = a[1] == 'n';
        de_state = de_on ? 2 : 0;
        if (de_on) settings_set("de.try", "0");
    }
    printf("@DE %s: %lu layers, %lu px, %lu refused; %lu rect blends (%lu refused)\n", de_on ? "on" : "off", (unsigned long)de_calls, (unsigned long)de_px, (unsigned long)de_refused,
           (unsigned long)blend_calls, (unsigned long)blend_refused);
    printf("@DE img565 %s (fmt 0x%lx, %ld): %lu, %lu px, %lu ms, %lu refused\n", img565_state > 0 ? "right" : img565_state ? "off" : "not tried",
           (unsigned long)img565_fmt, (long)img565_said, (unsigned long)img565_calls, (unsigned long)img565_px, (unsigned long)img565_ms, (unsigned long)img565_refused);
    int under, top;
    gfx_pics_sizes(&under, &top);
    printf("@DE to565 %s: %lu; the last transition's pictures %d and %d px\n", to565_state > 0 ? "right" : to565_state ? "off" : "not tried", (unsigned long)to565_calls, under, top);
    de_calls = de_px = de_refused = blend_calls = blend_refused = 0;
    img565_calls = img565_px = img565_ms = img565_refused = 0;
}
// ----- temporary (-DFIG_SPAN_PROF): the console's `spans on`, a motion, `spans`: the time in the span loops by span length
// against the frame loop's work. The core's cycle counter is turned on by the command, not at boot -----
#ifdef FIG_SPAN_PROF
static void spans_cmd(const char *a, const char *rest)
{
    (void)rest;
    extern uint32_t wp2_frames, fig__work_ms;
    static uint32_t f0, w0, per_ms;
    if (a && !strcmp(a, "on")) {
        *(volatile uint32_t *)0xE000EDFC |= 1u << 24;       // DEMCR.TRCENA
        *(volatile uint32_t *)0xE0001000 |= 1;              // DWT_CTRL.CYCCNTENA
        uint32_t t = wp2_millis(), c;
        while (wp2_millis() == t) {}                        // a ms edge, then the cycles of 20 ms
        t = wp2_millis(); c = SPAN_NOW();
        while (wp2_millis() - t < 20) {}
        per_ms = (SPAN_NOW() - c) / 20;
        if (!per_ms) { printf("@ERR spans: no cycle counter\n"); return; }
        memset(fig__span, 0, sizeof fig__span);
        f0 = wp2_frames; w0 = fig__work_ms; fig__span_on = true;
        printf("@SPANS on, %lu cycles a ms\n", (unsigned long)per_ms);
        return;
    }
    if (!fig__span_on) { printf("@ERR spans on first\n"); return; }
    static const char *const kind[4] = { "fill", "blend", "mask", "image" }, *const len[5] = { "<=8", "<=32", "<=128", "<=300", ">300" };
    double sum[4] = { 0 };
    for (int k = 0; k < 4; k++) for (int b = 0; b < 5; b++) {
        const fig_span_t *s = &fig__span[k][b];
        if (!s->calls) continue;
        double ms = (double)s->cycles / per_ms;
        sum[k] += ms;
        printf("@SPAN %s %s: %lu calls, %lu px, %.1f ms\n", kind[k], len[b], (unsigned long)s->calls, (unsigned long)s->px, ms);
    }
    printf("@SPANS %lu frames, work %lu ms: fill %.0f, blend %.0f, mask %.0f, image %.0f\n", (unsigned long)(wp2_frames - f0),
           (unsigned long)(fig__work_ms - w0), sum[0], sum[1], sum[2], sum[3]);
    memset(fig__span, 0, sizeof fig__span);
    f0 = wp2_frames; w0 = fig__work_ms;
    if (a && !strcmp(a, "off")) fig__span_on = false;
}
#endif
// ----- how the last run ended (Settings › About › Diagnostics, console `diag`). The stock's reboot reason 0x10148D74:
// type 0 a restart asked for (reason 70: figOS hung, main.rs hang_tick; 71: figOS asked, its Restart), 1 and 3 a key or power, 4 none of the known, a
// watchdog among them, 5 the power controller's. And its coredump partition, written by its fatal error handler and
// overwritten by the next one: 'C' 'D', u16 version, u32 size; at 0x1000 Zephyr's dump: 'Z' 'E' (12 bytes, reason at +8),
// blocks 'A' (u16 version, u16 size; r0-r3 r12 lr pc xpsr sp) and 'M' (u16 version, u32 start, u32 end, bytes: the
// thread, name +0x78; its stack; and the stock's own record of the first fault, FAULT_REC: the thread's name +0x80, pc
// and call chain +0xA0, right even when its handler faulted again, which the registers then tell). Shown are code addresses alone: the rest of a stack may hold personal data.
// Stock addresses are app.bin's, F+ ones the figOS image's (figos-shell ELF), if it loaded where it was then -----
extern int32_t figos_view(uint32_t, uint32_t, void *);
#define FAULT_REC 0x3801E460u
#define IMAGE_MAX 0x110000u
#define IMAGE_BASE ((uint32_t)(uintptr_t)figos_view & ~1u)
static bool code_at(uint32_t a) { return (a >= 0x10000200u && a < 0x10270000u) || (a >= IMAGE_BASE + 4 && a < IMAGE_BASE + 0x100000u); }
static bool return_addr(uint32_t w)                 // follows a bl or a blx
{
    if (!(w & 1) || !code_at(w & ~1u)) return false;
    const uint16_t *p = (const uint16_t *)(uintptr_t)(w & ~1u);
    return ((p[-2] & 0xF800) == 0xF000 && (p[-1] & 0xD000) == 0xD000) || (p[-1] & 0xFF87) == 0x4780;
}
static int put_addr(char *out, int n, uint32_t a)
{
    bool own = a >= IMAGE_BASE && a < IMAGE_BASE + IMAGE_MAX;
    return snprintf(out, n, own ? " F+%lx" : " %lx", (unsigned long)(own ? a - IMAGE_BASE : a));
}
// figOS's tasks run on stacks of their own, which the stock's dump doesn't have: before a fault of its own making
// (abort, syscalls.c) the calls that led there go to the low end of the thread's stack, after the thread itself (_kernel
// 0x380445B0 current +8, k_thread 0x118), which it does have
#define TRAIL 0x4C415254u
#define TRAIL_MAX 14
// and what the frame loop was doing (os.c phase), kept there all along: a fault of another making leaves no trail. The
// words are the image's own, read again after the restart if it loaded at the same place
#define DOING 0x4E494F44u
#define DOING_AT (4 * (2 + TRAIL_MAX))         // after the trail
static void doing_keep(void)
{
    const uint32_t t = *(volatile uint32_t *)0x380445B8u;
    if (t < IMAGE_BASE || t >= IMAGE_BASE + IMAGE_MAX) return;
    volatile uint32_t *at = (volatile uint32_t *)(uintptr_t)(t + 0x118 + DOING_AT);
    extern void fig__phase_to(volatile const char **at);
    fig__phase_to((volatile const char **)(uintptr_t)(at + 1));
    at[0] = DOING;
}
void wp2_abort_trail(const uint32_t *sp)
{
    uint32_t t = *(volatile uint32_t *)0x380445B8u, n = 0;
    if (t < IMAGE_BASE || t >= IMAGE_BASE + IMAGE_MAX) return;       // not figOS's thread
    uint32_t *to = (uint32_t *)(uintptr_t)(t + 0x118);
    for (int i = 0; i < 400 && n < TRAIL_MAX; i++) if (return_addr(sp[i])) to[2 + n++] = sp[i] & ~1u;
    to[0] = TRAIL; to[1] = n;
}
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
/// The dump d of n bytes as a line; false: not a dump
static uint8_t peek8(uint32_t a);
static bool dump_line(const uint8_t *d, uint32_t n, char *out, int cap)
{
    if (n < 12 || d[0] != 'Z' || d[1] != 'E') return false;
    uint32_t r[9] = { 0 };
    char name[17] = "?";
    const uint8_t *stack = NULL, *end = NULL, *rec = NULL, *trail = NULL;
    char doing[28] = "";
    for (uint32_t at = 12; at + 5 <= n;) {
        if (d[at] == 'A') {
            uint32_t len = d[at + 3] | d[at + 4] << 8;
            if (len < sizeof r || at + 5 + len > n) break;
            memcpy(r, d + at + 5, sizeof r);
            at += 5 + len;
        } else if (d[at] == 'M' && at + 11 <= n) {
            uint32_t a = rd32(d + at + 3), b = rd32(d + at + 7);
            const uint8_t *m = d + at + 11;
            if (b < a || b - a > n - at - 11) break;
            if (b - a >= DOING_AT + 8 && rd32(m + DOING_AT) == DOING) {
                const uint32_t w = rd32(m + DOING_AT + 4);
                if (w >= IMAGE_BASE && w < IMAGE_BASE + IMAGE_MAX - sizeof doing) {
                    const char *s = (const char *)(uintptr_t)w;
                    int i = 0;
                    for (; i < (int)sizeof doing - 1 && s[i] >= 32 && s[i] < 127; i++) doing[i] = s[i];
                    doing[i] = 0;
                }
            }
            if (a == FAULT_REC && b - a >= 0xC4) rec = m;
            else if (b - a >= 0x88 && b - a < 0x200) {                        // the thread
                int i = 0;
                for (; i < 16 && m[0x78 + i] >= 32 && m[0x78 + i] < 127; i++) name[i] = (char)m[0x78 + i];
                name[i] = 0;
                if (!i) snprintf(name, sizeof name, a >= IMAGE_BASE && a < IMAGE_BASE + IMAGE_MAX ? "figOS" : "%08lx", (unsigned long)a);
            } else if (b - a >= 8 + 4 * TRAIL_MAX && rd32(m) == TRAIL && rd32(m + 4) <= TRAIL_MAX) trail = m;
            else if (!stack || (r[8] >= a && r[8] < b)) {              // its stack: from sp, or all (a fault in an interrupt)
                stack = m + (r[8] >= a && r[8] < b ? r[8] - a : 0);
                end = m + (b - a);
            }
            at += 11 + (b - a);
        } else break;
    }
    int k = snprintf(out, cap, "Crash %lu in %s%s%s:", (unsigned long)rd32(d + 8), name, doing[0] ? ", " : "", doing);
    int found = 0;
    if (trail) {
        k += snprintf(out + k, k < cap ? cap - k : 0, " gave up");
        for (uint32_t i = 0; i < rd32(trail + 4) && k < cap - 14; i++) k += put_addr(out + k, cap - k, rd32(trail + 8 + 4 * i));
        return true;
    }
    if (rec && rd32(rec + 0xA0)) {
        for (int i = 0; i < 9 && k < cap - 14 && rd32(rec + 0xA0 + i * 4); i++) k += put_addr(out + k, cap - k, rd32(rec + 0xA0 + i * 4));
        return true;
    }
    if (k < cap) k += put_addr(out + k, cap - k, r[6]);
    if (k < cap) k += put_addr(out + k, cap - k, r[5] & ~1u);
    for (; stack && stack + 4 <= end && found < 16 && k < cap - 14; stack += 4) {
        if (!return_addr(rd32(stack))) continue;
        k += put_addr(out + k, cap - k, rd32(stack) & ~1u);
        found++;
    }
    return true;
}
bool board_diag(char *out, int n)
{
    uint16_t type = 0;
    uint8_t reason = 0, h[16];
    ((void (*)(uint16_t *, uint8_t *))0x10148D75)(&type, &reason);
    // the clock now (state 0x3802A24C: the level's index +0x18, the table +0x20, 14 bytes a level, CPU MHz at +2), and
    // what it gives: a million turns of a loop, 256 KB copied in PSRAM
    uint32_t mhz = 0;
    memcpy(&mhz, (const uint8_t *)(uintptr_t)rd32((const uint8_t *)0x3802A24C + 0x20) + 14 * peek8(0x3802A24C + 0x18) + 2, 2);
    uint32_t t0 = wp2_millis(), turns = 1000000;
    __asm volatile("1: subs %0, #1\n bne 1b" : "+l"(turns) : : "cc");
    uint32_t t1 = wp2_millis();
    uint8_t *m = heap_caps_malloc(0x20000, MALLOC_CAP_SPIRAM);
    if (m) for (int i = 0; i < 4; i++) { memcpy(m, m + 0x10000, 0x10000); __asm volatile("" : : "r"(m) : "memory"); }
    uint32_t t2 = wp2_millis();
    heap_caps_free(m);
    int k = snprintf(out, n, "%s. CPU %lu MHz%s, loop %lu, copy %lu. Restart %u/%u. ", gfx_speed[0] ? gfx_speed : "No frames timed yet",
                     (unsigned long)mhz, DVFS_LOCKED ? " locked" : "", (unsigned long)(t1 - t0), (unsigned long)(t2 - t1), type, reason);
    // the heap figOS shares with the stock (ResFbHeap 0x38043824: free +8, the lowest since boot +0xC): at 0 the watch resets
    if (k < n) k += snprintf(out + k, n - k, "Stock memory %lu KB, lowest %lu. ", (unsigned long)rd32((const uint8_t *)0x3804382C) / 1024,
                             (unsigned long)rd32((const uint8_t *)0x38043830) / 1024);
    extern uint32_t wp2_frames_lost(void);
    int under, top;
    gfx_pics_sizes(&under, &top);
    if (k < n) k += snprintf(out + k, n - k, "DE:%s late %lu, c%lu i%ld/%lu t%ld/%lu b%lu, %d+%d px. ", de_ready() ? "on" : "off", (unsigned long)wp2_de_timeouts(),
                             (unsigned long)de_calls, (long)img565_state, (unsigned long)img565_calls, (long)to565_state, (unsigned long)to565_calls, (unsigned long)blend_calls, under, top);
    extern uint32_t gfx_sprites_made, gfx_sprites_missed;
    uint32_t mv[3];
    wp2_move_stats(mv);                                  // transitions and lists since the last look: how fast they went
    if (k < n) k += snprintf(out + k, n - k, "Moves %.1f fps, gap %lu ms, %lu kept. Rows %lu/%lu. ", mv[1] ? mv[0] * 1000.0 / mv[1] : 0.0, (unsigned long)mv[2],
                             (unsigned long)wp2_holds_lost(), (unsigned long)gfx_sprites_made, (unsigned long)gfx_sprites_missed);
    extern uint32_t wp2_frames_refused(void), wp2_covers(bool passed_over);
    if (k < n) k += snprintf(out + k, n - k, "Heap %lu KB, stack %lu. Frames lost %lu/%lu, palms %lu/%lu. Touches", (unsigned long)(heap_caps_get_free_size(0) + mallinfo().fordblks) / 1024,
                             (unsigned long)uxTaskGetStackHighWaterMark(NULL), (unsigned long)wp2_frames_lost(), (unsigned long)wp2_frames_refused(),
                             (unsigned long)wp2_covers(false), (unsigned long)wp2_covers(true));
    for (int i = 3; i < 6 && k < n; i++) k += snprintf(out + k, n - k, " %u/%u", touches[i].ms, touches[i].px);
    if (k < n) k += snprintf(out + k, n - k, ". ");
    if (k >= n) return true;
    int (*const read)(uint32_t, void *, uint32_t, void *, void *) = (int (*)(uint32_t, void *, uint32_t, void *, void *))0x10106B2D;
    uint8_t *d = NULL;
    uint32_t size = 0;
    if (!read(0, h, sizeof h, NULL, NULL) && h[0] == 'C' && h[1] == 'D') size = rd32(h + 4);
    if (size && size <= 0x13000 && (d = heap_caps_malloc(size, MALLOC_CAP_SPIRAM)) && read(0x1000, d, size, NULL, NULL)) size = 0;
    if (!d || !size || !dump_line(d, size, out + k, n - k)) snprintf(out + k, n - k, "No crash kept");
    heap_caps_free(d);
    return true;
}
bool board_motion_stats(bool clear, uint32_t out[2][4]) { wp2_move_kinds(clear, out); return true; }
void board_hw_parts(board_hw_parts_t *out)
{
    memset(out, 0, sizeof *out);
    uint32_t mhz = 0;
    memcpy(&mhz, (const uint8_t *)(uintptr_t)rd32((const uint8_t *)0x3802A24C + 0x20) + 14 * peek8(0x3802A24C + 0x18) + 2, 2);
    out->soc = "ATS3089C";
    out->cpu = "Leopard-M33";
    out->cpu_mhz = (int)mhz;
    out->de_state = de_ready() ? "on" : "off";
    out->de_formats = "RGB888+BGR565+A8";
    // (no spaces: the phone takes it as one word. ms a frame with the GPU, with the Display Engine; who has the rows; since boot: rows drawn
    // in a moving frame, rows with no memory for a picture, rows that were kept packed)
    static char gpu[72];
    extern uint32_t gfx_sprites_late, gfx_sprites_missed, gfx_sprites_unpacked;
    const float g = gfx_race.n[1] ? gfx_race.us[1] / gfx_race.n[1] / 1000 : 0, e = gfx_race.n[0] ? gfx_race.us[0] / gfx_race.n[0] / 1000 : 0;
    snprintf(gpu, sizeof gpu, "VG-Lite(%s,%.1f/%.1fms,%lulate,%lunomem,%lupacked)", !shape_gpu ? "off" : !gfx_gpu_pics ? "shapes" : !gfx_race.done ? "trying" : gfx_race.gpu ? "rows" : "DErows",
             (double)g, (double)e, (unsigned long)gfx_sprites_late, (unsigned long)gfx_sprites_missed, (unsigned long)gfx_sprites_unpacked);
    out->gpu = gpu;
    int p = board_te_period_us();
    out->te_ms = p ? (p + 500) / 1000 : 17;
    out->build_code = FIG_FW_BUILD;
    out->fw_ver = fig_os_commit();
    out->stock_free_kb = rd32((const uint8_t *)0x3804382C) / 1024;
    out->stock_min_kb = rd32((const uint8_t *)0x38043830) / 1024;
}
static void diag_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    char s[640];
    board_diag(s, sizeof s);
    for (size_t i = 0, n = strlen(s); i < n; i += 100) printf("@DIAG %.100s\n", s + i);   // (a console message is 128 bytes)
}
// `fps` twice: the frames figOS sent between the two (swipe, open the launcher meanwhile)
static void fps_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    extern uint32_t wp2_frames;
    static uint32_t f0, t0;
    uint32_t f = wp2_frames, t = wp2_millis();
    extern uint32_t fig__fast_frames;                // (os.c: loop rounds at the doubled rate, small frames)
    static uint32_t q0;
    if (t0 && t != t0) printf("@FPS %.1f (%lu frames in %.1f s; %lu loops at %d Hz)\n", (f - f0) * 1000.0 / (t - t0), (unsigned long)(f - f0),
                              (t - t0) / 1000.0, (unsigned long)(fig__fast_frames - q0), 2 * FIG_FRAME_HZ);
    else printf("@FPS counting: send fps again\n");
    q0 = fig__fast_frames;
    extern void wp2_surface_stats(uint32_t out[5]);
    uint32_t s[5];
    wp2_surface_stats(s);
    if (t0 && s[0]) printf("@SEND per frame ms: queued %.1f, cache sync %.1f, post %.1f, composer %.1f (%lu posts)\n",
                           (double)s[1] / s[0], (double)s[2] / s[0], (double)(s[3] - s[2]) / s[0], (double)s[4] / s[0],
                           (unsigned long)s[0]);
    uint32_t m[3];                                   // transitions and lists the composer ran: frames, ms, the longest gap
    wp2_move_stats(m);
    if (t0 && m[1]) printf("@MOVE %.1f fps (%lu frames in %lu ms, longest gap %lu ms)\n", m[0] * 1000.0 / m[1], (unsigned long)m[0],
                           (unsigned long)m[1], (unsigned long)m[2]);
    extern uint32_t fig__work_ms;                    // (os.c: ms of figOS's work in its frame loop, the waits for a buffer left out)
    static uint32_t w0;
    if (t0 && f != f0) printf("@WORK %.1f ms a frame sent\n", (double)(fig__work_ms - w0) / (f - f0));
    w0 = fig__work_ms;
    f0 = f; t0 = t;
}
static void pkg_poll(void)
{
    if (!pkg_due) return;
    uint8_t h[PKG_HEAD];
    uint32_t size = 0;
    if (wp2_file_io(PKG_PATH, 0, h, sizeof h, false) != (int)sizeof h) { pkg_due = false; return; }
    memcpy(&size, h + 0x24, 4);
    uint32_t version;                                                         // the store's build number
    memcpy(&version, h + 0x20, 4);
    if (!memcmp(h, "WP2A", 4) && h[6] == 3 && size && size <= 0x20000) {      // (the stub checked its CRCs)
        uint8_t *m = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
        if (!m) return;                                                       // no memory now: next time
        if (wp2_file_io(PKG_PATH, PKG_HEAD, m, size, false) != (int)size) { heap_caps_free(m); return; }
        if (!fig__wasm_take(m, size, version)) { heap_caps_free(m); return; }          // a console request under way: next time
    } else {
        ESP_LOGW("apps", "W.pkg isn't a figOS app's package");
    }
    wp2_file_remove(PKG_PATH);
    pkg_due = false;
}

// ----- the time zone: the phone's (Nothing X's time sync sets the stock's offset; FMC Companion says it in its R1T),
// handed to figOS as a computer on USB hands
// its own (the console's `clock EPOCH POSIX NAME`: kept as tz and tz.id, so Settings shows "UTC+3"). Only when the
// phone's offset changed since it was last seen (settings wp2.zone and wp2.kzone, one for each app: the stock's stays
// at an old offset while only the Companion syncs), and only when figOS's zone reads otherwise now: a
// zone the user chose that agrees (Berlin's, with its summer time) stays, and so does one chosen while the phone's
// stood still. ponytail: a fixed offset; across a summer-time change the phone's next sync brings the new one -----
#define ZONE_POLL_MS 5000
static int local_offset(time_t t)
{
    struct tm l, g;
    localtime_r(&t, &l);
    gmtime_r(&t, &g);
    int days = l.tm_year != g.tm_year ? (l.tm_year > g.tm_year ? 1 : -1) : l.tm_yday - g.tm_yday;
    return days * 86400 + (l.tm_hour - g.tm_hour) * 3600 + (l.tm_min - g.tm_min) * 60;
}
static fig_console_fn clock_cmd(void)                       // registered by figOS's clock, after the first polls
{
    for (int i = 0; i < ncmds; i++) if (!strcmp(cmds[i].name, "clock")) return cmds[i].fn;
    return NULL;
}
static void zone_from_phone(const char *key, int32_t z)
{
    fig_console_fn clock = clock_cmd();
    char was[16] = "";
    settings_get(key, was, sizeof was);
    if (!clock || (was[0] && atoi(was) == z)) return;
    snprintf(was, sizeof was, "%ld", (long)z);
    settings_set(key, was);
    time_t now = time(NULL);
    if (local_offset(now) == z) return;
    int a = z < 0 ? -z : z;
    char hm[8] = "", rule[24], id[16], epoch[24];
    if (a % 3600) snprintf(hm, sizeof hm, ":%02d", a % 3600 / 60);
    if (z) snprintf(rule, sizeof rule, "STD%c%d%s", z < 0 ? '+' : '-', a / 3600, hm);   // POSIX: west is positive
    else snprintf(rule, sizeof rule, "UTC0");
    if (z) snprintf(id, sizeof id, "UTC%c%d%s", z < 0 ? '-' : '+', a / 3600, hm);
    else snprintf(id, sizeof id, "UTC");
    snprintf(epoch, sizeof epoch, "%lld", (long long)now);
    char arg[48];
    snprintf(arg, sizeof arg, "%s %s", rule, id);
    clock(epoch, arg);
    ESP_LOGI("clock", "the phone's zone: %s", id);
}
static void zone_poll(void)
{
    static uint32_t at;
    static int32_t seen = INT32_MIN;
    if (at && wp2_millis() - at < ZONE_POLL_MS) return;
    at = wp2_millis() | 1;
    int32_t z = wp2_zone();
    if (!clock_cmd() || z == INT32_MIN || z == seen || wp2_unix_time() < 0) return;
    seen = z;
    zone_from_phone("wp2.zone", z);
}

// ----- the time from FMC Companion: "R1T", u32 UTC seconds, i32 seconds east of UTC (little-endian; companion
// docs/miniapp-rpc.md, "The time"). Not the stock's own time sync (0x8004): a watch more than 2 min ahead answers that
// one with a factory recovery. The stock's clock stays as it is, figOS keeps the difference (host_time) -----
static bool wall_phone;
static void phone_time(const uint8_t *m)
{
    uint32_t t = m[0] | m[1] << 8 | m[2] << 16 | (uint32_t)m[3] << 24;
    int32_t z = (int32_t)(m[4] | m[5] << 8 | m[6] << 16 | (uint32_t)m[7] << 24);
    // ponytail: one that comes in the second before figOS's clock starts is lost; the Companion's next one sets it
    if (!clock_cmd() || t < FIG_CLOCK_MIN || z < -14 * 3600 || z > 14 * 3600) return;
    long long off = (long long)t - (long long)time(NULL);
    if (off > 1 || off < -1) {
        fig__clock_set((time_t)t, FIG_CLOCK_WIFI);          // ("From the phone over Bluetooth")
        wall_phone = true;
        ESP_LOGI("clock", "the phone's time: %lld s off", off);
    }
    zone_from_phone("wp2.kzone", z);
}

static void audio_pump(void);
static uint32_t rtw_pauses, rtw_resumes, rtw_resumed_at;   // console rtw
// The panel starts with the value its driver had last (0x51 in panel_init, 0x100F873E): figOS's 40 % from before it slept, after a raise
// of the wrist. What figOS asks for while the panel is still starting is lost, so it is asked for again for a while after each wake.
static uint32_t bright_restore_at, bright_step;
static int last_bright = -1, want_pct = -1;
static void bright_wake(void) { last_bright = -1; bright_step = 120; bright_restore_at = (wp2_millis() + bright_step) | 1; }
// The glass still for SETTLE_MS after a big change: that picture once more, whole, with the engine and the panel at rest.
// One frame, so one that went wrong on its way (nobody can ask the panel) stays half a second, not till the next touch
#define SETTLE_MS 500
// ----- the panel off: the time slept added to figOS's clock, and the watch asked to wake for the next alarm (fig_wake_at)
// or not any more. Without it nothing of figOS's ran until the panel came on: an alarm waited for the user -----
static void sleep_tick(bool off)
{
    extern double fig__next_wake(void);
    static double armed = INFINITY;
    wp2_clock_sync();
    double at = off ? fig__next_wake() : INFINITY;
    if (at == armed || fabs(at - armed) < 2) return;                 // (an alarm's is made of whole seconds: it wavers by one)
    armed = at;
    double ms = (at - fig_now()) * 1000;
    wp2_wake_in(isinf(at) ? 0 : ms < 1 ? 1 : ms > 2e9 ? 2000000000u : (uint32_t)ms);
}
static int8_t wrist_on;        // (the wrist turned away, below: part of the stock's raise to wake)
static uint32_t settle_at, acted_at;            // acted: a touch, a key or the crown; what moves by itself asks for none
static bool settling;
void wp2_input_poll(uint32_t timeout_ms)
{
    struct wp2_event ev;
    extern uint32_t vib_until;                  // stubs.c fig_sfx
    // Paused (a stock popup on top, the screen off) every figOS task waits here till RESUME, or till an app's time comes
    // (fig__due: an alarm, a timer). Drawing on into a dropped frame took the CPU from the stock popup.
    // The wait is cut into NOTE_POLL_MS steps so a notification shows within a step, paused too.
    if (wrist_on > 0 && !asleep_now() && timeout_ms > 150) timeout_ms = 150;   // (the wrist is read between frames)
    uint32_t until = wp2_millis() + timeout_ms;
    for (;;) {
        if (vib_until && (int32_t)(wp2_millis() - vib_until) >= 0) { vib_until = 0; wp2_vibrate(0); }
        if (bright_restore_at && !in.paused && !wp2_ambient() && (int32_t)(wp2_millis() - bright_restore_at) >= 0) {
            bright_step *= 2;                                                    // 120, 360, 840 and 1800 ms after it
            bright_restore_at = bright_step <= 960 ? (wp2_millis() + bright_step) | 1 : 0;
            last_bright = -1;
            if (want_pct >= 0) board_brightness(want_pct);
        }
        audio_pump();
        drag_step();
        zone_poll();
        pkg_poll();
        shock_poll();
        if (awake_until) screen_apply();
        if (wp2_ambient()) settle_at = 0;
        if (settle_at && !in.paused && !in.on && !gfx_moving() && !gfx_live() && (int32_t)(wp2_millis() - settle_at) >= 0) {
            settle_at = 0;
            settling = true;
            gfx_invalidate();
            break;
        }
        de_tick();
        sleep_tick(in.paused || wp2_ambient());
        bool came = notes_poll() | link_poll();
        cp_step();
        if (came) break;
        int32_t left = (int32_t)(until - wp2_millis());
        extern int64_t wp2_waited_us;
        int64_t t0 = esp_timer_get_time();
        bool paused = in.paused && !link_awake();
        int32_t step = audio_busy() ? AUDIO_POLL_MS : pic_until && (int32_t)(pic_until - wp2_millis()) > 0 ? PIC_POLL_MS : link_awake() || cp_sending() ? LINK_POLL_MS : asleep_now() ? SLEEP_POLL_MS : NOTE_POLL_MS;
        if (shock_on() && step > shock_step()) step = shock_step();
        bool got = wp2_event(paused || left > step ? (uint32_t)step : left < 0 ? 0 : (uint32_t)left, &ev);
        wp2_waited_us += esp_timer_get_time() - t0;
        if (!got) {
            extern bool fig__due(void);
            if (paused ? !fig__due() : left > step) continue;
            break;
        }
        until = wp2_millis();                           // one came: the rest without waiting
        if (ev.kind != WP2_MOTION) acted_at = until;
        touch_ms = (uint16_t)ev.delta;                  // (the touch's kinds)
        switch (ev.kind) {
        case WP2_TOUCH_DOWN:
            if (finger()) touch_push(false, false, 0, 0);           // its lift was lost
            in.x0 = ev.x;
            in.y0 = ev.y;
            in.drag = false;
            in.t0 = wp2_millis(); in.far = 0;
            touch_push(true, true, ev.x, ev.y);
            break;
        case WP2_TOUCH_MOVE:
            if (finger()) touch_at(ev.x, ev.y);                     // (else the rest of a touch the stock used: a wake's)
            break;
        case WP2_TOUCH_UP:
            // (the lift's point the stock reports is not where the finger was: a tap at 233,400 lifted at 205,353)
            if (!finger()) break;
            touch_push(false, false, 0, 0);
            memmove(touches, touches + 1, sizeof touches - sizeof touches[0]);
            touches[5].ms = (uint16_t)(wp2_millis() - in.t0); touches[5].px = (uint16_t)in.far;
            break;
        // ponytail: the crown sends several steps a notch; KNOB_DIV of them make one figOS detent (watch-tuned guess)
        case WP2_CROWN: in.crown += ev.delta; in.knob += in.crown / KNOB_DIV; in.crown %= KNOB_DIV; break;
        case WP2_BUTTON: {                                          // (two may come within one frame, or within the first's hold)
            const uint32_t now = wp2_millis() | 1;
            in.button_until = now + BUTTON_HOLD_MS;
            if (in.button_at && now - in.button_at <= BUTTON_TWICE_MS) { in.twice = true; in.button_at = 0; } else in.button_at = now;
            break;
        }
        case WP2_GESTURE: { extern void fig__wrist_now(int which); fig__wrist_now(ev.x); } break;
        case WP2_COVER: { extern void fig__lock_now(void); fig__lock_now(); } break;
        case WP2_REPAINT: gfx_invalidate(); break;
        case WP2_HOLD: { extern void fig__power_now(void); in.button_until = 0; fig__power_now(); } break;
        case WP2_PAUSE: bright_restore_at = 0; last_bright = -1; in.paused = true; in.cancel = in.on; in.qn = 0; in.on = false; wp2_pauses++; rtw_pauses++; break;
        // the stock drew over the panel meanwhile (or LVGL refreshed the view): every pixel again, nothing kept
        // the panel on again: a raise of the wrist (with the AOD on, figOS wakes as the AOD ends), a tap or the button
        // the stock read, a popup gone; figOS's own lock ends with it, or the stock's lit panel shows its black
        // (unlocked, the stock asleep without the AOD: the screen-off timer counts from now, not from before it slept)
        case WP2_RESUME: { extern void fig__wake_glance(void); extern void fig__screen_timer_reset(double);
                           fig__wake_glance(); fig__screen_timer_reset(fig_now()); }
                           bright_wake();
                           rtw_resumes++; rtw_resumed_at = wp2_millis(); in.paused = false; gfx_invalidate(); { extern void fig__wake_now(void); fig__wake_now(); } break;
        }
    }
}

// The frame loop's wait between passes (os.c calls it where the simulator paces). A pass that sent nothing (its probe
// matched the panel: a still screen) waits for the next input event or notification, IDLE_MS at most, instead of the
// 33 ms to the next pass: figOS's thread asleep, the stock's threads (BLE, the UI, an OTA) get the CPU. It answers
// false: os.c's own wait follows (1 ms, the pass took longer than a frame), so figOS's other tasks get their turn.
// ponytail: what changes with time alone (a minute, a timer on screen) shows up to IDLE_MS late; os.c's next due
// time handed down here would make it exact
#define IDLE_MS 1000
#define STILL_MS 300                 // still this long before the long wait
// ----- where the CPU goes: the stock's Zephyr threads (docs/recon.md "Thread list", JX402 1.0.0.73: _kernel
// 0x380445B0, list head +0x2C, k_thread next +0x74, name +0x78, s8 prio +0xE, u64 run time +0xC0). Read only; shares
// of the run time between two samples, so its unit doesn't matter. Console `threads` (since the last `threads`) and
// `mem`; a figOS loop that didn't come round for STALL_MS with the screen on logs the threads that ran meanwhile -----
#define THR_MAX 64
#define STALL_MS 1500
typedef struct { int n; uint32_t at; uint32_t t[THR_MAX]; uint64_t rt[THR_MAX]; } thr_snap_t;
static bool thr_ok(uint32_t p) { return p >= 0x2F000000u && p < 0x3A000000u && !(p & 3); }
static void thr_sample(thr_snap_t *s)
{
    s->n = 0;
    s->at = wp2_millis();
    uint32_t p = *(volatile uint32_t *)(0x380445B0u + 0x2C);
    while (thr_ok(p) && s->n < THR_MAX) {                 // (bounded: a thread ending under us can't loop it)
        s->t[s->n] = p;
        s->rt[s->n++] = *(volatile uint64_t *)(p + 0xC0);
        p = *(volatile uint32_t *)(p + 0x74);
    }
}
static void thr_name(uint32_t p, char out[17])
{
    int i = 0;
    for (; i < 16; i++) { char c = *(volatile char *)(p + 0x78 + i); if (c < 32 || c > 126) break; out[i] = c; }
    out[i] = 0;
    if (!i) snprintf(out, 17, "%08lx", (unsigned long)p);
}
// the top `top` threads by their share of the run time from a to b: "@THR" lines (console) or the log
static void thr_report(const thr_snap_t *a, const thr_snap_t *b, int top, bool console)
{
    uint64_t d[THR_MAX], sum = 0;
    for (int i = 0; i < b->n; i++) {
        d[i] = 0;
        for (int j = 0; j < a->n; j++)
            if (a->t[j] == b->t[i] && b->rt[i] >= a->rt[j]) { d[i] = b->rt[i] - a->rt[j]; break; }
        sum += d[i];
    }
    if (!sum) { if (console) printf("@THR no run time counted\n"); return; }
    if (console) printf("@THR %d threads, %lu ms\n", b->n, (unsigned long)(b->at - a->at));
    for (int k = 0; k < top; k++) {
        int m = -1;
        for (int i = 0; i < b->n; i++) if (d[i] && (m < 0 || d[i] > d[m])) m = i;
        if (m < 0) break;
        char nm[17];
        thr_name(b->t[m], nm);
        int prio = *(volatile int8_t *)(b->t[m] + 0xE);
        float pct = 100.0f * (float)d[m] / (float)sum;
        if (console) printf("@THR %5.1f%% %s (prio %d)\n", pct, nm, prio);
        else ESP_LOGW("cpu", "  %5.1f%% %s (prio %d)", pct, nm, prio);
        d[m] = 0;
    }
}
static thr_snap_t *thr_cmd_last, *thr_loop[2];
static void threads_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (!thr_cmd_last && !(thr_cmd_last = heap_caps_calloc(1, sizeof *thr_cmd_last, MALLOC_CAP_SPIRAM))) {
        printf("@ERR threads: no memory\n");
        return;
    }
    thr_snap_t now;
    thr_sample(&now);
    if (!thr_cmd_last->n) printf("@THR counting: send threads again\n");
    else thr_report(thr_cmd_last, &now, a ? atoi(a) : 12, true);
    *thr_cmd_last = now;
}
// `mem`: the heap's totals
static void mem_cmd(const char *a, const char *rest)
{
    (void)a; (void)rest;
    extern size_t wp2_heap_free(void);
    struct mallinfo mi = mallinfo();
    printf("@MEM heap %lu KB: in use %lu KB, free inside %lu KB; never claimed %lu KB\n", (unsigned long)mi.arena / 1024,
           (unsigned long)mi.uordblks / 1024, (unsigned long)mi.fordblks / 1024, (unsigned long)wp2_heap_free() / 1024);
}
// the stock's heap over its floor (STOCK_MIN_FREE, and the services' 48 KB): where a block of RES_MIN or more goes when the arena has none (rtos.c)
uint32_t board_mem_beside_kb(void)
{
    const uint32_t kb = rd32((const uint8_t *)0x3804382C) / 1024;
    return kb > 1024 + 48 + 32 ? kb - (1024 + 48 + 32) : 0;
}
bool board_mem_stats(board_mem_stats_t *out)
{
    if (!out) return false;
    extern size_t wp2_heap_free(void);
    struct mallinfo mi = mallinfo();
    size_t un = wp2_heap_free();
    out->total_kb = (uint32_t)(((size_t)mi.arena + un) / 1024);
    out->used_kb = (uint32_t)((size_t)mi.uordblks / 1024);
    out->free_kb = (uint32_t)(((size_t)mi.fordblks + un) / 1024);
    out->largest_kb = (uint32_t)(un / 1024);
    return true;
}
// every loop round: a gap over STALL_MS with the screen on at both ends is a stall; log it and who ran
static void stall_check(void)
{
    static bool was_locked = true;
    bool locked = fig_locked();
    if (!thr_loop[0]) {
        thr_snap_t *p = heap_caps_calloc(2, sizeof *p, MALLOC_CAP_SPIRAM);
        if (!p) return;
        thr_loop[0] = p; thr_loop[1] = p + 1;
    }
    thr_sample(thr_loop[1]);
    uint32_t gap = thr_loop[1]->at - thr_loop[0]->at;
    static uint32_t pauses_seen;
    bool paused_between = pauses_seen != wp2_pauses;
    pauses_seen = wp2_pauses;
    if (!locked && !was_locked && !paused_between && !in.paused && thr_loop[0]->n && gap > STALL_MS) {
        ESP_LOGW("cpu", "stall: figOS's loop away %lu ms; the CPU meanwhile:", (unsigned long)gap);
        thr_report(thr_loop[0], thr_loop[1], 5, false);
    }
    thr_snap_t *t = thr_loop[0]; thr_loop[0] = thr_loop[1]; thr_loop[1] = t;
    was_locked = locked;
}

bool host_pace(double t_start)
{
    (void)t_start;
    stall_check();
    extern uint32_t wp2_frames, vib_until;
    static uint32_t seen;
    bool still = wp2_frames == seen;
    seen = wp2_frames;
    // (a frame drawn but not sent yet, the panel still reading the one before, isn't a still screen: asleep here, no
    // task of figOS's runs, and an animation froze till the next touch, a second at most)
    static uint32_t movedAt;
    if (!still) movedAt = wp2_millis();
    if (!still || in.on || in.qn || board_top() || vib_until || !gfx_wait_idle(0)) return false;
    // (one pass that changed nothing isn't a still screen yet: a motion holds for a moment, or creeps under a pixel,
    // and asleep here for IDLE_MS it jumped over what came next: the charging ring)
    if (!asleep_now() && wp2_millis() - movedAt < STILL_MS) { wp2_input_poll(33); return false; }
    extern int fig__due_ms(int cap);
    extern int fig__rest_ms(int cap);                   // (the next scroll's pictures are drawn meanwhile: sys/os.c)
    wp2_input_poll(asleep_now() ? (uint32_t)fig__due_ms(SLEEP_POLL_MS) : (uint32_t)fig__rest_ms(IDLE_MS));
    return false;
}

static uint16_t touch_age;
float board_touch_age(void) { return touch_age / 1000.0f; }

// ----- the wrist turned away: the screen off, the other half of raise to wake (on with it). No gyroscope, and the stock
// only has the raise. The pose the watch is read in is taken as it lights; turned 40 degrees from it with the face
// lower, for 300 ms, it sleeps. A pose that isn't face-up never arms it, so looking up at it in bed is left be.
// Console `wristpose`: the reading (flat, face up: z near +1); `wristpose log`: every reading, on and off -----
#define WRIST_SETTLE_MS 500
#define WRIST_AWAY_MS 300
static bool wrist_log;
static void wrist_tick(bool finger_on)
{
    static float ref[3];
    static uint32_t lit, away, last, asked;
    static bool have;
    extern bool fig__may_sleep(void);
    const uint32_t now = wp2_millis();
    if (now - last < 100) return;
    if (now - last > 2000) lit = 0;              // figOS wasn't running: a new look
    last = now;
    if (!asked || now - asked > 2000) {          // Raise to wake's own switch (off with it, and under Do not disturb)
        extern int board_raise_wake(int set), board_dnd(int set);
        wrist_on = board_raise_wake(-1) > 0 && board_dnd(-1) <= 0;
        asked = now | 1;
    }
    if (!wrist_on || in.paused || wp2_ambient() || !fig__may_sleep()) { lit = 0; return; }
    if (!lit) { lit = now | 1; have = false; away = 0; return; }
    float a[3];
    if (!board_accel(&a[0], &a[1], &a[2])) { if (wrist_log) printf("@WRIST no reading\n"); return; }
    const float m = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (wrist_log) printf("@WRIST x %.2f y %.2f z %.2f seen z %.2f\n", a[0], a[1], a[2], have ? ref[2] : 0.0f);
    if (m < 0.7f || m > 1.3f) return;            // swinging: gravity can't be told from the movement
    for (int i = 0; i < 3; i++) a[i] /= m;
    if (now - lit < WRIST_SETTLE_MS) return;
    // ref is the pose it's being looked at in: the most face-up one seen, following only small, slow changes, so
    // a gentle turn away isn't taken for the new way of looking at it
    if (!have || finger_on || a[2] > ref[2] + 0.1f) { memcpy(ref, a, sizeof ref); have = true; away = 0; return; }
    const float like = a[0] * ref[0] + a[1] * ref[1] + a[2] * ref[2];
    if (like < 0.77f && ref[2] > 0.3f && ref[2] - a[2] > 0.3f) {      // turned 40 degrees, the face now lower
        if (!away) away = now | 1;
        else if (now - away >= WRIST_AWAY_MS) {
            extern void fig__lock_now(void);
            if (wrist_log) printf("@WRIST off\n");
            fig__lock_now();
            wp2_sleep_now();
            lit = 0;
        }
    } else {
        away = 0;
        if (like > 0.94f) for (int i = 0; i < 3; i++) ref[i] += (a[i] - ref[i]) * 0.03f;
    }
}
static void wristpose_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && !strcmp(a, "log")) { wrist_log = !wrist_log; printf("@WRIST log %s\n", wrist_log ? "on" : "off"); return; }
    float x = 0, y = 0, z = 0;
    const bool ok = board_accel(&x, &y, &z);
    printf("@WRIST %s x %.2f y %.2f z %.2f (%s)\n", wrist_on ? "on" : "off", x, y, z, ok ? "read" : "no reading");
}
bool board_touch(int *x, int *y)
{
    static int16_t lx, ly;
    touch_age = 0;
    // (a hand over the watch: on the bare face no finger has a button at the rim to tap, main.rs a_finger)
    extern bool fig__face_editing(void), fig__face_chip(void);
    extern int fig__home_page(void);
    extern const fig_screen_t FIG_SCREEN_FACE;
    wp2_rim_free(fig_nav_top() == &FIG_SCREEN_FACE && !fig_nav_moving() && !fig__face_editing() && fig__home_page() == 1 /* FIG_PAGE_FACE */ && !fig__face_chip() &&
                 !fig_dialog_any() && !fig_menu_up());
    if (in.cancel) { in.cancel = false; fig_nav_touch_cancel(); }
    if (in.qn) {
        in.on = in.q[0].on;
        if (in.on) { lx = in.q[0].x; ly = in.q[0].y; }
        touch_age = (uint16_t)(wp2_millis() - in.q[0].ms);
        memmove(in.q, in.q + 1, sizeof in.q[0] * --in.qn);
    }
    if (in.on) { *x = lx; *y = ly; }
    wrist_tick(in.on);
    return in.on;
}
int board_knob_take(void) { int n = in.knob; in.knob = 0; return n; }
bool board_knob_pressed(void) { return false; }
bool board_top_twice(void) { bool t = in.twice; in.twice = false; return t; }
bool board_top(void) { return (int32_t)(in.button_until - wp2_millis()) > 0; }
bool board_bottom(void) { return false; }

// ----- the board -----
int board_pclk_mhz = 40;
int64_t qspi_us_issue, qspi_us_wait;                                 // (gfx.c's frame log reads them)
uint32_t board_caps(void)
{
    return BOARD_CAP_TOUCH | BOARD_CAP_KNOB | BOARD_CAP_TOP | BOARD_CAP_BATTERY | BOARD_CAP_EMISSIVE | BOARD_CAP_IMU |
           BOARD_CAP_HEART | BOARD_CAP_GPS | BOARD_CAP_HEALTH | BOARD_CAP_PHONE | BOARD_CAP_VIBRATE |
           BOARD_CAP_SPEAKER | BOARD_CAP_MIC | BOARD_CAP_POWER_OFF;
}
const char *board_name(void) { return "CMF Watch Pro 2"; }
// ----- emoji: the stock's emoji font, or the pack installed over it (cmf-watch-sdk docs/emoji.md: /NAND:/wp2apps/M.new
// or M.pkg, else the stock 52 in /NAND:C/emoji28.font): the same art figOS's text draws for what its fonts lack. The index stays in
// PSRAM; a glyph's pixels are read when figOS rasterises it (its glyph cache keeps it). Header u32 0, u32 count, 8 zero;
// entries {u32 cp, u16 w, u16 h, u32 offset, u16 advance, u16 y}; 30 x 30 pixels of 3 bytes, little-endian
// alpha << 18 | red << 12 | green << 6 | blue, 6 bits each -----
#define EMOJI_SIDE 30
#define EMOJI_MAX 1024
static const char *emoji_path;
static struct emoji_at { uint32_t cp, off; } *emoji_ix;
static int emoji_n;
static int emoji_find(uint32_t cp)
{
    int lo = 0, hi = emoji_n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (emoji_ix[m].cp == cp) return m;
        if (emoji_ix[m].cp < cp) lo = m + 1; else hi = m - 1;
    }
    return -1;
}
static bool emoji_has(uint32_t cp) { return emoji_find(cp) >= 0; }
static bool emoji_pixels(uint32_t cp, uint32_t *argb)
{
    static uint8_t raw[EMOJI_SIDE * EMOJI_SIDE * 3];
    int i = emoji_find(cp);
    if (i < 0) return false;
    if (wp2_file_io(emoji_path, emoji_ix[i].off, raw, sizeof raw, false) != (int)sizeof raw) {
        // the stock's emoji open renamed M.new to M.pkg meanwhile: the same pack, under its other name
        if (strcmp(emoji_path, "/NAND:/wp2apps/M.new")) return false;
        emoji_path = "/NAND:/wp2apps/M.pkg";
        if (wp2_file_io(emoji_path, emoji_ix[i].off, raw, sizeof raw, false) != (int)sizeof raw) return false;
    }
    for (int k = 0; k < EMOJI_SIDE * EMOJI_SIDE; k++) {
        uint32_t v = raw[k * 3] | raw[k * 3 + 1] << 8 | (uint32_t)raw[k * 3 + 2] << 16;
#define C6(x) ((((x) & 63) << 2) | (((x) & 63) >> 4))
        argb[k] = C6(v >> 18) << 24 | C6(v >> 12) << 16 | C6(v >> 6) << 8 | C6(v);
#undef C6
    }
    return true;
}
static void emoji_load(void)
{
    // M.new first: the stub leaves a checked pack there (an empty one: removed) and only the stock's own emoji font open
    // renames it to M.pkg, which under figOS may never come (the stock draws no text): figOS reads what was installed
    static const char *const PATHS[] = { "/NAND:/wp2apps/M.new", "/NAND:/wp2apps/M.pkg", "/NAND:C/emoji28.font" };
    for (size_t p = 0; p < sizeof PATHS / sizeof PATHS[0] && !emoji_ix; p++) {
        uint32_t head[4];
        int rc = wp2_file_io(PATHS[p], 0, head, sizeof head, false);
        if (p == 0 && rc == 0) p++;                     // an empty M.new: the pack removed, the stock's again
        if (rc != (int)sizeof head) continue;
        uint32_t n = head[1];
        if (head[0] || !n || n > EMOJI_MAX) { ESP_LOGW("emoji", "%s: not an emoji font", PATHS[p]); continue; }
        uint8_t *ix = heap_caps_malloc(n * 16, MALLOC_CAP_SPIRAM);
        emoji_ix = heap_caps_malloc(n * sizeof *emoji_ix, MALLOC_CAP_SPIRAM);
        bool ok = ix && emoji_ix && wp2_file_io(PATHS[p], 16, ix, n * 16, false) == (int)(n * 16);
        emoji_n = 0;
        for (uint32_t i = 0; ok && i < n; i++) {
            const uint8_t *e = ix + i * 16;
            uint32_t cp = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
            uint32_t off = e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;
            bool sq = (e[4] | e[5] << 8) == EMOJI_SIDE && (e[6] | e[7] << 8) == EMOJI_SIDE;
            ok = sq && (!emoji_n || cp > emoji_ix[emoji_n - 1].cp);          // ascending, as the stub checks a pack
            if (ok) emoji_ix[emoji_n++] = (struct emoji_at){ cp, off };
        }
        heap_caps_free(ix);
        if (!ok) { ESP_LOGW("emoji", "%s: bad index", PATHS[p]); heap_caps_free(emoji_ix); emoji_ix = NULL; emoji_n = 0; continue; }
        emoji_path = PATHS[p];
        ESP_LOGI("emoji", "%d from %s", emoji_n, emoji_path);
    }
    static const text_emoji_t SRC = { EMOJI_SIDE, emoji_has, emoji_pixels };
    if (emoji_ix) text_emoji_source(&SRC);
}

void board_init(void)
{
    hold_clock();
    emoji_load();
    fig_console_add("pkg", pkg_cmd);
    fig_console_add("sramtest", sramtest_cmd);
    fig_console_add("fps", fps_cmd);
    fig_console_add("detest", detest_cmd);
    fig_console_add("deblend", deblend_cmd);
    fig_console_add("awake", awake_cmd);
    fig_console_add("drag", drag_cmd);
    fig_console_add("wristpose", wristpose_cmd);
    fig_console_add("de", de_cmd);
    fig_console_add("proof", wp2_proof_cmd);
    gfx_hw_cov = de_cov;
    gfx_hw_blend = de_blend;
    gfx_hw_img565 = de_img565;
    gfx_hw_to565 = de_to565;
    doing_keep();
#ifdef FIG_SPAN_PROF
    fig_console_add("spans", spans_cmd);
#endif
    fig_console_add("diag", diag_cmd);
    { extern void rtw_cmd(const char *, const char *); fig_console_add("rtw", rtw_cmd); }
    fig_console_add("threads", threads_cmd);
    fig_console_add("mem", mem_cmd);
}
int board_led_count(void) { return 0; }
void board_leds(const uint8_t *rgb, int n) { (void)rgb; (void)n; }
void *board_i2c(void) { return NULL; }
// The stock's brightness, ux2sys_set_brightness (0x100E0C24, read in its code): u32 v is one of five levels 0…4 (panel
// values 60, 115, 160, 205, 245), 0x100 automatic, or 0x1000 + a panel value of its own, which figOS's eight steps
// use. It turns automatic off unless v says so. 0x101B9A8B shows v; 0x101B9A85 also saves it as the stock's setting
// (what the stock lights the panel with as it wakes, and at the next start), so that one only gets a level, never
// what figOS dims to and never while the user has automatic on.
static int8_t auto_bright = -1;
static uint32_t bright_level(int pct) { int l = ((pct * 8 + 50) / 100 - 1) * 4 / 7; return (uint32_t)(l < 1 ? 1 : l > 4 ? 4 : l); }
static uint32_t bright_panel(int pct)              // the panel value: figOS's 1…8 at 12.5 % each, straight lines between
{
    static const uint8_t AT[9] = { 10, 30, 56, 82, 108, 136, 166, 205, 245 };
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    int k = pct * 8 / 100, r = pct * 8 % 100;
    return k >= 8 ? AT[8] : (uint32_t)(AT[k] + (AT[k + 1] - AT[k]) * r / 100);
}
// An app asking for the panel at full (the flashlight) goes over automatic brightness. Showing a value of figOS's own
// turns automatic off without saving that, so leaving it only has to show automatic again.
static bool boost;
void board_brightness_boost(bool on)
{
    if (on == boost) return;
    boost = on;
    last_bright = -1;
    if (!on && board_autobright_get() == 1) {
        uint32_t v = 0x100u;
        ((int (*)(uint32_t *))0x101B9A8B)(&v);
    }
}
void board_brightness(int pct)
{
    if (board_autobright_get() == 1 && !boost) return;
    want_pct = pct;
    int panel = (int)bright_panel(pct);
    if (panel == last_bright) return;
    last_bright = panel;
    uint32_t v = 0x1000u | (uint32_t)panel;
    ((int (*)(uint32_t *))0x101B9A8B)(&v);
}
void board_brightness_save(int pct)                // the user's own choice: automatic is over
{
    uint32_t v = bright_level(pct);
    ((int (*)(uint32_t *))0x101B9A85)(&v);
    if (auto_bright != 0) last_bright = -1;
    auto_bright = 0;
    board_brightness(pct);
}
void board_screen(bool on)
{
    screen_want = on;
    screen_apply();
    // figOS's own wish (an alarm) with the panel off: lit as for a notification, notes_poll lets the lock go
    if (on && (in.paused || wp2_ambient()) && !woke) { WAKE_LOCK(); woke = wp2_millis() | 1; }
}
// The panel's refreshes, as the stock's composer counts them (its TE handler 0x101010BC: a byte at its state 0x30027CEC
// +0x104F). A count that stands still (the panel off) is no clock: a second by the timer then.
static uint32_t te_n, te_off;
uint32_t board_te_count(int64_t *t_rise)
{
    static uint8_t was;
    const uint8_t is = peek8(0x30027CEC + 0x104F);
    te_n += (uint8_t)(is - was);
    was = is;
    if (t_rise) *t_rise = 0;
    return te_n;
}
int board_te_period_us(void) { return te_off && (int32_t)(wp2_millis() - te_off) < 0 ? 0 : 16683; }
bool board_te_wait(int waiter, uint32_t n, int timeout_ms)
{
    (void)waiter;
    if (!board_te_period_us()) return false;
    const uint32_t t0 = wp2_millis();
    do {
        if ((int32_t)(board_te_count(NULL) - n) >= 0) return true;
        vTaskDelay(1);
    } while (wp2_millis() - t0 < (uint32_t)timeout_ms);
    te_off = (wp2_millis() + 1000) | 1;
    return false;
}
void board_pmu_longpress(bool on) { (void)on; }
// the AOD: figOS locks and draws its ambient face
bool board_ambient(void)
{
    bool a = wp2_ambient();
    static bool was;
    if (a != was) {
        if (a) {
            last_bright = -1;
            bright_restore_at = 0;
            gfx_invalidate();
        } else {
            extern void fig__wake_glance(void);
            fig__wake_glance();
            gfx_invalidate();
            bright_wake();
        }
        was = a;
    }
    return a;
}
void board_pmu_guard(void) {}
// The stock's own request to turn off ("ux2sys shutdown", what its power menu's button posts): its system task saves what
// it has and cuts the power. The crown turns the watch on again.
void board_power_off(void)
{
    fflush(stdout);
    ((void (*)(void))0x100E0DB1)();
}
int board_battery(bool *usb, bool *charging)
{
    bool charger = false, chg = false;
    int pct = wp2_battery(&charger, &chg);
    if (usb) *usb = charger;
    if (charging) *charging = chg;
    return pct;
}
int board_battery_mv(void) { return 0; }
int board_wake_arm(void) { return 0; }
void board_wake_disarm(void) {}
esp_codec_dev_handle_t board_speaker(void) { return NULL; }
esp_codec_dev_handle_t board_mic(void) { return NULL; }

// ----- the stock's sensors, records and phone (cmf-watch-sdk wp2-core stock.rs and the loader's hr.rs, gps.rs,
// motion.rs, media; docs/recon.md "Heart rate", "GPS", "Motion", "Watch 3 Pro faces"; docs/abi-1.4.md "Music";
// docs/recon-cinder-stage3.md "Weather"). JX402 1.0.0.73 addresses. ux2sys is read and set from figOS's thread, as
// notes_poll's do-not-disturb read does; ponytail: the loader did its sets from the UI tick, move them there (the
// shell's tick) if one ever races the stock -----
#define UX2SYS_SET 0x100E07B9               // (prop, const u32 *in)
#define UX2SYS_GET 0x100E082D               // (prop, out): by value, or a pointer as its first u32
static void prop_set(uint32_t id, uint32_t v) { ((int (*)(uint32_t, const uint32_t *))UX2SYS_SET)(id, &v); }
static uint32_t prop_u32(uint32_t id);
// the stock's raise to wake: ux2sys 0x77 (setter 0x100E1838: user block +0x35, the "handup" algorithm on or off)
int board_raise_wake(int set)
{
    if (set >= 0) prop_set(0x77, set ? 1 : 0);
    return prop_u32(0x77) ? 1 : 0;
}
// the stock's wrist gestures: ux2sys 0x98 (setter 0x100E18CC → 0x100C7698: user block +0x37, the algorithms 51 "handwrist"
// and 50 "handshake" on or off). What each does in the stock's own screens stays as set there (0x8F the turn's, 0x90 the
// shake's: a bit each), and reaches figOS as keys 0x2000_0036 and 0x1000_0036 (firmware/shell/src/main.rs)
int board_gestures(int set)
{
    if (set >= 0) prop_set(0x98, set ? 1 : 0);
    return prop_u32(0x98) ? 1 : 0;
}
// the stock's AOD mode: ux2sys 0x6D (0 Off, 1 Scheduled 0x6F..0x70, 2 Smart); 0x6F=0x70=0 means all-day when scheduled
int board_aod_get(void)
{
    return (int)(prop_u32(0x6D) % 3u);
}
// what the panel shows from figOS's lock until the stock sleeps it: the always-on face when the AOD will be on (0x6E,
// "on now", what the stub reads as the screen sleeps), else black. The last frame stood there before, at its 40 % dim
int board_lock_look(void) { return (prop_u32(0x6E) & 0xFF) ? 2 : 1; }
int board_aod_set(uint8_t mode)
{
    mode %= 3u;
    if (mode == 1) { prop_set(0x6F, 0); prop_set(0x70, 0); }
    prop_set(0x6D, mode);
    return (int)(prop_u32(0x6D) % 3u);
}
// automatic brightness, by the stock's light sensor: ux2sys 0x1A bit 0x100
int board_autobright_get(void)
{
    if (auto_bright < 0) auto_bright = (prop_u32(0x1A) & 0x100u) ? 1 : 0;
    return auto_bright;
}
int board_autobright_set(bool on)
{
    extern int fig_brightness(void);
    int pct = fig_brightness() * 100 / 8;
    last_bright = -1;
    if (on) {
        uint32_t v = 0x100u;
        ((int (*)(uint32_t *))0x101B9A85)(&v);
        auto_bright = 1;
    } else board_brightness_save(pct);
    return auto_bright;
}
// the stock's do-not-disturb all day: ux2sys 0x1C (setter 0x100E13FC: user block 0 + 0xEC; on, it turns raise to
// wake's algorithm off; off, it applies raise to wake's setting again), read where it is kept
int board_dnd(int set)
{
    if (set >= 0) prop_set(0x1C, set ? 1 : 0);
    uint32_t now = 0;
    if (set == -2) ((int (*)(uint32_t *))0x100E16A1)(&now);   // ux2sys 9: on now (all day or its hours)
    return now || *(volatile const uint32_t *)(0x380077F8 + 0xEC) ? 1 : 0;
}
static void prop_get(uint32_t id, void *out) { ((uint32_t (*)(uint32_t, void *))UX2SYS_GET)(id, out); }
static uint32_t prop_u32(uint32_t id) { uint32_t v[2] = { 0, 0 }; prop_get(id, v); return v[0]; }
static uint8_t peek8(uint32_t a) { return *(volatile const uint8_t *)a; }
static void peek(uint32_t a, void *out, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)out)[i] = peek8(a + (uint32_t)i); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
// console `rtw [on|off]`: raise to wake's state as the stock holds it. User block 0 (0x380077F8): +0x35 the setting,
// +0x34 what 0x100C7550 last applied (algorithm 9 on/off), +0x1C a flag that forces it off; i8 0x38048D16 + 9 the
// algorithm's request count (docs/recon.md "Heart rate": per-id counts); PAUSE/RESUME as figOS saw them
void rtw_cmd(const char *a, const char *rest)
{
    (void)rest;
    if (a && (!strcmp(a, "on") || !strcmp(a, "off"))) board_raise_wake(!strcmp(a, "on"));
    printf("@RTW prop77=%lu set35=%u applied34=%u force1c=%u algo9=%d ambient=%d paused=%d pauses=%lu resumes=%lu last_resume=%lums ago\n",
           (unsigned long)prop_u32(0x77), peek8(0x380077F8 + 0x35), peek8(0x380077F8 + 0x34), peek8(0x380077F8 + 0x1C),
           (int)(int8_t)peek8(0x38048D16 + 9), wp2_ambient(), in.paused, (unsigned long)rtw_pauses,
           (unsigned long)rtw_resumes, (unsigned long)(rtw_resumes ? wp2_millis() - rtw_resumed_at : 0));
    // do-not-disturb, which forces it off (setter 0x100E1838, the window check 0x100E0FF0): all day at +0xEC, the
    // timer at +0xF0, its window +0xF4:+0xF8 to +0xFC:+0x100 (u32 hours, minutes); ux2sys 9 the stock's "DND now"
    extern uint32_t wp2_keys(uint32_t *out, uint32_t n);
    uint32_t k[8]; uint32_t nk = wp2_keys(k, 8);
    printf("@RTW keys (newest first):");
    for (uint32_t i = 0; i < nk; i++) printf(" %08lx", (unsigned long)k[i]);
    printf("\n");
    uint8_t b[0x18]; peek(0x380077F8 + 0xEC, b, sizeof b);
    uint32_t dnd = 0; ((int (*)(uint32_t *))0x100E16A1)(&dnd);
    printf("@RTW dnd_now=%lu all_day=%lu timer=%lu window=%02lu:%02lu-%02lu:%02lu\n", (unsigned long)dnd,
           (unsigned long)le32(b), (unsigned long)le32(b + 4), (unsigned long)le32(b + 8), (unsigned long)le32(b + 12),
           (unsigned long)le32(b + 16), (unsigned long)le32(b + 20));
}

// Motion: the STK8321's batches the stock takes five times a second from boot (it counts steps with them), read where
// its driver leaves them; figOS starts and stops nothing. The newest sample, as the stock converts it: 12 bits
// left-aligned, 4096 a g; the axes Android's (the SDK's motion-probe rolls right on a Watch 3 Pro; not yet checked on a
// Pro 2: Level's bubble, AGENTS.md "Sensors"). No gyroscope on this model.
#define MOTION_DESC 0x380110E8              // u32 header 0x00280100, u16 sample size, u16 count, u32 samples, u32, u32 ms
bool board_imu_present(void) { return true; }
void board_imu_power(bool on) { (void)on; }
bool board_imu_read(float a[3], float g[3])
{
    for (int tries = 0; tries < 3; tries++) {   // the driver fills the other half meanwhile: a descriptor that moved is read again
        uint8_t d[20], d2[20], s[6];
        peek(MOTION_DESC, d, sizeof d);
        uint32_t ptr = le32(d + 8), size = d[4] | d[5] << 8, count = d[6] | d[7] << 8;
        if (le32(d) != 0x00280100 || size != 6 || count < 1 || count > 5 || ptr < 0x2FF00000 || ptr >= 0x38800000) return false;
        peek(ptr + (count - 1) * 6, s, sizeof s);
        peek(MOTION_DESC, d2, sizeof d2);
        if (memcmp(d, d2, sizeof d)) continue;
        float r[3];
        for (int i = 0; i < 3; i++) r[i] = (float)((int16_t)(s[2 * i] | s[2 * i + 1] << 8) & ~0xF) / 4096.0f;   // g
        const float screen[3] = { r[1], r[0], -r[2] };
        extern void fig__imu_chip_from_screen(const float screen[3], float chip[3]);
        fig__imu_chip_from_screen(screen, a);            // imu.c maps it back to the screen's axes
        g[0] = g[1] = g[2] = 0;
        return true;
    }
    return false;
}
// Falls: the samples of each batch, its size in g, kept for the app. A batch is replaced after 200 ms, so while a fall is
// watched for the poll comes round at least every SHOCK_POLL_MS, the screen off too (the peek itself takes microseconds).
// An arm that lies still (a table, sleep) can't be falling: after STILL_MS of it the poll looks once in SHOCK_REST_MS for it to move.
static struct { bool on; uint32_t ms, moved; int n; float *g; } shock;
#define SHOCK_KEEP 64
#define SHOCK_STILL_G 0.03f
#define SHOCK_STILL_MS 20000
#define SHOCK_REST_MS 1000
static bool shock_on(void) { return shock.on; }
static int32_t shock_step(void) { return wp2_millis() - shock.moved < SHOCK_STILL_MS ? SHOCK_POLL_MS : SHOCK_REST_MS; }
void board_shock_watch(bool on)
{
    if (on && !shock.g) shock.g = heap_caps_malloc(SHOCK_KEEP * sizeof *shock.g, MALLOC_CAP_SPIRAM);
    shock.on = on && shock.g;
    shock.moved = wp2_millis();
    shock.n = 0;
}
static void shock_poll(void)
{
    if (!shock.on) return;
    uint8_t d[20], d2[20], s[30];
    peek(MOTION_DESC, d, sizeof d);
    uint32_t ptr = le32(d + 8), size = d[4] | d[5] << 8, count = d[6] | d[7] << 8;
    if (le32(d + 16) == shock.ms || le32(d) != 0x00280100 || size != 6 || count < 1 || count > 5 || ptr < 0x2FF00000 || ptr >= 0x38800000) return;
    peek(ptr, s, count * 6);
    peek(MOTION_DESC, d2, sizeof d2);
    if (memcmp(d, d2, sizeof d)) return;                 // (it moved meanwhile: the next pass reads the new one)
    shock.ms = le32(d + 16);
    float lo = 99, hi = 0;
    for (uint32_t k = 0; k < count; k++) {
        float q = 0;
        for (int i = 0; i < 3; i++) { float v = (float)((int16_t)(s[6 * k + 2 * i] | s[6 * k + 2 * i + 1] << 8) & ~0xF) / 4096.0f; q += v * v; }
        if (shock.n == SHOCK_KEEP) memmove(shock.g, shock.g + 1, (size_t)--shock.n * sizeof *shock.g);
        q = sqrtf(q);
        lo = fminf(lo, q); hi = fmaxf(hi, q);
        shock.g[shock.n++] = q;
    }
    static float was;                                    // (slow turns too: this batch against the last)
    if (hi - lo > SHOCK_STILL_G || fabsf(hi - was) > SHOCK_STILL_G) shock.moved = wp2_millis();
    was = hi;
}
int board_shock_read(float *g, int max)
{
    int n = shock.n < max ? shock.n : max;
    memcpy(g, shock.g, (size_t)n * sizeof *g);
    shock.n -= n;
    memmove(shock.g, shock.g + n, (size_t)shock.n * sizeof *g);
    return n;
}
bool board_accel(float *ax, float *ay, float *az)
{
    float a[3], g[3];
    if (!board_imu_read(a, g)) { *ax = *ay = 0; *az = 1; return false; }
    *ax = a[0]; *ay = a[1]; *az = a[2];
    return true;
}

// Heart rate: ux2sys 2 (change_hr_mode) as the stock heart view sets it. The stock counts starts and stops, so one of
// each per hold; a measurement the stock already runs (its heart view, a workout: the owner byte) is only read.
#define PROP_HR_MODE 0x02
#define HR_WEAR 0x3804B30C                  // u8: on the wrist
#define HR_OWNER 0x3804B30F                 // u8: 0 none, 1 the heart view or an app, 2 a workout
#define HR_BPM 0x3804B310                   // u8: the latest bpm, 0 none
static bool hrHeld;
void board_hr_power(bool on)
{
    if (on && !hrHeld && !peek8(HR_OWNER)) { *(volatile uint8_t *)HR_BPM = 0; prop_set(PROP_HR_MODE, 1); hrHeld = true; }
    else if (!on && hrHeld) { prop_set(PROP_HR_MODE, 0); hrHeld = false; }
}
int board_hr_read(bool *worn) { *worn = peek8(HR_WEAR) != 0; return *worn ? peek8(HR_BPM) : 0; }

// GPS: ux2sys 0x63 = 1, the workouts' mode; the stock keeps no count (last writer wins), so one it runs is only read.
// The NMEA parser's block: f64 lat +0x38, lon +0x40, f32 altitude +0x48, u32 fix quality +0x4C, satellites +0x50,
// cleared and refilled at each GGA: read until two copies agree. Never logged.
#define PROP_GPS_MODE 0x63
#define GPS_STATE 0x380443F4                // u8 [1]: the mode in force (0 off)
#define GPS_INFO 0x38016C40
static bool gpsHeld;
void board_gps_power(bool on)
{
    if (on && !gpsHeld && !peek8(GPS_STATE + 1)) { prop_set(PROP_GPS_MODE, 1); gpsHeld = true; }
    else if (!on && gpsHeld) { prop_set(PROP_GPS_MODE, 0); gpsHeld = false; }
}
bool board_gps_read(fig_gps_t *out)
{
    uint8_t a[0x58], b[0x58];
    peek(GPS_INFO, a, sizeof a);
    for (int i = 0; i < 3; i++) { peek(GPS_INFO, b, sizeof b); if (!memcmp(a, b, sizeof a)) break; memcpy(a, b, sizeof a); }
    double lat, lon;
    float alt;
    memcpy(&lat, a + 0x38, 8); memcpy(&lon, a + 0x40, 8); memcpy(&alt, a + 0x48, 4);
    uint32_t fix = le32(a + 0x4C), sats = le32(a + 0x50);
    *out = (fig_gps_t){ .fix = fix != 0 && lat == lat && lon == lon, .lat = lat, .lon = lon, .alt_m = alt == alt ? alt : 0,
                        .sats = sats > 99 ? 99 : (int)sats };
    return true;
}

// The day's records, as the stock's own views and DataPulse's panels read them (wp2-core wfproc.rs): ux2sys 0x15 the
// day's totals (steps +0, exercise minutes +0x198, kcal +0x1A4, metres +0x1A8, u8 stand hours +0x1B0; each hour from
// +0x18, 16 B: steps, kcal, metres, u8 minutes, u8 stand: the steps view 0x10082E80, the calories view 0x1008186A, the
// exercise view 0x10083434, the stand view 0x100827E4, the hour's sums 0x100E69F8) and 0x33 the goals (steps +0, kcal
// +8, minutes +0xC, u8 stand +0x18: the rings 0x10081AA4; the goal check 0x100C9BD4 compares each with its total), by
// value; by pointer 0x0D heart rate (4 B an hour from +0x120: two half hours, max then min; the day's max +0x180, min
// +0x181), 0x17 SpO2 and 0x80 stress (2 B an hour, max then min, from +0x30 and +0x31), 0x16 sleep (valid +0x5E, start and end +0x64, +0x68, stages {u8 kind, u32 s}
// 8 B each from +0x6C, count +0x1FC). Hour h is h:00 local.
static const uint8_t *history(uint32_t id) { uint32_t p = prop_u32(id); return p >= 0x30000000 && p < 0x38800000 ? (const uint8_t *)p : NULL; }
// What the stock measures by itself, as its phone app switches it (command 0x9B, 0x100D5114): the user block's byte, then the
// function that starts or stops its timer. Heart rate through ux2sys 0x99 (0x100E24E4: +0x38 and +0x55, every 5
// minutes); oxygen +0x39 and stress +0x64, every half hour. figOS keeps the user's choice and sets it again at each start
// (sys/health_set.c), so nothing of the stock's is written to flash for it.
#define USER_BLOCK 0x380077F8
int board_health_auto(int kind, int set)
{
    static const struct { uint8_t at; uint32_t on, off; } A[3] = { { 0x38, 0, 0 }, { 0x39, 0x100E6E49, 0x100E70B1 }, { 0x64, 0x100E82B1, 0x100E8275 } };
    if ((unsigned)kind > 2) return -1;
    volatile uint8_t *b = (volatile uint8_t *)(USER_BLOCK + A[kind].at);
    if (*b > 1) return -1;                             // (not what it was found to be)
    if (set < 0 || (set != 0) == *b) return *b;
    if (kind == 0) prop_set(0x99, set ? 1 : 0);
    else { *b = set ? 1 : 0; ((void (*)(void))(set ? A[kind].on : A[kind].off))(); }
    return *b;
}
// The goals (ux2sys 0x33's block, the user block's +0x10C: steps, metres, kcal, minutes, …, u8 stand at +0x18), which its
// phone app writes and its goal check reads
void board_health_goals(const int goal[4])
{
    volatile uint32_t *g = (volatile uint32_t *)(USER_BLOCK + 0x10C);
    if (g[0] > 200000 || g[2] > 20000 || g[3] > 1440) return;
    if (goal[0] > 0) g[0] = (uint32_t)goal[0];
    if (goal[1] > 0) g[2] = (uint32_t)goal[1];
    if (goal[2] > 0) g[3] = (uint32_t)goal[2];
    if (goal[3] > 0) *(volatile uint8_t *)&g[6] = (uint8_t)goal[3];
}
int board_health_age(void) { uint32_t a = *(volatile uint32_t *)(USER_BLOCK + 0x104); return a < 120 ? (int)a : 0; }
// The night: u8 0x38002929 1 while the stock's sleep algorithm has the user asleep (6: not), 0x38048D07 it runs at all; algo_sleep_forced_exit
// 0x100CA910 ends it and has the night stored (as the watch taken off does, 0x101B9B26): by a message to the algorithms' thread, as
// starting the heart rate does, so from any thread. It looks at both itself, and does nothing twice in 5 s
bool board_sleep_counting(void) { return peek8(0x38048D07) == 1 && peek8(0x38002929) == 1; }
void board_sleep_end(void) { ((void (*)(void))0x100CA911)(); }
static uint8_t lo_of(uint8_t a, uint8_t b) { return !a ? b : !b ? a : a < b ? a : b; }
bool board_health(fig_health_day_t *day, fig_sleep_t *sleep)
{
    if (day) {
        static uint32_t buf[0x1F4 / 4];   // (figOS's thread only)
        memset(day, 0, sizeof *day);
        prop_get(0x33, buf); day->steps_goal = (int)buf[0]; day->kcal_goal = (int)buf[2];
        day->active_goal = (int)buf[3]; day->stand_goal = (int)(buf[6] & 0xFF);
        prop_get(0x15, buf); day->kcal = (int)buf[0x1A4 / 4];
        day->steps = (int)buf[0]; day->dist_m = (int)buf[0x1A8 / 4];
        day->active_min = (int)buf[0x198 / 4]; day->stand = (int)(buf[0x1B0 / 4] & 0xFF);
        for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
            const uint32_t *v = buf + 6 + 4 * i;
            day->steps_h[i] = (uint16_t)(v[0] < 0xFFFF ? v[0] : 0xFFFF); day->kcal_h[i] = (uint16_t)(v[1] < 0xFFFF ? v[1] : 0xFFFF);
            day->active_h[i] = (uint8_t)v[3]; day->stand_h[i] = (uint8_t)(v[3] >> 8);
        }
        const uint8_t *h = history(0x0D);
        if (h) {
            day->hr_max = h[0x180]; day->hr_min = h[0x181];
            day->hr_last = h[0x183];      // the latest: the heart view's callback writes it (0x100E3372) and the 5-minute background one (0x100E63C8)
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
                const uint8_t *v = h + 0x120 + 4 * i;
                day->hr_hi[i] = v[0] > v[2] ? v[0] : v[2];
                day->hr_lo[i] = lo_of(v[1], v[3]);
            }
        }
        if ((h = history(0x17))) {
            int n = h[0x6C] | h[0x6D] << 8;            // half hours so far: the newest is the latest reading
            day->spo2_last = n >= 1 && n <= 48 ? h[n - 1] : 0;
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) {
                day->spo2_hi[i] = h[0x30 + 2 * i]; day->spo2_lo[i] = lo_of(h[0x31 + 2 * i], h[0x30 + 2 * i]);
                for (int k = 2 * i; k < 2 * i + 2; k++) {     // the half hours' latest: all a background test writes (0x100E70F8)
                    if (h[k] > day->spo2_hi[i]) day->spo2_hi[i] = h[k];
                    day->spo2_lo[i] = lo_of(day->spo2_lo[i], h[k]);
                }
            }
        }
        if ((h = history(0x80))) {
            uint32_t last = le32(h + 0x68);            // (the stock's own screen reads it, 0x101B30EA)
            day->stress_last = last <= 99 ? (int)last : 0;
            for (int i = 0; i < FIG_HEALTH_HOURS; i++) { day->stress_hi[i] = h[0x31 + 2 * i]; day->stress_lo[i] = lo_of(h[0x32 + 2 * i], h[0x31 + 2 * i]); }
        }
    }
    if (sleep) {
        memset(sleep, 0, sizeof *sleep);
        const uint8_t *d = history(0x16);
        int n = d ? (d[0x1FC] | d[0x1FD] << 8) : 0;
        uint32_t t0 = d ? le32(d + 0x64) : 0, t1 = d ? le32(d + 0x68) : 0;
        if (d && d[0x5E] && n > 0 && n <= FIG_SLEEP_STAGES && t1 > t0 && (t1 - t0) <= 86400u) {
            sleep->valid = true; sleep->start = t0; sleep->end = t1; sleep->n = n;
            for (int i = 0; i < n; i++) {
                uint32_t s = le32(d + 0x70 + 8 * i);
                sleep->stage[i].kind = d[0x6C + 8 * i] & 3;
                sleep->stage[i].seconds = s <= 86400u ? s : 0;
            }
        }
    }
    return true;
}

// A measurement, as the stock's own screens run it. Oxygen: ux2sys 4 = 1 clears the last value and starts algorithm 100,
// 0 stops it (0x100E2558); the value comes to the record's +0x68. Stress: 0x81 = 1 (once), 0x7F = 1 (0x100ADBE4), both 0
// after; u32 0x3801D32C turns 1 with a result, u8 0x2FFB481C is the test running: it ends on every outcome (0x100EDC8C).
#define PROP_SPO2 0x04
#define PROP_STRESS 0x7F
#define PROP_STRESS_ONCE 0x81
#define STRESS_OK 0x3801D32C
#define STRESS_RUN 0x2FFB481C
void board_measure(fig_measure_t what, bool on)
{
    if (what == FIG_MEASURE_SPO2) { prop_set(PROP_SPO2, on); return; }
    if (on) { *(volatile uint32_t *)STRESS_OK = 0; prop_set(PROP_STRESS_ONCE, 1); prop_set(PROP_STRESS, 1); }
    else { prop_set(PROP_STRESS, 0); prop_set(PROP_STRESS_ONCE, 0); }
}
int board_measure_read(fig_measure_t what)
{
    const uint8_t *h = history(what == FIG_MEASURE_SPO2 ? 0x17 : 0x80);
    if (!h) return -1;
    int v = (int)le32(h + 0x68);
    if (what == FIG_MEASURE_SPO2 ? v > 0 && v <= 100 : *(volatile uint32_t *)STRESS_OK == 1 && v > 0 && v <= 99) return v;
    if (!peek8(HR_WEAR)) return -2;
    return what == FIG_MEASURE_STRESS && !peek8(STRESS_RUN) ? -1 : 0;
}

// The phone's music: ux2sys 0x31 linked, 0x4C media available, 0x4D playing, 0x4F title [0..0x40] and artist
// [0x41..0x81]; 0x4E a command (1 play, 2 pause, 3 previous, 4 next, 5 and 6 the phone's volume), sent only when
// linked with media, as the stock's music view does.
bool board_media(fig_media_t *out)
{
    if (!wp2_phone_link() || !prop_u32(0x4C)) return false;
    static char info[0x82];               // (figOS's thread only)
    memset(info, 0, sizeof info);
    prop_get(0x4F, info);
    info[0x40] = info[0x81] = 0;
    *out = (fig_media_t){ .available = true, .playing = prop_u32(0x4D) != 0 };
    snprintf(out->title, sizeof out->title, "%s", info);
    snprintf(out->artist, sizeof out->artist, "%s", info + 0x41);
    utf8_cut(out->title, sizeof out->title);
    utf8_cut(out->artist, sizeof out->artist);
    return true;
}
bool board_media_cmd(fig_media_cmd_t cmd)
{
    if (!wp2_phone_link() || !prop_u32(0x4C)) return false;
    prop_set(0x4E, (uint32_t)cmd);        // (fig_media_cmd_t's values are the stock's)
    return true;
}

// The phone's forecast: ux2sys 0x14, a 0x1B0 B copy. Per day d (0 today) at 0x14·d: the code +0x0C, now +0x10 and two
// more temperatures +0x14, +0x18 (i32 °C; which is the high isn't known: the larger is); 24 hours from +0x98 of
// {i32 °C, u8 code} (0xFF: none), the first one the hour after reception (+2); the city +0x158 (32 B, empty: none);
// sunrise and sunset +0x178, +0x17C (UTC). Zeroed at midnight until the phone sends again.
bool board_weather(fig_weather_t *out)
{
    static uint8_t d[0x1B0];              // (figOS's thread only)
    prop_get(0x14, d);
    if (!d[0x158]) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->city, d + 0x158, 32);
    out->city[32] = 0;
    utf8_cut(out->city, sizeof out->city);
    out->temp_c = (int32_t)le32(d + 0x10);
    out->code = d[0x0C] <= 0x1A ? d[0x0C] : 0;
    out->first_hour = (d[2] + 1) % 24;
    for (int i = 0; i < FIG_WEATHER_HOURS; i++) {
        int32_t t = (int32_t)le32(d + 0x98 + 8 * i);
        out->hour[i].temp_c = t == 0xFF ? FIG_WEATHER_NONE : t;
        out->hour[i].code = d[0x9C + 8 * i] <= 0x1A ? d[0x9C + 8 * i] : 0;
    }
    for (int k = 0; k < FIG_WEATHER_DAYS; k++) {
        const uint8_t *r = d + 0x14 * k;
        int32_t a = (int32_t)le32(r + 0x14), b = (int32_t)le32(r + 0x18);
        bool none = !r[0x0C];
        out->day[k].lo_c = none ? FIG_WEATHER_NONE : a < b ? a : b;
        out->day[k].hi_c = none ? FIG_WEATHER_NONE : a < b ? b : a;
        out->day[k].code = r[0x0C] <= 0x1A ? r[0x0C] : 0;
    }
    out->sunrise = le32(d + 0x178);
    out->sunset = le32(d + 0x17C);
    return true;
}

// The motor: duty at the stock PWM (~31 Hz); wp2_input_poll turns it off at vib_until, figOS paused or not
void board_vibrate(float strength, int ms)
{
    extern uint32_t vib_until;
    wp2_vibrate((uint16_t)(strength * 1000));
    vib_until = wp2_millis() + (uint32_t)ms;
    if (!vib_until) vib_until = 1;
}

// ----- the panel: view 16's surface. figOS's RGB888 frame goes to the panel as is (the LCDC converts it), so there is
// no RGB565 path, no band and no copy here. -----
static struct host_panel { int dummy; } the_panel;
static struct host_panel_io { int dummy; } the_io;

esp_lcd_panel_handle_t board_lcd(void) { return &the_panel; }
esp_lcd_panel_io_handle_t board_lcd_io(void) { return &the_io; }
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int cmd, const void *param, size_t size)
{
    (void)io; (void)cmd; (void)param; (void)size;
    return ESP_OK;
}

static bool post_frame(const uint8_t *f, int x0, int y0, int x1, int y1)
{
    int rc;
    while ((rc = wp2_present_rgb(f, x0, y0, x1 - 1, y1 - 1)) == 1) vTaskDelay(1);
    while (rc == 0 && wp2_rgb_busy()) vTaskDelay(1);
    return true;
}
// returns once the frame may be written again; paused, it is dropped (the resume repaints)
bool board_lcd_frame(const uint8_t *f, int x0, int y0, int x1, int y1)
{
    extern uint32_t wp2_frames;
    wp2_frames++;
    hold_clock();
    if ((x1 - x0) * (y1 - y0) <= FIG_W * FIG_H / 2) return post_frame(f, x0, y0, x1, y1);
    if (settling) settling = false;                      // (this is it)
    else if (wp2_millis() - acted_at < 3000) settle_at = (wp2_millis() + SETTLE_MS) | 1;
    return post_frame(f, x0, y0, x1, y1);
}

// a transition: the composer moves the two pictures at each vsync (firmware/motion.rs, stub/src/fx.rs)
bool board_moves(void) { return true; }
void board_move(uint8_t *top, uint8_t *under, board_move_t how, float out, float speed, const float from[3])
{
    hold_clock();
    wp2_move(top, under, how, (int32_t)(out * 65536), (int32_t)(speed * 65536), (int32_t[3]){ (int32_t)from[0], (int32_t)from[1], (int32_t)from[2] });
}
bool board_move_over(const uint8_t *px, int x0, int y0, int x1, int y1) { return wp2_move_over(px, (uint32_t)x0, (uint32_t)y0, (uint32_t)x1, (uint32_t)y1); }
bool board_move_over_busy(const uint8_t *px) { return wp2_move_over_busy(px); }
// frames one after another (the same hooks). The waits end by themselves when a popup takes the glass; 300 ms: the panel off
bool board_bands(void)
{
    if (!de_ready()) return false;
    if (!img565_state) img565_try();                   // (what the engine calls RGB565)
    return img565_state > 0;
}
uint32_t board_hw_timeouts(void) { return wp2_de_timeouts(); }
bool board_live_lost(void) { return wp2_live_lost(); }
void board_live_flat(void)
{
    const uint32_t t = wp2_millis();
    for (bool first = true; !wp2_live_flat(first) && wp2_millis() - t < 100; first = false) vTaskDelay(1);
}
bool board_live_frame(const uint8_t *f, const board_bands_t *s)
{
    extern uint32_t wp2_frames;
    uint32_t t = wp2_millis();
    hold_clock();
    while (wp2_live_due() && wp2_millis() - t < 300) vTaskDelay(1);
    if (!wp2_live_frame(f, s ? s->b : NULL, s ? (uint32_t)s->n : 0, img565_fmt)) return false;
    wp2_frames++;
    while (wp2_live_read() && wp2_millis() - t < 300) vTaskDelay(1);
    return true;
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0, int x1, int y1, const void *data)
{
    (void)p; (void)x0; (void)y0; (void)x1; (void)y1; (void)data;
    return ESP_OK;
}

void board_lcd_sync(void) {}

// ----- power: the stock owns sleep and the panel; figOS's frame loop just waits -----
void pm_init(void) {}
bool pm_enabled(void) { return true; }   // os.c sleep_locked: waits for the next due time or an input event
void pm_screen(bool on) { (void)on; }
void pm_busy(pm_busy_t what, bool on) { (void)what; (void)on; }
bool pm_awake(void) { return true; }
// blocks on the bridge's events up to ms (-1: none due; a second at most, then the loop looks again)
bool pm_wait(int ms) { wp2_input_poll(in.qn ? 1 : ms < 0 || ms > 1000 ? 1000 : ms < 1 ? 1 : ms); return false; }
void pm_kick(void) {}
int64_t pm_woken_at(void) { return 0; }
void pm_sleep_stats(int64_t *us, uint32_t *n) { if (us) *us = 0; if (n) *n = 0; }
void pm_log(char what, float a, float b) { (void)what; (void)a; (void)b; }
int64_t pm_log_due(void) { return INT64_MAX; }

// ----- audio: the speaker and the mic through the shell (firmware/shell/src/audio.rs). Nothing here blocks: what
// plays waits in OUT and audio_pump, on figOS's thread in wp2_input_poll, hands it on as the shell's ring takes it;
// what's recorded is taken from the shell's ring the same way. -----
#define OUT_MAX (AUDIO_RATE * 2)                // 2 s of sound or speech waiting (PSRAM)
#define OUT_IDLE_MS 1500                         // the track closed this long after the last sound
// A recording is made the phone's ADPCM as it comes (core/voice_clip.c): 4 KB a second in blocks of their own. As
// samples it was one piece of 480 or 960 KB, which with a few apps' memory in pieces was never free.
#define MIC_LIFT 4                              // this mic's speech peaks near 4,000 of 32,767; the phone does the rest
#define RAW_MAX 16384                           // samples as read, kept until it's sure how many channels they are
static int16_t *out, *raw;
static voice_clip_t *rec;
static size_t outN, outAt, rawN, rawMax;
static uint32_t outLast, recAt;
static bool trackOpen, speechOn, recOn, micPending;
static mic_t mic;                                // what the recorder gives (mic.h)
static bool micSure, micTwo;                     // its channels are known; they were two before (since the start)
#define MIC_TRIES 3                              // a recorder that can't be made, or gives nothing for a second, is made again
#define MIC_SILENT_MS 1000
static int micTries;
static float liveLevel = -1;

static float level(const int16_t *s, size_t n)  // (core/audio.c's: speech's −45…−10 dBFS as 0…1)
{
    float sum = 0;
    for (size_t i = 0; i < n; i++) sum += (float)s[i] * s[i];
    float v = (20 * log10f(sqrtf(sum / (n ? n : 1)) / 32768.0f + 1e-6f) + 45) / 35;
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

static bool out_room(size_t n)                   // OUT taken back when played out; false: no room
{
    if (!out && !(out = heap_caps_malloc(OUT_MAX * sizeof *out, MALLOC_CAP_SPIRAM))) return false;
    if (outAt == outN) outAt = outN = 0;
    return outN + n <= OUT_MAX;
}

// core/audio.c's sounds: each note a sine with an 8 ms attack and an exponential decay, 30 ms between notes
static const struct { float f, d; } NOTES[FIG_SFX_COUNT][3] = {
    [FIG_SFX_CLICK] = { { 1400, 0.025f } }, [FIG_SFX_START] = { { 660, 0.05f }, { 990, 0.07f } },
    [FIG_SFX_SUCCESS] = { { 740, 0.06f }, { 1110, 0.10f } }, [FIG_SFX_FAILURE] = { { 300, 0.09f }, { 220, 0.12f } },
    [FIG_SFX_ARMED] = { { 1800, 0.02f } }, [FIG_SFX_NOTIFY] = { { 880, 0.07f }, { 880, 0.07f } },
    [FIG_SFX_ALARM] = { { 1046, 0.08f }, { 1319, 0.08f }, { 1568, 0.16f } },
};
// The volume is figOS's own, in the samples: the stock's track volume (AUDIO_TRACK_SET_VOLUME) left the sound as loud
// at every setting on the watch, so the track runs at full and each sample is scaled, on a square law (10 % ≈ -40 dB)
static float outGain = 0.49f;                   // (70 %, the default)
void audio_volume(int pct)
{
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    outGain = (pct / 100.0f) * (pct / 100.0f);
    wp2_audio_volume(pct ? 100 : 0);
}
void wp2_sfx_sound(int kind, float gain)        // (stubs.c fig_sfx: the motor too)
{
    if (recOn || speechOn || (unsigned)kind >= FIG_SFX_COUNT || !out_room(0)) return;
    outAt = outN = 0;                            // a new sound cuts what's left of the last
    const float peak = 0.12f * 32767 * gain * outGain, k = logf(0.0001f / 0.12f);
    for (int n = 0; n < 3 && NOTES[kind][n].f > 0; n++) {
        float f = NOTES[kind][n].f, d = NOTES[kind][n].d;
        int len = (int)(d * AUDIO_RATE), total = (int)((d + 0.03f) * AUDIO_RATE);
        if (!out_room(total)) break;
        for (int j = 0; j < total; j++) {
            float t = (float)j / AUDIO_RATE;
            float env = t < 0.008f ? expf(k * (1 - t / 0.008f)) : expf(k * (t - 0.008f) / (d - 0.008f));
            out[outN++] = j < len ? (int16_t)(sinf(2 * FIG_PI * f * t) * peak * env) : 0;
        }
    }
}

static void mic_line(const char *what, float gain)      // one line for the companion's log: how the mic did, never what it heard
{
    char b[96];
    int n = snprintf(b, sizeof b, "@MIC %s: %u ms, %d ch, %u B/s, gain %d.%d, try %d", what, rec ? (unsigned)(rec->samples / (AUDIO_RATE / 1000)) : 0u,
                     mic.stereo ? 2 : 1, (unsigned)mic.best, (int)gain, (int)(gain * 10) % 10, micTries);
    ESP_LOGI("audio", "%s", b);
    if (board_companion_link()) cp_send(b, n);
}

static void mic_again(uint32_t now, const char *why)
{
    wp2_mic(false);
    if (micTries < MIC_TRIES) { micPending = true; recAt = now + 100; return; }     // (the shell closes it on its next tick)
    ESP_LOGW("audio", "the mic could not start: %s", why);
    mic_line(why, 0);
    recOn = false; liveLevel = -1;
    heap_caps_free(raw); raw = NULL;
    vc_free(rec); rec = NULL;
}

static void rec_take(uint32_t now, bool last)
{
    int k = wp2_mic_read(raw + rawN, ((rawMax - rawN) & ~(size_t)1) * 2);
    if (k < 0) { if (!last) mic_again(now, "refused"); return; }
    if (!mic.total && !k) { if (!last && now - recAt >= MIC_SILENT_MS) mic_again(now, "gives nothing"); return; }
    size_t n = (size_t)k / 2;
    if (n) liveLevel = mic_meter(liveLevel, mic_dbfs(raw + rawN, n, mic.stereo ? 2 : 1));
    rawN += n;
    if (mic_count(&mic, (uint32_t)k, now, last)) micSure = micTwo = true;
    if (!micSure && rawN + 1 < rawMax && !last) return;                  // (one channel fills it in a second)
    micSure = true;
    size_t left = mic.stereo ? rawN & 1 : 0;                             // (half a pair waits for the other)
    int16_t half = left ? raw[rawN - 1] : 0;
    vc_add(rec, raw, mic.stereo ? mic_ch0(raw, raw, rawN) : rawN);
    if (left) raw[0] = half;
    rawN = left;
}

static void audio_pump(void)
{
    uint32_t now = wp2_millis();
    if (micPending && (int32_t)(now - recAt) >= 0) { micPending = false; micTries++; wp2_mic(true); recAt = now; }
    if (recOn && !micPending) rec_take(now, false);
    if (outAt < outN) {
        int k = wp2_audio_write(out + outAt, (outN - outAt) * 2);
        if (k < 0) { ESP_LOGW("audio", "the speaker could not start"); outAt = outN; wp2_audio_close(); return; }
        if (speechOn && k) liveLevel = level(out + outAt, k / 2);
        outAt += k / 2;
        trackOpen = true;
        outLast = now;
    } else if (trackOpen && !speechOn && !wp2_audio_queued() && now - outLast > OUT_IDLE_MS) {
        trackOpen = false;
        wp2_audio_close();
        heap_caps_free(out);                     // (64 KB, made again at the next sound)
        out = NULL; outAt = outN = 0;
    }
}
static bool audio_busy(void) { return outAt < outN || recOn || (trackOpen && wp2_audio_queued()); }

void audio_init(void) {}
void audio_rec_start(bool chime)
{
    if (recOn) return;
    // Two channels already seen: a tenth of a second at a time is enough
    vc_free(rec);
    rec = vc_new(MIC_LIFT);
    for (rawMax = micTwo ? RAW_MAX / 4 : RAW_MAX; rec && !raw; rawMax /= 2)
        if ((raw = heap_caps_malloc(rawMax * sizeof *raw, MALLOC_CAP_SPIRAM)) || rawMax <= RAW_MAX / 4) break;
    if (!rec || !raw) {
        ESP_LOGW("audio", "no memory for a recording");
        vc_free(rec); rec = NULL;
        return;
    }
    // The speaker gives way first: the stock's recorder was only ever measured with no track open. So the start is felt,
    // not heard, and the clip begins with the first word, not with a chime.
    speechOn = false;
    outAt = outN = 0;
    if (trackOpen) { trackOpen = false; wp2_audio_close(); heap_caps_free(out); out = NULL; }
    if (chime) fig_sfx(FIG_SFX_CLICK);
    rawN = 0; micTries = 0; mic = (mic_t){ .stereo = micTwo }; micSure = micTwo; liveLevel = 0; recOn = true;
    micPending = true;                           // (audio_pump opens it)
    recAt = wp2_millis();
}
voice_clip_t *audio_rec_take(void)
{
    if (recOn) {
        if (!micPending) rec_take(wp2_millis(), true);
        wp2_mic(false);
        if (rec) mic_line("clip", rec->gain);
    }
    recOn = micPending = false;
    liveLevel = -1;
    heap_caps_free(raw); raw = NULL; rawN = 0;
    voice_clip_t *c = rec;
    rec = NULL;
    if (c && !c->bytes) { vc_free(c); c = NULL; }
    return c;
}
// (no samples to give: they were never kept)
const int16_t *audio_rec_stop(size_t *n) { vc_free(audio_rec_take()); *n = 0; return NULL; }
bool audio_recording(void) { return recOn; }
void audio_play(const int16_t *s, size_t n)
{
    if (recOn) return;
    if (!speechOn) outAt = outN = 0;             // speech cuts a sound
    speechOn = true;
    if (!out_room(0)) return;
    if (n > OUT_MAX - outN) n = OUT_MAX - outN;  // ponytail: past 2 s waiting the rest is dropped; a stream that
    for (size_t i = 0; i < n; i++) out[outN + i] = (int16_t)(s[i] * outGain);   // long would need audio_play to wait
    outN += n;                                                                // on audio_pump
}
void audio_play_end(void) { speechOn = false; liveLevel = -1; }
float audio_level(void) { return liveLevel; }
bool audio_speaking(void) { return speechOn || outAt < outN; }
void audio_tone(void)                            // the speaker check: 660 then 880 Hz, 250 ms each
{
    static bool booted;                          // not at start (os.c calls it once there): a watch chiming at every
    if (!booted) { booted = true; return; }      // boot sounds like a notification; the console's `tone` still plays
    if (recOn || !out_room(0)) return;
    outAt = outN = 0;
    for (int k = 0; k < 2 && out_room(AUDIO_RATE / 4); k++)
        for (int i = 0; i < AUDIO_RATE / 4; i++) {
            float t = (float)i / AUDIO_RATE, env = fminf(1, t * 50) * fminf(1, (0.25f - t) * 20);
            out[outN++] = (int16_t)(sinf(2 * FIG_PI * (k ? 880 : 660) * t) * 9000 * env);
        }
}

// ----- settings: in memory, kept in figOS's stored blob (wp2_save, 4 KB: "key\0value\0" pairs) -----
#define NKV 128                     // the system's and up to 48 apps'
#define KV_BYTES 4096               // the blob, at most (wp2-core chan.rs STORE_MAX)
static struct { char k[32], v[64]; } kv[NKV];
static void kv_load(void)
{
    static bool loaded;
    if (loaded) return;
    loaded = true;
    static char b[KV_BYTES];
    int n = wp2_load(b, sizeof b);
    for (int o = 0, i = 0; o < n && i < NKV; i++) {
        const char *k = b + o, *v = memchr(k, 0, n - o);
        if (!v || ++v >= b + n) break;
        const char *e = memchr(v, 0, b + n - v);
        if (!e) break;
        snprintf(kv[i].k, sizeof kv[i].k, "%s", k);
        snprintf(kv[i].v, sizeof kv[i].v, "%s", v);
        o = (int)(e + 1 - b);
    }
}
static int kv_bytes(void)
{
    int o = 0;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0]) o += (int)(strlen(kv[i].k) + strlen(kv[i].v)) + 2;
    return o;
}
static void kv_save(void)
{
    static char b[KV_BYTES];
    int o = 0;
    for (int i = 0; i < NKV; i++) {
        if (!kv[i].k[0]) continue;
        int kl = (int)strlen(kv[i].k) + 1, vl = (int)strlen(kv[i].v) + 1;
        if (o + kl + vl > (int)sizeof b) break;
        memcpy(b + o, kv[i].k, kl); memcpy(b + o + kl, kv[i].v, vl);
        o += kl + vl;
    }
    int rc = wp2_save(b, o);
    if (rc < 0) ESP_LOGW("settings", "save: %d", rc);
}
bool settings_init(void) { kv_load(); return true; }
const char *settings_failure(void) { return ""; }
void settings_namespace(const char *ns) { (void)ns; }
void settings_close(void) {}
bool settings_get(const char *key, char *out, size_t n)
{
    kv_load();
    for (int i = 0; i < NKV; i++)
        if (kv[i].k[0] && !strcmp(kv[i].k, key)) { snprintf(out, n, "%s", kv[i].v); return out[0] != 0; }
    if (n) out[0] = 0;
    return false;
}
bool settings_set(const char *key, const char *value)
{
    kv_load();
    int f = -1;
    for (int i = 0; i < NKV; i++) {
        if (kv[i].k[0] && !strcmp(kv[i].k, key)) { f = i; break; }
        if (!kv[i].k[0] && f < 0) f = i;
    }
    if (f < 0) return false;
    if (kv[f].k[0] && !strcmp(kv[f].v, value ? value : "")) return true;   // unchanged: no NAND write
    char was[2][64];                          // the entry before, put back when the blob has no room for the new one
    memcpy(was[0], kv[f].k, sizeof kv[f].k); memcpy(was[1], kv[f].v, sizeof kv[f].v);
    snprintf(kv[f].k, sizeof kv[f].k, "%s", key);
    snprintf(kv[f].v, sizeof kv[f].v, "%s", value ? value : "");
    if (kv_bytes() > KV_BYTES) {
        memcpy(kv[f].k, was[0], sizeof kv[f].k); memcpy(kv[f].v, was[1], sizeof kv[f].v);
        ESP_LOGW("settings", "%s: no room", key);
        return false;
    }
    kv_save();
    return true;
}
bool settings_get_in(const char *ns, const char *key, char *out, size_t n)
{
    char k[32];
    snprintf(k, sizeof k, "%s/%s", ns, key);
    return settings_get(k, out, n);
}
bool settings_set_in(const char *ns, const char *key, const char *value)
{
    char k[32];
    snprintf(k, sizeof k, "%s/%s", ns, key);
    return settings_set(k, value);
}
bool settings_erase_apps(void)
{
    kv_load();
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, "a.", 2)) kv[i].k[0] = kv[i].v[0] = 0;
    kv_save();
    return true;
}
int settings_keys(void (*each)(const char *key, void *ctx), void *ctx)
{
    int n = 0;
    for (int i = 0; i < NKV; i++) if (kv[i].k[0] && kv[i].v[0]) { if (each) each(kv[i].k, ctx); n++; }
    return n;
}
bool settings_erase_namespace(const char *ns)
{
    size_t l = strlen(ns);
    kv_load();
    for (int i = 0; i < NKV; i++) if (!strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/') kv[i].k[0] = kv[i].v[0] = 0;
    kv_save();
    return true;
}
int settings_count_namespace(const char *ns)
{
    size_t l = strlen(ns);
    int n = 0;
    for (int i = 0; i < NKV; i++) n += kv[i].k[0] && kv[i].v[0] && !strncmp(kv[i].k, ns, l) && kv[i].k[l] == '/';
    return n;
}
// the secret store (secret.h; on the watch only permission answers, perm.c): in the apps' store under an owner no
// installed app can be, out of reach of the settings and the console's `set`. Reset app data clears it with the installed apps
#define SECRETS "figos.secret"
#define SECRETS_QUOTA (16 * 1024)
int secret_get(const char *key, void *buf, size_t cap)
{
    int n = fstore_get(fig__store(), SECRETS, key, buf, (int)cap);
    return n >= 0 && n <= (int)cap ? n : -1;
}
bool secret_set(const char *key, const void *buf, size_t n)
{
    fstore_op_t op = { FSTORE_PUT, key, buf, (uint32_t)n };
    return fstore_commit(fig__store(), SECRETS, SECRETS_QUOTA, &op, 1) == FIG_OK;
}
bool secret_erase(const char *key)
{
    fstore_op_t op = { FSTORE_DEL, key, NULL, 0 };
    return fstore_get(fig__store(), SECRETS, key, NULL, 0) == FIG_ERR_NOT_FOUND
        || fstore_commit(fig__store(), SECRETS, SECRETS_QUOTA, &op, 1) == FIG_OK;
}

// ----- the console (figOS's USB serial commands): over BLE instead (link_poll, above) -----
volatile bool console_want_shot, console_poked, console_want_tone;
volatile int console_want_rows[2];
void console_start(void) {}
void console_secret(const char *key) { (void)key; }
int console_secret_count(void) { return 0; }
const char *console_secret_at(int i) { (void)i; return NULL; }

// ----- the wall clock: the stock's (the phone sets it); before that, figOS's own fallback date plus the uptime.
// Set by hand (Settings > Date and time) or by FMC Companion (phone_time), it is kept as a difference to that clock,
// which runs through deep sleep. Nothing X's time sync (the link flag comes up with it) sets the stock's clock right: a
// difference that came from the Companion goes then; one set by hand stays till a restart. -----
static bool wall_linked;
static int64_t wall_add;
static int64_t wall_clock(void)
{
    int64_t stock = wp2_unix_time();
    return stock >= 0 ? stock : 1792251420LL + esp_timer_get_time() / 1000000;
}
void host_wall_set(time_t t) { wall_add = (int64_t)t - wall_clock(); wall_phone = false; wall_linked = wp2_phone_link(); }
time_t host_time(time_t *out)
{
    bool linked = wp2_phone_link();
    if (linked && !wall_linked && wall_phone) { wall_add = 0; wall_phone = false; }
    wall_linked = linked;
    time_t t = (time_t)(wall_clock() + wall_add);
    if (out) *out = t;
    return t;
}
