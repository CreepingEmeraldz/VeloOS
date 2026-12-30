// Notes for a watch with a phone and no computer (apps/notes keeps its notes on a Mac through figOS Link, which the CMF
// Watch Pro 2 doesn't have). A note is said: IDK Companion writes the words down (core/companion.h, CP_DICTATE) and they
// are kept here, on the watch. It can be read, edited and deleted with the phone away; only new words need it.
//   main    the notes, the last changed first; "New" at the end (or in the middle of the glass while there are none)
//   note    the text (fig_textview): a tap puts the cursor, its mic adds words there, delete and undo beside it. The top
//           bar's button has what a note's text doesn't: say more at its end, delete it.
// A note is one key of the store ("n" + its number, 8 digits): when it was changed (u32 UTC), then its text. It is written
// 1.5 s after the last change and when its screen goes. Memory: taken when a screen opens, given back when the last goes.
#include "memo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../components/figos/core/companion.h"
#include "../../components/figos/core/voice_clip.h"
#include "../../components/figos/sys/fig_clock.h"
#include "../../components/figos/ui/phone_ui.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_err.h"
#include "fig_list.h"
#include "fig_menu.h"
#include "fig_store.h"
#include "fig_textview.h"

#define C FIG_REF_C
#define NOTES_MAX 60                     // a list holds 64 rows
#define TEXT_MAX 3900                    // a value of the store is 3,968 bytes
#define SAVE_S 1.5
#define HEAD 72                          // the bytes of a note its row shows

typedef struct { uint32_t id, at; char first[HEAD]; } row_t;
typedef struct {
    fig_list_t L;
    row_t row[NOTES_MAX];
    char sub[NOTES_MAX][24];
    int n, last;                         // last: the greatest number used
    fig_textview_t *tv;
    uint32_t open;                       // the note on screen (0: none), its number
    bool fresh;                          // opened to be spoken: listening starts as its screen comes
    bool dirty, full;
    double dirtyAt;
    char meta[24];
    uint32_t dict;                       // the dictation on its way (0: none)
} ui_t;
static ui_t *U;
static uint32_t dictId;
static bool waitTold;

static fig_screen_t *note;               // its touches and its swipe change (PSRAM)
static const fig_screen_t MAIN, NOTE;
static void changed(fig_textview_t *tv, const fig_text_op_t *op);
static void mic(fig_textview_t *tv, int ev);

// ----- the store -----

static void key_of(uint32_t id, char *k) { snprintf(k, 12, "n%08lu", (unsigned long)id); }

static void when(uint32_t at, char *o, size_t cap)
{
    time_t t = at, now = time(NULL);
    struct tm a, b;
    localtime_r(&t, &a); localtime_r(&now, &b);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) fig__clock_hm(&a, o, cap, true);
    else strftime(o, cap, "%d %b", &a);
}

static void each(const char *key, int len, void *ctx)
{
    (void)ctx;
    if (U->n == NOTES_MAX || len < 4) return;
    row_t *r = &U->row[U->n];
    r->id = (uint32_t)strtoul(key + 1, NULL, 10);
    if (r->id) U->n++;
}
static int newer(const void *a, const void *b)
{
    const row_t *x = a, *y = b;
    return x->at != y->at ? (x->at < y->at ? 1 : -1) : x->id < y->id ? 1 : -1;
}
/// A row's words: the first line; at a whole character.
static void first_line(char *to, const char *s, int n)
{
    int k = 0;
    while (k < n && s[k] && s[k] != '\n') k++;
    if (k > HEAD - 1) k = HEAD - 1;
    while (k > 0 && k < n && ((uint8_t)s[k] & 0xC0) == 0x80) k--;
    memcpy(to, s, (size_t)k); to[k] = 0;
}
static void load_all(void)
{
    U->n = 0; U->last = 0;
    fig_store_keys(&MEMO_APP, "n", each, NULL);
    for (int i = 0; i < U->n; i++) {
        char k[12], b[4 + HEAD + 4];
        int len = 0;
        key_of(U->row[i].id, k);
        fig_store_get(&MEMO_APP, k, b, sizeof b, &len);      // (TOO_BIG: its beginning, which is all a row shows)
        if (len > (int)sizeof b) len = sizeof b;
        memcpy(&U->row[i].at, b, 4);
        first_line(U->row[i].first, b + 4, len - 4);
        if ((int)U->row[i].id > U->last) U->last = (int)U->row[i].id;
    }
    qsort(U->row, (size_t)U->n, sizeof U->row[0], newer);
}

static void save(void)
{
    if (!U || !U->dirty || !U->open || !U->tv) return;
    int n;
    const char *t = fig_textview_text(U->tv, &n);
    char k[12];
    key_of(U->open, k);
    U->dirty = false;
    if (!n) { fig_store_delete(&MEMO_APP, k); return; }      // nothing left in it: no note
    uint8_t *b = heap_caps_malloc((size_t)n + 4, MALLOC_CAP_SPIRAM);
    uint32_t at = (uint32_t)time(NULL);
    fig_err_t e = FIG_ERR_NO_MEM;
    if (b) { memcpy(b, &at, 4); memcpy(b + 4, t, (size_t)n); e = fig_store_put(&MEMO_APP, k, b, n + 4); }
    heap_caps_free(b);
    if (e != FIG_OK) { U->dirty = true; U->dirtyAt = fig_now() + 10; fig_confirm_show(false, "Not saved: storage full", &MEMO_APP); }
}

// ----- the list -----

static bool ui(void)
{
    if (!note) { note = heap_caps_malloc(sizeof *note, MALLOC_CAP_SPIRAM); if (note) *note = NOTE; }
    if (!U && note) U = heap_caps_calloc(1, sizeof *U, MALLOC_CAP_SPIRAM);
    return U != NULL;
}
static void draw_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)L;
    if (i == 0) { fig_list_header(f, a, "Notes", w / 2, 32); return; }
    fig__phone_row(f, a, w, h, r, pressed, FIG_ICON_EDIT, U->row[i - 1].first, U->sub[i - 1]);
}
static void build(void)
{
    load_all();
    fig_list_t *L = &U->L;
    L->n = U->n + 1;
    L->draw = draw_row;
    L->h[0] = FIG_LIST_HEADER_H; L->w[0] = FIG_LIST_HEADER_W; L->r0[0] = 0;
    for (int i = 1; i < L->n; i++) {
        L->h[i] = FIG_PHONE_ROW_H; L->w[i] = FIG_ROW_W; L->r0[i] = FIG_RADIUS_L;
        when(U->row[i - 1].at, U->sub[i - 1], sizeof U->sub[0]);
    }
    fig_list_footer(L, FIG_ICON_MIC, "New", false);
    fig_list_reset(L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void open_note(uint32_t id, bool speak)
{
    save();
    if (!U->tv) U->tv = fig_textview_alloc(&MEMO_APP);
    char *b = heap_caps_malloc(FIG_STORE_VALUE_MAX, MALLOC_CAP_SPIRAM);
    if (!U->tv || !b) { heap_caps_free(b); fig_confirm_show(false, cp_err_title(CP_ERR_MEMORY), &MEMO_APP); return; }
    char k[12];
    int len = 4;
    uint32_t at = (uint32_t)time(NULL);
    memcpy(b, &at, 4);
    key_of(id, k);
    if (!speak) fig_store_get(&MEMO_APP, k, b, FIG_STORE_VALUE_MAX, &len);
    if (len < 4) len = 4;
    memcpy(&at, b, 4);
    when(at, U->meta, sizeof U->meta);
    U->open = id; U->fresh = speak; U->dirty = U->full = false; U->dict = 0;
    *note = NOTE;
    U->tv->on_change = changed; U->tv->on_mic = mic;
    U->tv->editable = true; U->tv->title_first_line = true; U->tv->meta = speak ? NULL : U->meta;
    fig_textview_set(U->tv, b + 4, len - 4);
    heap_caps_free(b);
    fig_nav_push(note, FIG_ENTER_PUSH);
}
static void new_note(void)
{
    if (U->n == NOTES_MAX) { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, "Delete a note first", &MEMO_APP); return; }
    fig_sfx(FIG_SFX_CLICK);
    open_note((uint32_t)++U->last, true);
}
static void enter(void) { if (ui()) build(); }
static bool listShown;                   // the list was on top last frame: it is read again when it comes back
static void step(float dt)
{
    if (!U) return;
    if (!listShown) { listShown = true; save(); build(); }
    if (U->n) fig_list_step(&U->L, dt);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!U) return;
    if (U->n) fig_list_draw(&U->L, f, a);
    else fig__phone_page(f, a, FIG_ICON_EDIT, "No notes yet", "Say one, and your phone writes it down");
}
static void press(float x, float y, bool d) { if (U && U->n) fig_list_press(&U->L, x, y, d); }
static bool drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return U && U->n && fig_list_drag(&U->L, p, axis, dy); }
static void tap(float x, float y)
{
    int i = U && U->n ? fig_list_hit(&U->L, x, y) : 0;
    if (i == FIG_LIST_FOOTER) new_note();
    else if (i > 0) { fig_sfx(FIG_SFX_CLICK); open_note(U->row[i - 1].id, false); }
}
static const char *edge(int *icon, bool *tonal) { *icon = FIG_ICON_MIC; (void)tonal; return U && !U->n ? "New" : NULL; }
static const fig_screen_t MAIN = { .name = "memo", .app = &MEMO_APP, .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap,
                                   .drag = drag, .edge_action = edge, .edge_tap = new_note };

// ----- a note -----

static void changed(fig_textview_t *tv, const fig_text_op_t *op)
{
    (void)op;
    int n;
    fig_textview_text(tv, &n);
    U->dirty = true; U->dirtyAt = fig_now();
    if (n > TEXT_MAX && !U->full) {      // past what a note holds: that change is taken back
        U->full = true;
        fig_textview_undo(tv);
        U->full = false;
        fig_confirm_show(false, "This note is full", &MEMO_APP);
    }
}

static void allowed(bool yes, void *ctx) { (void)ctx; if (yes && U && U->tv && fig_nav_top() == note) mic(U->tv, FIG_TV_MIC_START); }
static void gone(void)                   // the dictation ends with nothing put in; a note never said is left
{
    if (U->tv && U->dict) fig_textview_unpend(U->tv, U->dict);
    U->dict = 0;
    int n;
    fig_textview_text(U->tv, &n);
    if (!n && fig_nav_top() == note) fig_nav_back();
}
static void failed(cp_err_t e) { fig_sfx(FIG_SFX_FAILURE); gone(); fig_confirm_show(false, cp_err_title(e), &MEMO_APP); }

static void mic(fig_textview_t *tv, int ev)
{
    if (ev == FIG_TV_MIC_START) {
        if (U->dict) return;
        fig_perm_t p = fig_permission(&MEMO_APP, FIG_PERM_MIC);
        if (p == FIG_PERM_ASK) { fig_permission_request(&MEMO_APP, FIG_PERM_MIC, allowed, NULL); return; }
        if (p == FIG_PERM_DENIED) { fig_confirm_show(false, "Mic off in Settings", &MEMO_APP); return; }
        if (!cp_on()) { failed(CP_ERR_OFFLINE); return; }
        if (!fig_mic_start(&MEMO_APP)) { failed(CP_ERR_MIC); return; }
        int len;
        fig_textview_text(tv, &len);
        if (fig_textview_state(tv) == FIG_TV_IDLE) fig_textview_caret(tv, len);
        U->dict = ++dictId ? dictId : ++dictId;
        waitTold = false;
        if (!fig_textview_pending(tv, U->dict)) { vc_free(fig_mic_take(&MEMO_APP)); U->dict = 0; }
        return;
    }
    bool listening = false;
    if (!U->dict || fig_textview_pending_id(tv, &listening) != U->dict || !listening) return;
    voice_clip_t *c = fig_mic_take(&MEMO_APP);
    if (ev == FIG_TV_MIC_CANCEL) { vc_free(c); gone(); return; }
    if (!c || !vc_speech(c)) { failed(c ? CP_ERR_NO_SPEECH : CP_ERR_MIC); vc_free(c); return; }
    fig_sfx(FIG_SFX_CLICK);
    fig_textview_pending_wait(tv, U->dict, NULL);
    cp_reply_voice(CP_DICTATE, c);  // (what fails shows in its state, below)
}

static void n_step(float dt)
{
    if (!U || !U->tv || !note) return;
    listShown = false;
    fig_textview_step(U->tv, dt);
    note->swipe = fig_textview_swipe(U->tv);
    fig_screen_keep_on(&MEMO_APP, U->dict != 0);
    if (U->fresh && fig_nav_top() == note && !fig_nav_moving()) { U->fresh = false; mic(U->tv, FIG_TV_MIC_START); }
    bool listening = false;
    if (U->dict && fig_textview_pending_id(U->tv, &listening) == U->dict) {
        if (listening) {
            if (!fig_mic_live()) failed(CP_ERR_MIC);         // (the system stopped it)
            else if (fig_mic_seconds() > 28) mic(U->tv, FIG_TV_MIC_STOP);
            return;
        }
        cp_ask_t a;
        cp_ask(&a);
        if (a.state == CP_FAILED) { cp_err_t e = a.err; cp_ask_cancel(); failed(e); }
        else if (a.state == CP_DONE) {
            uint32_t id = U->dict;
            U->dict = 0;
            if (a.answer[0]) { fig_textview_resolve(U->tv, id, a.answer, (int)strlen(a.answer)); fig_sfx(FIG_SFX_SUCCESS); }
            else fig_textview_unpend(U->tv, id);
            cp_ask_cancel();
        }
    } else if (U->dict) { cp_ask_cancel(); U->dict = 0; }    // its pill went (the text was put away)
    if (U->dirty && fig_now() - U->dirtyAt > SAVE_S) save();
}
static const fig_top_bar_t *bar(void);
static void n_touch(bool on, float x, float y, double t)
{
    static bool down, onBar;             // (a raw screen reads the taps on its own top bar)
    if (!U || !U->tv) return;
    if (on && !down) { onBar = bar()->hidden < 0.5f && fig_top_bar_hit(bar(), x, y) == 0; fig_top_bar_pressed(onBar ? 0 : -1); }
    if (!onBar) fig_textview_touch(U->tv, on, x, y, t);
    else if (!on && down) {
        fig_top_bar_pressed(-1);
        if (!fig_nav_raw_cancel()) { fig_sfx(FIG_SFX_CLICK); fig_top_bar_open(bar(), 0); }
    }
    down = on;
}
static void n_draw(const fig_xf_t *f, float a)
{
    if (!U || !U->tv) return;
    int n;
    fig_textview_text(U->tv, &n);
    if (!n && U->dict) {
        bool l;
        fig_textview_pending_id(U->tv, &l);
        fig_text_mid(&FIG_TYPE_TITLE_LARGE, l ? "Listening" : "Writing it down", f, C, 196, fig_theme()->onSurface, a);
        if (l) fig_text_mid(&FIG_TYPE_BODY_MEDIUM, "Tap the mic to finish", f, C, 240, fig_theme()->onSurfaceVariant, a);
    }
    fig_textview_draw(U->tv, f, a);
}
static void n_moving(const fig_xf_t *f, float a) { if (U && U->tv) fig_textview_draw_moving(U->tv, f, a); }
static bool n_box(int b[4]) { return U && U->tv && fig_textview_moving_box(U->tv, b); }
static bool n_top(void)                  // editing ends first; then the top button is the OS's
{
    if (!U || !U->tv || !fig_textview_end_editing(U->tv)) return false;
    fig_sfx(FIG_SFX_CLICK);
    return true;
}

static void really(void *ctx)
{
    (void)ctx;
    if (!U || !U->open) return;
    char k[12];
    key_of(U->open, k);
    U->dirty = false; U->open = 0;
    fig_store_delete(&MEMO_APP, k);
    fig_confirm_show(true, "Deleted", &MEMO_APP);
    fig_nav_back();
}
static int m_count(void) { return 2; }
static void m_item(int i, fig_menu_item_t *o)
{
    o->kind = FIG_MENU_ACTION;
    if (i == 0) { o->icon = FIG_ICON_MIC; o->label = "Say more"; o->sub = "Added at the end"; }
    else { o->icon = FIG_ICON_CLOSE; o->label = "Delete note"; }
}
static void m_pick(int i)
{
    if (!U || !U->tv) return;
    if (i == 1) {
        fig_alert_open(&(fig_alert_t){ .app = &MEMO_APP, .icon = FIG_ICON_CLOSE, .title = "Delete this note?", .text = "It can't be brought back.", .on_confirm = really });
        return;
    }
    int n;
    const char *t = fig_textview_text(U->tv, &n);
    fig_textview_caret(U->tv, n);
    if (n && t[n - 1] != '\n') fig_textview_insert(U->tv, "\n", 1);
    mic(U->tv, FIG_TV_MIC_START);
}
static const fig_menu_t MENU = { .app = &MEMO_APP, .title = "Note", .count = m_count, .item = m_item, .pick = m_pick };
static const fig_top_bar_t *bar(void)
{
    static fig_top_bar_t b;
    float gone = U && U->tv ? fig_textview_scrolled(U->tv) / 24 : 0;     // (the text comes up under it)
    gone = fig_mic_live() || gone > 1 ? 1 : gone < 0 ? 0 : gone;
    b = (fig_top_bar_t){ .n = 1, .hidden = gone, .slot = { { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_EDIT, .label = "Note", .menu = &MENU } } };
    return &b;
}
static const fig_screen_t NOTE = { .name = "memo-note", .app = &MEMO_APP, .step = n_step, .draw = n_draw, .draw_moving = n_moving, .moving_box = n_box,
                                   .raw = n_touch, .top_press = n_top, .top_bar = bar };

// ----- the app -----

static void on_open(void) { fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static void on_lock(void) { save(); }
static void on_frame(float dt)
{
    (void)dt;
    if (!U || fig_nav_moving() || fig_nav_on_stack(&MAIN) || (note && fig_nav_on_stack(note))) return;
    save();                              // both screens went, home or back
    if (U->dict) cp_ask_cancel();
    listShown = false;
    fig_textview_free(U->tv);
    heap_caps_free(U);
    U = NULL;
}

// a page with its corner turned, on the app's yellow
static void draw_icon(const fig_xf_t *f, float a, float cx, float cy, float d)
{
    const fig_theme_t *th = fig_theme_for_seed(MEMO_APP.seed);
    const float r = d / 2, w = 0.84f * r, h = 1.02f * r;
    fig_circle(f, cx, cy, r, th->primary, a);
    fig_rrect(f, cx - w / 2, cy - h / 2, w, h, 0.16f * r, th->onPrimary, a);
    for (int i = 0; i < 3; i++)
        fig_rrect(f, cx - w * 0.30f, cy - h * 0.24f + (float)i * h * 0.20f, i == 2 ? w * 0.36f : w * 0.60f, 0.075f * r, FIG_RADIUS_FULL(0.075f * r), th->primary, a);
}

const fig_app_t MEMO_APP = { .id = "memo", .name = "Notes", .icon = FIG_ICON_EDIT, .draw_icon = draw_icon, .seed = 0xFACD35, .optional = true,
                             .on_open = on_open, .on_frame = on_frame, .on_lock = on_lock };
