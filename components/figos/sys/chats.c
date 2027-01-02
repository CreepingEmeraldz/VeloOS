// The phone's chats for an installed app (tools/wasm/figos_app.h, fig_chats_*): what core/companion.h has of them, only for the app in
// front that the user allowed to read messages (FIG_PERM_MESSAGES), which is asked the first time. The last list and each chat's messages are
// kept in that app's own store, so they can be read with the phone away, and go when the app does.
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "chats.h"
#include "companion.h"
#include "esp_heap_caps.h"
#include "figos.h"
#include "voice_ui.h"

#define KEEP_MAX 3900                    // a value of the store's, at most

static const fig_app_t *own;             // whose the chats are now
static const fig_screen_t *at;           // the page that showed when a chat was opened
static uint32_t cv, lv;                  // what is kept already
static int kind;
extern void fig__nav_back_to(const fig_screen_t *s);

/// A time as the watch's clock has it: seconds since 1970 in local time (an app has no time zones).
static int32_t local(uint32_t wall)
{
    const time_t t = (time_t)wall;
    struct tm a, b;
    localtime_r(&t, &a); gmtime_r(&t, &b);
    int d = a.tm_yday - b.tm_yday;
    if (a.tm_year != b.tm_year) d = a.tm_year > b.tm_year ? 1 : -1;
    return (int32_t)(wall + (uint32_t)(((d * 24 + a.tm_hour - b.tm_hour) * 60 + a.tm_min - b.tm_min) * 60));
}
static bool may(const fig_app_t *a) { return a && fig_permission(a, FIG_PERM_MESSAGES) == FIG_PERM_ALLOWED; }

static void kept(const char *key, void (*put)(const void *, int))
{
    char *b = heap_caps_malloc(KEEP_MAX, MALLOC_CAP_SPIRAM);
    int n = 0;
    if (b && fig_store_get(own, key, b, KEEP_MAX, &n) == FIG_OK && n > 1) put(b, n);
    heap_caps_free(b);
}
static void put_if_new(const char *key, const void *b, int n)
{
    char *was = heap_caps_malloc(KEEP_MAX, MALLOC_CAP_SPIRAM);
    int had = 0;
    const bool same = was && fig_store_get(own, key, was, KEEP_MAX, &had) == FIG_OK && had == n && !memcmp(was, b, (size_t)n);
    heap_caps_free(was);
    if (!same) fig_store_put(own, key, b, n);            // (flash is written only for news)
}
typedef struct { char key[CP_CHATS_MAX][12]; int n; } old_t;
static void each_kept(const char *key, int size, void *ctx)
{
    (void)size;
    old_t *o = ctx;
    cp_chat_t c;
    for (int i = 0; cp_chat(i, &c); i++) {
        char k[12];
        snprintf(k, sizeof k, "m%08lx", (unsigned long)c.id);
        if (!strcmp(k, key)) return;
    }
    if (o->n < CP_CHATS_MAX && strlen(key) == 9) snprintf(o->key[o->n++], sizeof o->key[0], "%s", key);
}
static void chats_keep(void)
{
    int n;
    const void *b = cp_chats_blob(&n);
    if (!b || n > KEEP_MAX) return;
    put_if_new("chats", b, n);
    old_t *o = heap_caps_calloc(1, sizeof *o, MALLOC_CAP_SPIRAM);    // (the messages of chats that are no longer in the list)
    if (!o) return;
    fig_store_keys(own, "m", each_kept, o);
    for (int i = 0; i < o->n; i++) fig_store_delete(own, o->key[i]);
    heap_caps_free(o);
}
static void lines_keep(void)
{
    int n;
    const char *b = cp_lines_blob(&n);
    if (!b || n < 5) return;
    char *c = heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM), k[12];
    if (!c) return;
    int p0 = 4;                          // (the oldest go until it fits: each is a time, its flags, two strings)
    while (n - p0 + 4 > KEEP_MAX) for (int z = 0, p = p0 + 5; p0 < n; p++) if (p >= n || (!b[p] && ++z == 2)) { p0 = p + 1; break; }
    memcpy(c, b, 4);
    if (p0 < n) {
        memcpy(c + 4, b + p0, (size_t)(n - p0));
        snprintf(k, sizeof k, "m%08lx", (unsigned long)cp_chat_open());
        put_if_new(k, c, 4 + n - p0);
    }
    heap_caps_free(c);
}

int fig__chats_open(const fig_app_t *a, int app)
{
    if (fig_app_foreground() != a) return FIG_ERR_DENIED;
    const fig_perm_t p = fig_permission(a, FIG_PERM_MESSAGES);
    if (p == FIG_PERM_ASK) { fig_permission_request(a, FIG_PERM_MESSAGES, NULL, NULL); return FIG_ERR_BUSY; }
    if (p != FIG_PERM_ALLOWED) return FIG_ERR_DENIED;
    if (own != a) fig__chats_end(own);
    own = a; kind = app;
    int n;
    if (!cp_chats_blob(&n)) kept("chats", cp_chats_put);
    return cp_chats_ask(app);
}
int fig__chat_open(const fig_app_t *a, uint32_t id)
{
    if (own != a || !may(a) || fig_app_foreground() != a) return FIG_ERR_DENIED;
    const bool other = id != cp_chat_open();
    at = fig_nav_top();
    const int r = cp_lines_ask(id);
    if (other) {
        char k[12];
        snprintf(k, sizeof k, "m%08lx", (unsigned long)id);
        kept(k, cp_lines_put);                           // (at once; what the phone answers takes its place)
    }
    return r;
}
int fig__chats_state(const fig_app_t *a, bool lines, int32_t o[5])
{
    const fig_perm_t p = fig_permission(a, FIG_PERM_MESSAGES);
    if (p != FIG_PERM_ALLOWED) return p == FIG_PERM_ASK ? FIG_ERR_BUSY : FIG_ERR_DENIED;
    if (own != a) return FIG_ERR_NOT_FOUND;
    cp_err_t e = CP_OK;
    int n = 0;
    uint32_t v = 0;
    const cp_state_t s = lines ? cp_lines(&e, &n, &v) : cp_chats(&e, &n, &v);
    if (s == CP_DONE && n && v != (lines ? lv : cv)) { if (lines) { lv = v; lines_keep(); } else { cv = v; chats_keep(); } }
    o[0] = s == CP_DONE ? 2 : s == CP_FAILED ? 3 : s == CP_IDLE ? 0 : 1; o[1] = (int32_t)e; o[2] = n; o[3] = (int32_t)v; o[4] = (int32_t)cp_notes_came();
    return FIG_OK;
}
static int two(uint8_t *out, int cap, const int32_t *h, int nh, const char *s, const char *t)
{
    const int a = (int)strlen(s) + 1, b = (int)strlen(t) + 1, n = nh * 4 + a + b;
    if (cap < nh * 4 + 2) return FIG_ERR_ARG;
    memcpy(out, h, (size_t)nh * 4);
    char *p = (char *)out + nh * 4;
    int room = cap - nh * 4;
    const int ca = a < room - 1 ? a : room - 1;          // (cut to what fits: both end in 0)
    memcpy(p, s, (size_t)ca); p[ca - 1] = 0;
    p += ca; room -= ca;
    const int cb = b < room ? b : room;
    memcpy(p, t, (size_t)cb); p[cb - 1] = 0;
    return n < cap ? n : cap;
}
int fig__chat_at(const fig_app_t *a, bool lines, int i, void *out, int cap)
{
    if (own != a || !may(a)) return FIG_ERR_DENIED;
    cp_chat_t c;
    cp_line_t l;
    if (lines) {
        if (!cp_line(i, &l)) return 0;
        const int32_t h[3] = { local(l.wall), l.mine | l.sticker << 1, l.pic ? FIG__CHAT_PIC + l.pic : 0 };
        return two(out, cap, h, 3, l.who, l.text);
    }
    if (!cp_chat(i, &c)) return 0;
    const int32_t h[4] = { (int32_t)c.id, local(c.wall), c.unread | c.group << 8, c.face ? FIG__CHAT_FACE + c.face : 0 };
    return two(out, cap, h, 4, c.name, c.last);
}
/// A face or a message's picture, while what shows is the phone's word (a kept one's numbers may be another's by now).
const uint16_t *fig__chat_pic(const fig_app_t *a, int i, int *w, int *h, uint32_t *v)
{
    if (own != a || !may(a)) return NULL;
    const bool note = i >= FIG__CHAT_PIC;
    if ((note ? cp_lines(NULL, NULL, NULL) : cp_chats(NULL, NULL, NULL)) != CP_DONE) return NULL;
    return cp_pic(note ? CP_PIC_NOTE : CP_PIC_FACE, i - (note ? FIG__CHAT_PIC : FIG__CHAT_FACE), w, h, v);
}

// ----- an answer: always what the user just said, typed or picked, and through the system's own screens, which show it going -----
static uint32_t to;
static const fig_screen_t *from;
static void answered(void)
{
    if (from && fig_nav_has(from)) fig__nav_back_to(from); else fig_nav_back();
    if (own && cp_chat_open() == to) cp_lines_ask(to);
}
static void typed(const char *s) { if (s[0]) fig__reply_text(to, s, answered); }
int fig__chat_reply(const fig_app_t *a, uint32_t id, int how, const char *text)
{
    if (own != a || !may(a) || fig_app_foreground() != a) return FIG_ERR_DENIED;
    to = id; from = at && fig_nav_on_stack(at) ? at : fig_nav_top();      // (back in the chat, past the page of answers)
    if (how == 1) fig__reply_voice(id, answered);
    else if (how == 2) fig__type_words("A message", "Send", typed);
    else if (text[0]) fig__reply_text(id, text, answered);
    else return FIG_ERR_ARG;
    return FIG_OK;
}
void fig__chats_end(const fig_app_t *a)
{
    if (!own || own != a) return;
    own = NULL; at = NULL; cv = lv = 0;
    cp_chats_drop();
    cp_pic_drop(CP_PIC_FACE); cp_pic_drop(CP_PIC_NOTE);
}
/// Each frame of the app's, with the page that stays under all its others: a chat left is a chat closed (its messages come as cards again).
void fig__chats_frame(const fig_app_t *a, const fig_screen_t *base)
{
    if (own != a || fig_nav_moving()) return;
    if (!fig_nav_on_stack(base) || !may(a)) { fig__chats_end(a); return; }
    if (cp_chat_open() && at && !fig_nav_on_stack(at)) { cp_lines_drop(); cp_pic_drop(CP_PIC_NOTE); at = NULL; }
    if (cp_chat_open()) cp_pic_trim(CP_PIC_NOTE, 10);    // (as they came: some 10 KB each)
}
