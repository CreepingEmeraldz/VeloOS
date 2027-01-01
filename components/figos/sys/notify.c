// Notifications: a card that slides down from the top over whatever shows (spring 350/0.75), with a sound, for 4 s; a
// tap opens it (the app's on_tap), a swipe up puts it away. One at a time; a new one replaces the one showing.
// Every notification is also kept, newest first, for the notifications list left of the watch face (home.c): the last
// FIG_NOTES_MAX; opening one (from the card or the list) removes it, as Wear's auto-cancel does. One with nothing to
// open (no on_tap, no app of figOS's: a phone's message) opens as a screen with its whole text, and stays in the list.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arabic.h"
#include "fig_os.h"
#include "fig_clock.h"
#include "esp_heap_caps.h"
#include "fig_notify.h"
#include "fig_device.h"
#include "fig_dialog.h"
#include "fig_list.h"
#include "figos.h"
#include "fig_list_detail.h"
#include "fig_textview.h"
#include "voice_ui.h"
#include "companion.h"
#include "widgets.h"
#include "phone_ui.h"

#define C 233.0f

// ----- the kept notifications -----

typedef struct {
    fig_note_t n;
    void (*tap)(void *);
    void *ctx;
    bool hasData;
    bool replyable;
    uint32_t phone;                      // the companion's id of it, 0: not from it
    bool paired;                         // the same message came the other way too
    uint8_t pic; bool sticker;           // a picture the phone has of it (cp_pic CP_PIC_NOTE), 0: none
    uint8_t data[32];
} rec_t;

static rec_t *recs;                  // FIG_NOTES_MAX, PSRAM; recs[0] the newest
static int nrecs, unread;
static uint32_t nextId = 1, version;

void fig__wake_now(void);
static void card_pic(uint8_t pic);
static void keep(const fig_app_t *app, const char *title, const char *text, void (*tap)(void *), void *ctx, const void *data, int n)
{
    if (!recs) recs = heap_caps_calloc(FIG_NOTES_MAX, sizeof(rec_t), MALLOC_CAP_SPIRAM);
    if (!recs) return;
    if (nrecs == FIG_NOTES_MAX) nrecs--;                       // the oldest goes
    memmove(&recs[1], &recs[0], nrecs * sizeof(rec_t));
    rec_t *r = &recs[0];
    memset(r, 0, sizeof *r);
    r->n.app = app; r->n.id = nextId++; r->n.t = fig_now(); r->n.wall = time(NULL);
    snprintf(r->n.title, sizeof r->n.title, "%s", title ? title : "");
    snprintf(r->n.text, sizeof r->n.text, "%s", text ? text : "");
    r->tap = tap; r->ctx = ctx;
    if (data && n > 0) { r->hasData = true; memcpy(r->data, data, n > 32 ? 32 : n); }
    nrecs++; unread++; version++;
}

void fig_note_keep(const fig_app_t *app, const char *title, const char *text, time_t wall)
{
    keep(app, title, text, NULL, NULL, NULL, 0);
    if (recs && nrecs && wall) recs[0].n.wall = wall;
}

int fig_notes_count(void) { return nrecs; }
const fig_note_t *fig_note_at(int i) { return i >= 0 && i < nrecs ? &recs[i].n : NULL; }
int fig_note_find(uint32_t id) { for (int i = 0; i < nrecs; i++) if (recs[i].n.id == id) return i; return -1; }
uint32_t fig_notes_version(void) { return version; }
int fig_notes_unread(void) { return unread; }
void fig_notes_seen(void) { unread = 0; }

static void drop(int i)
{
    memmove(&recs[i], &recs[i + 1], (nrecs - i - 1) * sizeof(rec_t));
    nrecs--; version++;
    if (unread > nrecs) unread = nrecs;
}
void fig_note_dismiss(int i)
{
    if (i < 0 || i >= nrecs) return;
    if (recs[i].phone) cp_notes_cleared(&recs[i].phone, 1);
    drop(i);
}

void fig_notes_clear(void)
{
    uint32_t id[FIG_NOTES_MAX];
    int n = 0;
    for (int i = 0; i < nrecs; i++) if (recs[i].phone) id[n++] = recs[i].phone;
    cp_notes_cleared(id, n);
    nrecs = 0; unread = 0; version++;
}

// ----- the companion's -----

#define TWIN_S 90                        // the maker's app and the companion bring the same message this close together
#define TWIN_N 30

// letters and digits of s, as many as fit; the maker's app cuts a message, and changes its spaces and emoji
static int letters(char *out, int cap, const char *s)
{
    int n = 0;
    for (; *s && n < cap - 1; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 0xC0 && c < 0xF0) || (c >= 0x80 && c < 0xC0 && n && ((uint8_t)out[n - 1] >= 0x80))) out[n++] = (char)c;
    }
    out[n] = 0;
    return n;
}
// the message (title, text) among the kept ones that came the other way, −1: none
static int twin(const char *title, const char *text, bool phone)
{
    char w[TWIN_N + 1], all[320], t[24], other[TWIN_N + 1], mine[320];
    int n = letters(w, sizeof w, text);
    if (!n) n = letters(w, sizeof w, title);
    int k = letters(t, sizeof t, title);
    int m = letters(mine, sizeof mine, title); letters(mine + m, (int)sizeof mine - m, text);
    for (int i = 0; i < nrecs; i++) {
        rec_t *r = &recs[i];
        if (r->paired || r->tap || !r->phone != phone || fig_now() - r->n.t > TWIN_S) continue;
        int a = letters(all, sizeof all, r->n.title);
        letters(all + a, (int)sizeof all - a, r->n.text);
        letters(other, sizeof other, r->n.text);
        if (!n || !(strstr(all, w) || (other[0] && strstr(mine, other)))) continue;
        if (n < 12 && k && !strstr(all, t)) continue;    // ("ok" is said in many chats)
        return i;
    }
    return -1;
}
bool fig_note_twin(const char *title, const char *text)
{
    int i = twin(title, text, false);
    if (i >= 0) recs[i].paired = true;
    return i >= 0;
}

// an app of the phone's the board has no icon for: its name, with the bell
__attribute__((weak)) const fig_app_t *board_note_app(const char *pkg, const char *name)
{
    static const fig_app_t fallback = { .id = "phone", .name = "Phone", .seed = 0x5F6368, .icon = FIG_ICON_NOTIFICATIONS };
    static struct { fig_app_t app[16]; char names[16][24], ids[16][40]; int next; } *na;
    if (!na && !(na = heap_caps_calloc(1, sizeof *na, MALLOC_CAP_SPIRAM))) return &fallback;
    for (int i = 0; i < 16; i++) if (na->app[i].id && !strncmp(na->names[i], name, sizeof na->names[i] - 1)) return &na->app[i];
    int i = na->next++ % 16;                                 // (a kept notification of the 17th app back takes its name: rare)
    snprintf(na->names[i], sizeof na->names[i], "%s", name);
    snprintf(na->ids[i], sizeof na->ids[i], "phone.%.33s", pkg ? pkg : "app");
    na->app[i] = (fig_app_t){ .id = na->ids[i], .name = na->names[i], .seed = 0x5F6368, .icon = FIG_ICON_NOTIFICATIONS };
    return &na->app[i];
}

void fig_note_phone(const cp_note_t *p, bool live)
{
    const fig_app_t *app = board_note_app(p->pkg, p->app);
    const char *title = p->title[0] ? p->title : p->app;
    int old = twin(title, p->text, true);
    bool known = old >= 0;
    if (known) drop(old);                                // the maker's app was first: this copy takes its place, quietly
    for (int i = 0; i < nrecs; i++) if (recs[i].phone == p->id) { drop(i); break; }
    bool quiet = !live || p->silent || known || fig__dnd_now() || cp_chat_open() == p->id;
    if (quiet) {
        keep(app, title, p->text, NULL, NULL, NULL, 0);
        if (live && !p->silent && !known && !fig__dnd_now()) fig_sfx(FIG_SFX_NOTIFY);   // (its chat is on screen: no card over it)
    } else { fig__wake_now(); fig_notify(app, title, p->text, NULL, NULL); }
    if (!recs || !nrecs) return;
    recs[0].phone = p->id; recs[0].replyable = p->reply; recs[0].paired = known;
    recs[0].pic = p->pic; recs[0].sticker = p->sticker;
    if (!quiet) card_pic(p->pic);
    if (p->wall > 1700000000) recs[0].n.wall = (time_t)p->wall;
}

void fig_note_phone_gone(uint32_t id)
{
    for (int i = 0; i < nrecs; i++) if (recs[i].phone == id) { drop(i); return; }
}

// ----- a notification read whole: its app's icon, the title, the app and the time, the text -----

static fig_textview_t *TV;           // ~70 KB of PSRAM, given back once the notification is off the stack (read_release)
static const fig_app_t *readApp;
static char readMeta[64];
static uint32_t readKey;
static bool readReplyable, readSticker, picHeld;
static uint8_t readPic;
#define READ_PIC 200.0f                  // its picture, under the icon

static bool ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return false;
    for (const char *p = hay; *p; p++) {
        const char *a = p, *b = needle;
        while (*a && *b) {
            unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
            if (ca >= 'A' && ca <= 'Z') ca += 32;
            if (cb >= 'A' && cb <= 'Z') cb += 32;
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return true;
    }
    return false;
}

static bool note_is_replyable(const fig_note_t *n, bool explicit_flag)
{
    if (explicit_flag) return true;
    if (!n) return false;
    static const char *const CHAT_APPS[] = {
        "whatsapp", "discord", "instagram", "telegram", "messenger", "messages",
        "sms", "signal", "snapchat", "slack", "viber", "teams", "line", "wechat",
    };
    const char *app_name = (n->app && n->app->name) ? n->app->name : NULL;
    const char *app_id = (n->app && n->app->id) ? n->app->id : NULL;
    for (size_t i = 0; i < sizeof CHAT_APPS / sizeof CHAT_APPS[0]; i++) {
        if (ci_contains(app_name, CHAT_APPS[i]) ||
            ci_contains(app_id, CHAT_APPS[i]) ||
            ci_contains(n->title, CHAT_APPS[i]))
            return true;
    }
    return false;
}

static uint32_t fnv_str(uint32_t h, const char *s)
{
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

// ----- Wear OS Reply Hub: Keyboard + Voice (R1V) + Quick Replies (R1R) -----
static const char *const QUICK_REPLIES[] = {
    "OK",
    "On my way",
    "Busy, call later",
    "Yes",
    "No",
    "Thanks",
    "In a meeting",
};
#define NREPLIES (int)(sizeof QUICK_REPLIES / sizeof QUICK_REPLIES[0])
#define REPLY_HUB_ROWS (4 + NREPLIES)   // 0:hdr, 1:Keyboard, 2:Voice, 3:subhdr, 4..10:presets
#define REPLY_TEXT_MAX 120


typedef struct {
    float x, y, w, h;
    char utf8[4];
    uint8_t kind;   // 0:char, 1:shift/page, 2:back, 3:mode, 4:space, 5:send, 6:lang
} kbd_key_t;

typedef struct {
    fig_list_t L;
    fig_button_t b[REPLY_HUB_ROWS];
    struct {
        char text[REPLY_TEXT_MAX + 1];
        int len;
        uint8_t mode;     // 0:letters, 1:symbols
        uint8_t shift;    // letters mode: 0:lower, 1:upper (EN) or page 1/2 (AR)
        uint8_t sym_page; // symbols mode: 0:page 1 (1/2), 1:page 2 (2/2)
        uint8_t lang;     // 0:EN, 1:AR
        int down_key;     // -1 none
        kbd_key_t keys[32];
        int nkeys;
    } kbd;
} reply_ui_t;
static reply_ui_t *RU;
static const fig_screen_t READ;
extern void fig__nav_back_to(const fig_screen_t *s);

static void reply_ensure(void)
{
    if (!RU) {
        RU = heap_caps_calloc(1, sizeof *RU, MALLOC_CAP_SPIRAM);
        if (RU) RU->kbd.down_key = -1;
    }
}

// a reply has gone (voice_ui.c): back to the notification
static void reply_back(void)
{
    if (fig_nav_has(&READ)) fig__nav_back_to(&READ);
    else fig_nav_back();
}

// ----- On-screen Wear OS Keyboard -----
static void kbd_set_utf8(kbd_key_t *k, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 3) n = 3;
    memset(k->utf8, 0, sizeof k->utf8);
    if (n) memcpy(k->utf8, s, n);
}

static void kbd_build_keys(void)
{
    if (!RU) return;
    static const char *const EN_R0[4] = { "qwertyuiop", "QWERTYUIOP", "1234567890", "*_=<>[]{}~" };
    static const char *const EN_R1[4] = { "asdfghjkl",  "ASDFGHJKL",  "@#$%&-+()",  "^|\\/`\"%$#" };
    static const char *const EN_R2[4] = { "zxcvbnm",    "ZXCVBNM",    "!?.,;:'",    ";:!?'/."    };
    static const char *const AR_R0[2][10] = {
        { "\xD8\xB6", "\xD8\xB5", "\xD8\xAB", "\xD9\x82", "\xD9\x81", "\xD8\xBA", "\xD8\xB9", "\xD9\x87", "\xD8\xAE", "\xD8\xAD" }, // ض ص ث ق ف غ ع ه خ ح
        { "\xD8\xAC", "\xD8\xB0", "\xD8\xB8", "\xD8\xA3", "\xD8\xA5", "\xD8\xA2", "\xD9\x89", "\xD8\xA4", "\xD8\xA6", "\xD8\xA1" }, // ج ذ ظ أ إ آ ى ؤ ئ ء
    };
    static const char *const AR_R1[2][9] = {
        { "\xD8\xB4", "\xD8\xB3", "\xD9\x8A", "\xD8\xA8", "\xD9\x84", "\xD8\xA7", "\xD8\xAA", "\xD9\x86", "\xD9\x85" }, // ش س ي ب ل ا ت ن م
        { "\xD9\xA1", "\xD9\xA2", "\xD9\xA3", "\xD9\xA4", "\xD9\xA5", "\xD9\xA6", "\xD9\xA7", "\xD9\xA8", "\xD9\xA9" }, // ١ ٢ ٣ ٤ ٥ ٦ ٧ ٨ ٩
    };
    static const char *const AR_R2[2][7] = {
        { "\xD9\x83", "\xD8\xB7", "\xD8\xAF", "\xD8\xB1", "\xD8\xB2", "\xD9\x88", "\xD8\xA9" }, // ك ط د ر ز و ة
        { "\xD9\xA0", "\xD8\x8C", "\xD8\x9B", "\xD8\x9F", "!",        ".",        "-"        }, // ٠ ، ؛ ؟ ! . -
    };
    bool ar = (!RU->kbd.mode && RU->kbd.lang == 1);
    uint8_t ar_pg = RU->kbd.shift & 1;
    uint8_t pg = RU->kbd.mode ? (uint8_t)(2 + (RU->kbd.sym_page & 1)) : (uint8_t)(RU->kbd.shift & 1);
    int k = 0;
    // Row 0: 10 keys, centered around x=233 (36px + 3px gap)
    for (int i = 0; i < 10; i++) {
        kbd_key_t *dk = &RU->kbd.keys[k++];
        *dk = (kbd_key_t){ 39.5f + i * 39.0f, 122.0f, 36.0f, 52.0f, { 0 }, 0 };
        if (ar) kbd_set_utf8(dk, AR_R0[ar_pg][i]);
        else dk->utf8[0] = EN_R0[pg][i];
    }
    // Row 1: 9 keys (38px + 3px gap)
    for (int i = 0; i < 9; i++) {
        kbd_key_t *dk = &RU->kbd.keys[k++];
        *dk = (kbd_key_t){ 50.0f + i * 41.0f, 180.0f, 38.0f, 52.0f, { 0 }, 0 };
        if (ar) kbd_set_utf8(dk, AR_R1[ar_pg][i]);
        else dk->utf8[0] = EN_R1[pg][i];
    }
    // Row 2: Shift/Page (48) + 7 keys (35) + Back (48), gap 3
    RU->kbd.keys[k++] = (kbd_key_t){ 50.5f, 238.0f, 48.0f, 52.0f, { 0 }, 1 };
    for (int i = 0; i < 7; i++) {
        kbd_key_t *dk = &RU->kbd.keys[k++];
        *dk = (kbd_key_t){ 101.5f + i * 38.0f, 238.0f, 35.0f, 52.0f, { 0 }, 0 };
        if (ar) kbd_set_utf8(dk, AR_R2[ar_pg][i]);
        else dk->utf8[0] = EN_R2[pg][i];
    }
    RU->kbd.keys[k++] = (kbd_key_t){ 367.5f, 238.0f, 48.0f, 52.0f, { 0 }, 2 };
    // Row 3: [123/abc] (62) + [AR/EN] (52) + [Space] (108) + [Send] (88), gap 4
    RU->kbd.keys[k++] = (kbd_key_t){ 71.0f,  298.0f, 62.0f,  56.0f, { 0 }, 3 };
    RU->kbd.keys[k++] = (kbd_key_t){ 137.0f, 298.0f, 52.0f,  56.0f, { 0 }, 6 };
    RU->kbd.keys[k++] = (kbd_key_t){ 193.0f, 298.0f, 108.0f, 56.0f, { ' ', 0 }, 4 };
    RU->kbd.keys[k++] = (kbd_key_t){ 305.0f, 298.0f, 88.0f,  56.0f, { 0 }, 5 };
    RU->kbd.nkeys = k;
}

static int kbd_hit(float x, float y)
{
    if (!RU) return -1;
    for (int i = 0; i < RU->kbd.nkeys; i++) {
        const kbd_key_t *k = &RU->kbd.keys[i];
        if (x >= k->x && x <= k->x + k->w && y >= k->y && y <= k->y + k->h) return i;
    }
    return -1;
}

static void kbd_enter(void)
{
    reply_ensure();
    if (!RU) return;
    RU->kbd.text[0] = 0;
    RU->kbd.len = 0;
    RU->kbd.mode = 0;
    RU->kbd.shift = 0;
    RU->kbd.sym_page = 0;
    RU->kbd.lang = 0;
    RU->kbd.down_key = -1;
    kbd_build_keys();
}

static void kbd_step(float dt) { (void)dt; }

static void draw_text_center(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float cy, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, 0, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w * 0.5f, cy - l->box_h * 0.5f, c, a);
}

static void kbd_draw(const fig_xf_t *f, float a)
{
    if (!RU) return;
    const fig_theme_t *th = fig_theme();
    // Preview pill
    fig_rrect(f, 88.0f, 62.0f, 290.0f, 50.0f, 25.0f, th->surfaceContainer, a);
    if (RU->kbd.len > 0) {
        bool has_ar = fig_arabic_has(RU->kbd.text, RU->kbd.text + RU->kbd.len);
        if (has_ar) {
            const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, RU->kbd.text, 254, 1, FIG_TEXT_RIGHT);
            if (tl) fig_layer(tl, f, 88.0f + 272.0f - tl->box_w, 74.0f, th->onSurface, a);
        } else {
            int off = RU->kbd.len > 22 ? RU->kbd.len - 22 : 0;
            char show[28];
            snprintf(show, sizeof show, "%s_", RU->kbd.text + off);
            fig_text(&FIG_TYPE_BODY_MEDIUM, show, f, 106.0f, 74.0f, th->onSurface, a);
        }
    } else {
        fig_text(&FIG_TYPE_BODY_MEDIUM, RU->kbd.lang ? "\xD8\xA7\xD9\x83\xD8\xAA\xD8\xA8 \xD8\xB1\xD8\xAF\xD8\xA7\xD9\x8B..." : "Type a reply...",
                 f, 106.0f, 74.0f, th->onSurfaceVariant, a * 0.8f);
    }

    for (int i = 0; i < RU->kbd.nkeys; i++) {
        const kbd_key_t *k = &RU->kbd.keys[i];
        bool pressed = (i == RU->kbd.down_key);
        fig_color_t bg = th->surfaceContainerHigh;
        fig_color_t fg = th->onSurface;
        if (k->kind == 1 && ((RU->kbd.mode == 0 && RU->kbd.shift) || (RU->kbd.mode == 1 && RU->kbd.sym_page))) {
            bg = th->primaryContainer; fg = th->onPrimaryContainer;
        } else if (k->kind == 3 && RU->kbd.mode == 1) {
            bg = th->primaryContainer; fg = th->onPrimaryContainer;
        } else if (k->kind == 6 && RU->kbd.lang == 1) {
            bg = th->primaryContainer; fg = th->onPrimaryContainer;
        } else if (k->kind == 5) {
            if (RU->kbd.len > 0) { bg = th->primary; fg = th->onPrimary; }
            else { bg = th->surfaceContainer; fg = th->onSurfaceVariant; }
        }
        if (pressed) bg = fig_color_mix(bg, fg, FIG_STATE_PRESSED * 2);
        float r = k->kind >= 3 ? 26.0f : 12.0f;
        fig_rrect(f, k->x, k->y, k->w, k->h, r, bg, a);

        if (k->kind == 0) {
            const fig_text_style_t *ks = (!RU->kbd.mode && RU->kbd.lang == 1) ? &FIG_TYPE_TITLE_SMALL : &FIG_TYPE_TITLE_MEDIUM;
            draw_text_center(ks, k->utf8, f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        } else if (k->kind == 1) {
            const char *lbl = (RU->kbd.mode || RU->kbd.lang)
                ? ((RU->kbd.mode ? RU->kbd.sym_page : RU->kbd.shift) ? "2/2" : "1/2")
                : (RU->kbd.shift ? "AA" : "Aa");
            draw_text_center(&FIG_TYPE_LABEL_SMALL, lbl, f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        } else if (k->kind == 2) {
            fig_icon(f, FIG_ICON_BACKSPACE, k->x + k->w * 0.5f, k->y + k->h * 0.5f, 22, fg, a);
        } else if (k->kind == 3) {
            draw_text_center(&FIG_TYPE_LABEL_SMALL, RU->kbd.mode ? "abc" : "123",
                             f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        } else if (k->kind == 4) {
            draw_text_center(&FIG_TYPE_BODY_SMALL, "Space",
                             f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        } else if (k->kind == 5) {
            draw_text_center(&FIG_TYPE_BODY_SMALL, "Send",
                             f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        } else if (k->kind == 6) {
            draw_text_center(&FIG_TYPE_LABEL_SMALL, RU->kbd.lang ? "EN" : "AR",
                             f, k->x + k->w * 0.5f, k->y + k->h * 0.5f, fg, a);
        }
    }
}

static void kbd_press(float x, float y, bool d)
{
    if (!RU) return;
    RU->kbd.down_key = d ? kbd_hit(x, y) : -1;
}

static void kbd_tap(float x, float y)
{
    if (!RU) return;
    int i = kbd_hit(x, y);
    if (i < 0) return;
    const kbd_key_t *k = &RU->kbd.keys[i];
    if (k->kind == 0) {
        size_t sl = strlen(k->utf8);
        if (sl > 0 && RU->kbd.len + (int)sl <= REPLY_TEXT_MAX) {
            memcpy(RU->kbd.text + RU->kbd.len, k->utf8, sl);
            RU->kbd.len += (int)sl;
            RU->kbd.text[RU->kbd.len] = 0;
            fig_sfx(FIG_SFX_CLICK);
        }
    } else if (k->kind == 1) {
        if (RU->kbd.mode) RU->kbd.sym_page ^= 1;
        else RU->kbd.shift ^= 1;
        kbd_build_keys();
        fig_sfx(FIG_SFX_CLICK);
    } else if (k->kind == 2) {
        if (RU->kbd.len > 0) {
            while (RU->kbd.len > 0 && ((uint8_t)RU->kbd.text[RU->kbd.len - 1] & 0xC0u) == 0x80u)
                RU->kbd.len--;
            if (RU->kbd.len > 0) RU->kbd.len--;
            RU->kbd.text[RU->kbd.len] = 0;
            fig_sfx(FIG_SFX_CLICK);
        }
    } else if (k->kind == 3) {
        RU->kbd.mode ^= 1;
        if (RU->kbd.mode) RU->kbd.sym_page = 0;
        kbd_build_keys();
        fig_sfx(FIG_SFX_CLICK);
    } else if (k->kind == 6) {
        RU->kbd.lang ^= 1;
        RU->kbd.mode = 0;
        RU->kbd.shift = 0;
        kbd_build_keys();
        fig_sfx(FIG_SFX_CLICK);
    } else if (k->kind == 4) {
        if (RU->kbd.len < REPLY_TEXT_MAX) {
            RU->kbd.text[RU->kbd.len++] = ' ';
            RU->kbd.text[RU->kbd.len] = 0;
            fig_sfx(FIG_SFX_CLICK);
        }
    } else if (k->kind == 5) {
        if (RU->kbd.len > 0) fig__reply_text(readKey, RU->kbd.text, reply_back);
    }
}

static const fig_screen_t FIG_SCREEN_REPLY_KBD = {
    .name = "reply-kbd",
    .time = true,
    .enter = kbd_enter,
    .step = kbd_step,
    .draw = kbd_draw,
    .press = kbd_press,
    .tap = kbd_tap,
};

static void reply_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    reply_ui_t *u = L->ctx;
    if (i == 0) { fig_list_header(f, a, "Reply", w / 2, 32); return; }
    if (i == 3) { fig_list_subheader(f, a, "Quick replies", 28, 32); return; }
    fig_button_draw(f, a, &u->b[i], 0, 0, w, h, r, 1, pressed);
}
static void reply_enter(void)
{
    reply_ensure();
    if (!RU) return;
    RU->L.n = REPLY_HUB_ROWS;
    RU->L.draw = reply_item;
    RU->L.ctx = RU;
    RU->L.h[0] = FIG_LIST_HEADER_H;
    RU->L.w[0] = FIG_LIST_HEADER_W;
    RU->L.r0[0] = 0;

    RU->b[1] = (fig_button_t){ .icon = FIG_ICON_EDIT, .label = "Keyboard", .kind = FIG_BTN_TONAL, .trailing = FIG_TRAIL_NONE };
    RU->b[2] = (fig_button_t){ .icon = FIG_ICON_MIC,  .label = "Voice reply", .kind = FIG_BTN_TONAL, .trailing = FIG_TRAIL_NONE };
    for (int i = 1; i <= 2; i++) {
        RU->L.w[i] = FIG_ROW_W;
        RU->L.r0[i] = FIG_RADIUS_L;
        RU->L.h[i] = (int16_t)fig_button_height(&RU->b[i], FIG_ROW_W);
    }

    RU->L.w[3] = FIG_ROW_W;
    RU->L.r0[3] = 0;
    RU->L.h[3] = 68;

    for (int i = 0; i < NREPLIES; i++) {
        int idx = 4 + i;
        RU->b[idx] = (fig_button_t){ .icon = FIG_ICON_EDIT, .label = QUICK_REPLIES[i], .trailing = FIG_TRAIL_NONE };
        RU->L.w[idx] = FIG_ROW_W;
        RU->L.r0[idx] = FIG_RADIUS_L;
        RU->L.h[idx] = (int16_t)fig_button_height(&RU->b[idx], FIG_ROW_W);
    }
    fig_list_reset(&RU->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void reply_step(float dt) { if (RU) fig_list_step(&RU->L, dt); }
static void reply_draw(const fig_xf_t *f, float a) { if (RU) fig_list_draw(&RU->L, f, a); }
static void reply_press(float x, float y, bool d) { if (RU) fig_list_press(&RU->L, x, y, d); }
static void reply_tap(float x, float y)
{
    if (!RU) return;
    int i = fig_list_hit(&RU->L, x, y);
    if (i == 1) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_REPLY_KBD, FIG_ENTER_PUSH); return; }
    if (i == 2) { fig_sfx(FIG_SFX_CLICK); fig__reply_voice(readKey, reply_back); return; }
    if (i < 4 || i >= REPLY_HUB_ROWS) return;
    fig__reply_text(readKey, QUICK_REPLIES[i - 4], reply_back);
}
static bool reply_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return RU && fig_list_drag(&RU->L, p, axis, dy);
}
static const fig_screen_t FIG_SCREEN_REPLY = {
    .name = "reply",
    .time = true,
    .enter = reply_enter,
    .step = reply_step,
    .draw = reply_draw,
    .press = reply_press,
    .tap = reply_tap,
    .drag = reply_drag,
};

static const char *read_edge(int *icon, bool *tonal)
{
    if (!readReplyable || !TV || !fig_textview_ended(TV)) return NULL;
    *icon = FIG_ICON_EDIT;
    *tonal = true;
    return "Reply";
}
static void read_reply_open(void)
{
    if (readReplyable) fig_nav_push(&FIG_SCREEN_REPLY, FIG_ENTER_PUSH);
}

static void read_header(fig_textview_t *tv, const fig_xf_t *f, float a, float y)
{
    fig__set_theme(fig_theme_for_seed(fig_app_seed(readApp)));
    fig_app_icon(f, a * fmaxf(0, fminf(1, (y + 24) / 56)), readApp, C, y, 56);   // fades as it leaves at the top
    if (readPic && y > -READ_PIC - 40) {
        int pw = 0, ph = 0;
        uint32_t v = 0;
        const uint16_t *px = cp_pic(CP_PIC_NOTE, readPic, &pw, &ph, &v);
        const float top = y + 28 + FIG_SPACE_M;
        picHeld = true;
        if (px) {
            const float k = READ_PIC / (float)(pw > ph ? pw : ph), w = (float)pw * k, h = (float)ph * k;
            fig__phone_image(f, a, px, pw, ph, v, C - w / 2, top + (READ_PIC - h) / 2, w, h, readSticker ? 1 : FIG_RADIUS_M);
        } else if (!readSticker) fig_rrect(f, C - READ_PIC / 2, top, READ_PIC, READ_PIC, FIG_RADIUS_M, fig_theme()->surfaceContainerLow, a);   // (its place, until it's here)
    }
    fig__set_theme(NULL);
}
static void read_enter(void)
{
    if (TV) fig_textview_touch(TV, false, 0, 0, fig_now());
}
static void read_raw(bool on, float x, float y, double t) { if (TV) fig_textview_touch(TV, on, x, y, t); }
static void read_step(float dt) { if (TV) fig_textview_step(TV, dt); }
static void read_draw(const fig_xf_t *f, float a) { if (TV) fig_textview_draw(TV, f, a); }
static const fig_screen_t READ = { .name = "notification", .enter = read_enter, .step = read_step, .draw = read_draw, .raw = read_raw,
                                   .edge_action = read_edge, .edge_tap = read_reply_open };

static void read_note(const rec_t *r)
{
    const fig_note_t *n = &r->n;
    if (!TV) {
        TV = fig_textview_alloc(NULL);
        if (!TV) return;
        TV->title_first_line = true; TV->meta = readMeta; TV->draw_header = read_header;
    }
    char when[16], s[sizeof n->title + sizeof n->text + 1];
    fig_note_when(n, when, sizeof when);
    readApp = n->app; readPic = r->pic; readSticker = r->sticker;
    TV->header_h = readPic ? 40 + READ_PIC + FIG_SPACE_L : 40;
    readReplyable = r->phone ? r->replyable : note_is_replyable(n, r->replyable);   // (the companion knows)
    uint32_t h = 2166136261u;
    h = fnv_str(h, n->title);
    h = fnv_str(h, n->text);
    readKey = r->phone ? r->phone : h ^ (uint32_t)n->wall;
    cp_reply_about(readKey, n->title, n->text);
    snprintf(readMeta, sizeof readMeta, "%s \xC2\xB7 %s", n->app ? n->app->name : "System", when);
    int slen = snprintf(s, sizeof s, "%s\n%s", n->title, n->text);
    if (slen < 0) slen = 0;
    if ((size_t)slen >= sizeof s) slen = (int)sizeof s - 1;
    fig_textview_set(TV, s, slen);
    if (fig_nav_top() != &READ) fig_nav_push(&READ, FIG_ENTER_PUSH);
}

static void run_tap(const fig_app_t *app, void (*tap)(void *), void *arg)
{
    if (tap) tap(arg);
    else if (app && app->on_open) app->on_open();
}

void fig_note_open(int i)
{
    if (i < 0 || i >= nrecs) return;
    if (!recs[i].tap && !(recs[i].n.app && recs[i].n.app->on_open)) { read_note(&recs[i]); return; }
    rec_t r = recs[i];                                         // a copy: the tap may notify again
    static uint8_t data[32];                                   // the data the tap is handed lives here meanwhile
    memcpy(data, r.data, sizeof data);
    fig_note_dismiss(i);
    run_tap(r.n.app, r.tap, r.hasData ? data : r.ctx);
}

void fig_note_when(const fig_note_t *n, char *out, int len)
{
    if (n->wall > 1700000000) {
        struct tm tm;
        localtime_r(&n->wall, &tm);
        fig__clock_hm(&tm, out, (size_t)len, false);     // 12 or 24 h (sys/clock.c)
        return;
    }
    int s = (int)(fig_now() - n->t);
    if (s < 60) snprintf(out, len, "now");
    else if (s < 3600) snprintf(out, len, "%d min", s / 60);
    else snprintf(out, len, "%d h", s / 3600);
}

// ----- the arriving card -----

static struct {
    const fig_app_t *app;
    char title[64], text[400];
    uint32_t id;                     // its kept copy
    bool on;
    double t;
    fig_spring_t y;                      // 0 hidden … 1 down
    bool down, moved;
    float x0, y0, dy;
    uint8_t pic;                     // its picture, small at its right
    int way;                         // the finger's: 1 up or down, 2 to a side
    fig_spring_t x;                  // to a side: it follows the finger, and goes
    bool gone;
} N;
static void card_pic(uint8_t pic) { N.pic = pic; }
#define CARD_PIC 72.0f
#define CARD_WORDS (388 - 56 - 64 - (N.pic ? CARD_PIC + FIG_SPACE_S : 0))

void fig_notify_with(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *data), const void *data, int n)
{
    keep(app, title, text, on_tap, NULL, data, n);
    if (fig__dnd_now()) return;                // do not disturb: the list only
    N.app = app; N.id = nextId - 1;
    snprintf(N.title, sizeof N.title, "%s", title ? title : "");
    snprintf(N.text, sizeof N.text, "%s", text ? text : "");
    fig_spring_init(&N.y, N.on ? fminf(N.y.value, 0.72f) : 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);   // (over one that shows: a nod)
    fig_spring_to(&N.y, 1);
    N.on = true; N.t = 0; N.dy = 0; N.pic = 0; N.gone = false; N.way = 0;
    fig_spring_init(&N.x, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
    fig_sfx(FIG_SFX_NOTIFY);
    { extern void fig__leds_notify(const fig_app_t *app); fig__leds_notify(app); }
}

void fig_notify(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *ctx), void *ctx)
{
    fig_notify_with(app, title, text, NULL, NULL, 0);
    if (recs && nrecs) { recs[0].tap = on_tap; recs[0].ctx = ctx; }
}

// away: quicker than it came, and with no bounce (Wear's exit: standard, not expressive)
static void hide(void)
{
    float at = N.y.value, v = N.y.velocity;
    fig_spring_init(&N.y, at, FIG_SPRING_WEAR_STANDARD_FAST_SPATIAL, 0.004f);
    if (v < 0) N.y.velocity = v;
    fig_spring_to(&N.y, 0);
}

/// What a notification read and its reply held, once their screens are gone (called on every frame, the screen off too).
static void read_release(void)
{
    if (picHeld && !N.on && !cp_chat_open() && !fig_nav_moving() && !fig_nav_on_stack(&READ)) { picHeld = false; cp_pic_drop(CP_PIC_NOTE); }
    if ((!TV && !RU) || fig_nav_moving() || fig_nav_on_stack(&READ) || fig_nav_on_stack(&FIG_SCREEN_REPLY)) return;
    fig_textview_free(TV); TV = NULL;
    heap_caps_free(RU); RU = NULL;
}

void fig_notify_step(float dt)
{
    read_release();
    if (!N.on) return;
    N.t += dt;
    if (N.t > 4 && !N.down) hide();
    fig_spring_step(&N.y, dt);
    if (!N.down) fig_spring_step(&N.x, dt);
    if (N.gone && fabsf(N.x.value) > 440) { N.on = false; return; }
    if (N.y.target == 0 && !fig_spring_moving(&N.y)) N.on = false;
}

// the card: x 39, 388 wide, under the TimeText, its top at 60 when down
static float card_h(void)
{
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.text, CARD_WORDS, 2, fig_arabic_rtl(N.text, NULL) ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    return fmaxf(112, 22 + 32 + (t ? t->box_h : 32) + 22);
}

static float card_top(void) { return -card_h() - 10 + (60 + card_h() + 10) * N.y.value + fminf(0, N.dy); }

void fig_notify_draw(void)
{
    if (!N.on) return;
    // it grows out of the top edge: 82 % wide and see-through there, whole once it is two thirds of the way down
    float v = N.y.value, top = card_top(), h = card_h();
    float in = fmaxf(0, fminf(1, v)), k = 0.82f + 0.18f * in, a = fmaxf(0, fminf(1, v * 1.6f));
    if (a <= 0.01f) return;
    fig__set_theme(fig_theme_for_seed(N.app ? fig_app_seed(N.app) : fig_system_seed()));
    const fig_theme_t *th = fig_theme();
    const float side = fmaxf(0, fminf(1, fabsf(N.x.value) / 440));          // (to a side: smaller and dimmer, as the list's)
    k *= 1 - 0.16f * side; a *= 1 - side;
    if (a <= 0.01f) { fig__set_theme(NULL); return; }
    fig_xf_t f = { k, C * (1 - k) + N.x.value, top * (1 - k) };
    fig_rrect(&f, 39, top, 388, h, 52, th->surfaceContainerHigh, a);
    // the icon lands a little after the card, the words after both
    float pop = fmaxf(0, fminf(1.12f, (v - 0.35f) / 0.6f)), w = fmaxf(0, fminf(1, (v - 0.45f) / 0.45f));
    float ix = 39 + 28 + 24, iy = top + h / 2;
    if (pop > 0.02f) {
        if (N.app && (N.app->icon_image || N.app->draw_icon)) fig_app_icon(&f, a, N.app, ix, iy, 48 * pop);
        else { fig_circle(&f, ix, iy, 24 * pop, th->primaryContainer, a); fig_icon(&f, N.app ? N.app->icon : FIG_ICON_INFO, ix, iy, 28 * pop, th->onPrimaryContainer, a); }
    }
    float tx = 39 + 28 + 48 + 16;
    if (w > 0.02f) {
        fig_layer(fig_text_layer(&FIG_TYPE_TITLE_SMALL, N.title, CARD_WORDS, 1, FIG_TEXT_LEFT), &f, tx, top + 22, th->tertiary, a * w);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.text, CARD_WORDS, 2, fig_arabic_rtl(N.text, NULL) ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT), &f, tx, top + 22 + 32, th->onSurface, a * w);
    }
    if (N.pic && v > 0.5f) {
        int pw = 0, ph = 0;
        uint32_t pv = 0;
        const uint16_t *px = cp_pic(CP_PIC_NOTE, N.pic, &pw, &ph, &pv);
        picHeld = true;
        if (px) {
            const float s = CARD_PIC / (float)(pw > ph ? pw : ph), iw = (float)pw * s, ih = (float)ph * s;
            fig__phone_image(&f, a, px, pw, ph, pv, 39 + 388 - 28 - (CARD_PIC + iw) / 2, top + (h - ih) / 2, iw, ih, FIG_RADIUS_S);
        }
    }
    fig__set_theme(NULL);
}

void fig_notify_touch_cancel(void) { N.down = false; N.dy = 0; fig_spring_to(&N.x, 0); }

bool fig_notify_touch(bool on, float x, float y)
{
    if (on && !N.down) {
        if (!N.on || N.gone || N.y.target == 0) return false;
        float top = card_top();
        if (y < top || y > top + card_h() || x < 39 || x > 427) return false;
        N.down = true; N.moved = false; N.x0 = x; N.y0 = y; N.dy = 0; N.way = 0;
    }
    if (!N.down) return false;
    if (on) {
        const float dx = x - N.x0, dy = y - N.y0;
        if (!N.way && fmaxf(fabsf(dx), fabsf(dy)) > 16) { N.way = fabsf(dx) > fabsf(dy) ? 2 : 1; N.moved = true; }
        N.dy = N.way == 2 ? 0 : dy;
        if (N.way == 2) fig_spring_snap(&N.x, dx);
        return true;
    }
    N.down = false;
    if (N.way == 2) {                                            // to a side: put away for good; not far enough: back
        const bool go = fabsf(N.x.value) > 92;
        fig_spring_to(&N.x, go ? (N.x.value > 0 ? 480 : -480) : 0);
        if (!go) return true;
        N.x.spec = FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL;
        N.gone = true;
        fig_sfx(FIG_SFX_CLICK);
        fig_note_dismiss(fig_note_find(N.id));
        return true;
    }
    if (N.dy < -40) { N.y.value += N.dy / (60 + card_h() + 10); N.dy = 0; hide(); return true; }   // swiped up (kept in the list)
    N.dy = 0;
    if (!N.moved) {
        hide(); fig_sfx(FIG_SFX_CLICK);
        int i = fig_note_find(N.id);
        if (i >= 0) fig_note_open(i);
        else if (N.app && N.app->on_open) N.app->on_open();    // already cleared from the list: its app
    }
    return true;
}

bool fig_notify_showing(void) { return N.on; }
