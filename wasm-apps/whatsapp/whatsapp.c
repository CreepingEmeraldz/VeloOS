// WhatsApp, an app of the Store (not in the firmware): the chats whose messages reached the phone, and an answer by voice, on the
// keyboard or ready-made. WhatsApp has no way in for other apps, so this is what its notifications hold (fig_chats_*, which asks the
// user first). A chat with no message since VeloOS was put on the phone isn't here, and nothing is sent the user didn't say, type or pick.
#include "../util.h"

FIG_APP("whatsapp", "WhatsApp", "8AD7A7", "list");
FIG_ICON("whatsapp.icon");

enum { P_CHATS, P_CHAT, P_ANSWER };
enum { O_STATE, O_ERR, O_N, O_V, O_CAME, O_INTS };
#define CHATS 20
#define LINES 40
#define BUB_W 332.0f                     // a bubble, at most; its words
#define TXT_W 284.0f
#define PIC 152.0f

typedef struct { int id, at, flags, face; char s[200]; } chat_t;          // s: the name, its 0, the last words
typedef struct { int at, flags, pic; char s[520]; } line_t;               // s: who, its 0, the text
static chat_t ch[CHATS];
static line_t ln[LINES];
static int st[2][O_INTS], rc[2], nch, nln, came;
static int open_id, group;
static char name[64];
static double askedAt;

static const char *const READY[] = { "OK", "On my way", "I'll call you back", "Thank you", "Can't talk now", "تمام", "أنا في الطريق" };
#define NREADY ((int)(sizeof READY / sizeof READY[0]))

static const char *second(const char *s) { return s + LEN(s) + 1; }
static int rtl(const char *s)            // its first letter is Arabic or Hebrew
{
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c >= 0xD6 && c <= 0xDF) return 1;
        if ((c | 32) >= 'a' && (c | 32) <= 'z') return 0;
        if (c >= 0xC3 && c < 0xD6) return 0;
    }
    return 0;
}
static int days_of(int y, int m, int d)
{
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400, doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
/// When a message came: "10:42", "Mon", "12 d".
static int when(int t, char *b)
{
    const int now = fig_date(), today = days_of(now / 10000, now / 100 % 100, now % 100), day = t / 86400, m = t % 86400 / 60, h = m / 60;
    if (day >= today || !now) return fig_clock_24h() ? put2(b, put(b, put2(b, 0, h), ":"), m % 60) : put2(b, put(b, putn(b, 0, h % 12 ? h % 12 : 12), ":"), m % 60);
    if (today - day < 7) { memcpy(b, &"MonTueWedThuFriSatSun"[3 * ((day + 3) % 7)], 3); return 3; }
    return put(b, putn(b, 0, today - day), " d");
}
static int cut(const char *s, int n) { const int l = LEN(s); if (l < n) return l; while (n > 0 && (s[n] & 0xC0) == 0x80) n--; return n; }

// ----- the lists -----
static float text_h(const line_t *l)
{
    const char *s = second(l->s);
    if (!*s && l->pic) return 0;
    return fig_text_box(FIG_T_BODY_MEDIUM, *s ? s : "Photo or file", *s ? LEN(s) : 13, 0, 0, l->pic ? TXT_W - 32 : TXT_W, 12, 0, 0, 1);
}
static int named(const line_t *l) { return group && !(l->flags & 1) && l->s[0]; }
static float hs[LINES];
static void edge(void)
{
    const int p = fig_page(), w = p == P_CHAT, n = w ? nln : nch;
    if (p > P_CHAT) return;
    if (n) fig_edge_button("", 0, 0);
    else if (!w && rc[0] == FIG_ERR_BUSY) fig_edge_button(FIG_S("Allow"), 0);
    else if (rc[w] == FIG_OK && st[w][O_STATE] == FIG_CHATS_FAILED) fig_edge_button(FIG_S("Try again"), 0);
    else fig_edge_button("", 0, 0);
}
static void build(int w)
{
    int rows[LINES + 2], n = 0;
    const int *o = st[w];
    if (w) {
        nln = o[O_N] > LINES ? LINES : o[O_N];
        for (int i = 0; i < nln; i++) fig_chat_get(1, i, &ln[i], sizeof ln[i]);
        if (nln) rows[n++] = -92;
        for (int i = 0; i < nln; i++) { hs[i] = text_h(&ln[i]); rows[n++] = (int)(12 + (named(&ln[i]) ? 32 : 0) + (ln[i].pic ? PIC + 8 : 0) + hs[i] + 30 + 10); }
        if (nln) rows[n++] = 92;
    } else {
        nch = o[O_N] > CHATS ? CHATS : o[O_N];
        for (int i = 0; i < nch; i++) fig_chat_get(0, i, &ch[i], sizeof ch[i]);
        if (nch) rows[n++] = -92;
        for (int i = 0; i < nch; i++) rows[n++] = 104;
    }
    fig_list(rows, n * 4, w ? n - 1 : -1);
    edge();
}
static void ask(void) { askedAt = fig_now(); rc[0] = fig_chats_open(1); }
static void look(int w)
{
    const int was = st[w][O_V], had = rc[w], from = st[w][O_STATE];
    rc[w] = fig_chats_state(w, st[w], sizeof st[w]);
    if (rc[w] == FIG_ERR_NOT_FOUND && !w) { ask(); rc[w] = fig_chats_state(w, st[w], sizeof st[w]); }
    if (rc[w] == FIG_OK && (st[w][O_V] != was || had != rc[w])) {
        if (st[w][O_STATE] == FIG_CHATS_COMING && (w ? nln : nch)) return;      // (asked again: what showed stays until it's here)
        build(w);
    } else if (had != rc[w] || from != st[w][O_STATE]) edge();
    if (rc[w] == FIG_OK && st[w][O_CAME] != came) { came = st[w][O_CAME]; if (w) fig_chat_open(open_id); else ask(); }
    else if (!w && rc[w] == FIG_OK && fig_now() - askedAt > 20) ask();
}
FIG_EXPORT(enter) void enter(void)
{
    const int p = fig_page();
    if (p == P_CHATS) { nch = nln = 0; st[0][O_V] = -1; ask(); look(0); came = st[0][O_CAME]; }
    else if (p == P_CHAT) { nln = 0; st[1][O_V] = -1; fig_chat_open(open_id); look(1); }
    else {
        int rows[NREADY + 3];
        rows[0] = -92;
        for (int i = 1; i < NREADY + 3; i++) rows[i] = 92;
        fig_list(rows, sizeof rows, 0);
    }
}
FIG_EXPORT(step) void step(float dt) { (void)dt; if (fig_page() <= P_CHAT) look(fig_page()); }

// ----- the rows -----
static void title(const char *s, int away, float w)
{
    fig_text_box(FIG_T_TITLE_MEDIUM, s, LEN(s), 0, away ? 18 : 32, w, 1, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
    if (away) fig_text(FIG_T_LABEL_SMALL, FIG_S("Saved · phone away"), w / 2, 56, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
}
static void chat_row(const chat_t *c, float w, float h, float r, int pressed)
{
    const int unread = c->flags & 255, grp = c->flags >> 8;
    char b[16];
    fig_fill_rrect(0, 0, w, h, r, FIG_C_SURFACE_CONTAINER, 1);
    if (pressed) fig_fill_rrect(0, 0, w, h, r, FIG_C_ON_SURFACE, 0.1f);
    if (c->face && fig_image_size(c->face)) fig_image(c->face, 20, h / 2 - 34, 68, 68, 34, 1);
    else {
        const int ink = unread ? FIG_C_ON_PRIMARY : FIG_C_ON_PRIMARY_CONTAINER;
        fig_fill_circle(54, h / 2, 34, unread ? FIG_C_PRIMARY : FIG_C_PRIMARY_CONTAINER, 1);
        if (grp) {                       // three heads
            for (int i = -1; i <= 1; i++) { fig_fill_circle(54 + i * 15, h / 2 - (i ? 5 : 8), i ? 5 : 7, ink, 1); fig_fill_rrect(54 + i * 15 - (i ? 7 : 10), h / 2 + 4, i ? 14 : 20, 10, 5, ink, 1); }
        } else { int n = 1; while (n < 4 && (c->s[n] & 0xC0) == 0x80) n++; fig_text(FIG_T_TITLE_MEDIUM, c->s, n, 54, h / 2, FIG_ALIGN_MIDDLE, ink, 1); }
    }
    const int n = when(c->at, b);
    const float tw = fig_text_width(FIG_T_LABEL_SMALL, b, n), x = 104, room = w - x - 28, lw = room - (unread ? 40 : 0);
    fig_text_box(FIG_T_LABEL_MEDIUM, c->s, LEN(c->s), x, 16, room - tw - 10, 1, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
    fig_text(FIG_T_LABEL_SMALL, b, n, x + room, 20, FIG_ALIGN_RIGHT, unread ? FIG_C_PRIMARY : FIG_C_ON_SURFACE_VARIANT, 1);
    const char *s = second(c->s);
    fig_text_box(FIG_T_LABEL_SMALL, s, LEN(s), x, 56, lw, 1, rtl(s) ? FIG_ALIGN_RIGHT : FIG_ALIGN_LEFT, unread ? FIG_C_ON_SURFACE : FIG_C_ON_SURFACE_VARIANT, 1);
    if (unread) {
        const int k = unread > 9 ? put(b, 0, "9+") : putn(b, 0, unread);
        const float bw = unread > 9 ? 38 : 28;
        fig_fill_rrect(x + room - bw, h / 2 + 6, bw, 28, 14, FIG_C_PRIMARY, 1);
        fig_text(FIG_T_LABEL_SMALL, b, k, x + room - bw / 2, h / 2 + 20, FIG_ALIGN_MIDDLE, FIG_C_ON_PRIMARY, 1);
    }
}
static float one_w(const char *s, int n)             // a text's width when it stands on one line, or the most there is
{
    const float w = fig_text_width(FIG_T_BODY_MEDIUM, s, n);
    return w > TXT_W ? TXT_W : w;
}
static void bubble(int i, float w, float h)
{
    const line_t *l = &ln[i];
    const int mine = l->flags & 1, sticker = l->flags & 2;
    const char *s = second(l->s);
    char b[16];
    const int n = when(l->at, b), words = *s || !l->pic, sn = *s ? LEN(s) : 13;
    if (!*s) s = "Photo or file";
    const float tw = fig_text_width(FIG_T_LABEL_SMALL, b, n), nm = named(l) ? 32 : 0, pic = l->pic ? PIC + 8 : 0;
    float nw = nm > 0 ? fig_text_width(FIG_T_LABEL_SMALL, l->s, LEN(l->s)) : 0, in = words ? one_w(s, sn) + 2 : 0;
    if (nw > TXT_W) nw = TXT_W;
    if (nw > in) in = nw;
    if (tw > in) in = tw;
    if (l->pic && in < PIC) in = PIC;
    if (in > BUB_W - 48) in = BUB_W - 48;
    const float bw = in + 48, x = mine ? w - bw - 10 : 10;
    h -= 10;
    if (!sticker) fig_fill_rrect(x, 0, bw, h, 30, mine ? FIG_C_PRIMARY_CONTAINER : FIG_C_SURFACE_CONTAINER, 1);
    if (l->pic) {
        const int z = fig_image_size(l->pic), pw = z >> 16, ph = z & 0xFFFF;
        const float k = z ? PIC / (float)(pw > ph ? pw : ph) : 1, iw = z ? pw * k : PIC, ih = z ? ph * k : PIC, ix = x + (bw - iw) / 2, iy = 12 + nm + (PIC - ih) / 2;
        if (z) fig_image(l->pic, ix, iy, iw, ih, sticker ? 1 : 16, 1); else fig_fill_rrect(ix, iy, iw, ih, 16, FIG_C_SURFACE_CONTAINER_HIGH, 0.6f);
    }
    if (words) fig_text_box(FIG_T_BODY_MEDIUM, s, sn, x + 24, 12 + nm + pic, in + 2, 12, rtl(s) ? FIG_ALIGN_RIGHT : FIG_ALIGN_LEFT, mine ? FIG_C_ON_PRIMARY_CONTAINER : FIG_C_ON_SURFACE, 1);
    fig_text(FIG_T_LABEL_SMALL, b, n, x + bw - 24, h - 34, FIG_ALIGN_RIGHT, FIG_C_ON_SURFACE_VARIANT, 1);
    if (nm > 0) fig_text_box(FIG_T_LABEL_SMALL, l->s, LEN(l->s), x + 24, 10, in, 1, FIG_ALIGN_LEFT, FIG_C_PRIMARY, 1);
}
static void button(const char *s, float w, float h, float r, int pressed, int filled)
{
    fig_fill_rrect(0, 0, w, h, r, filled ? FIG_C_PRIMARY : FIG_C_SURFACE_CONTAINER, 1);
    if (pressed) fig_fill_rrect(0, 0, w, h, r, filled ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE, 0.1f);
    fig_text(FIG_T_LABEL_MEDIUM, s, LEN(s), w / 2, h / 2, FIG_ALIGN_MIDDLE, filled ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE, 1);
}
FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed)
{
    const int p = fig_page();
    if (p == P_ANSWER) {
        if (!i) title(name, 0, w);
        else button(i == 1 ? "Say it" : i == 2 ? "Type it" : READY[i - 3], w, h, r, pressed, i == 1);
    } else if (!i) title(p ? name : "WhatsApp", st[p][O_STATE] == FIG_CHATS_FAILED, w);
    else if (p == P_CHATS) { if (i <= nch) chat_row(&ch[i - 1], w, h, r, pressed); }
    else if (i <= nln) bubble(i - 1, w, h);
    else button("Reply", w, h, r, pressed, 1);
}
FIG_EXPORT(list_tap) void list_tap(int i)
{
    const int p = fig_page();
    if (i <= 0 || (p == P_CHAT && i <= nln)) return;
    fig_sfx(FIG_SFX_CLICK);
    if (p == P_CHATS) {
        const chat_t *c = &ch[i - 1];
        open_id = c->id; group = c->flags >> 8;
        const int n = cut(c->s, sizeof name - 1);
        memcpy(name, c->s, (size_t)n); name[n] = 0;
        fig_page_push();
    } else if (p == P_CHAT) fig_page_push();
    else if (i <= 2) fig_chat_reply(open_id, i == 1 ? FIG_REPLY_VOICE : FIG_REPLY_TYPE, "", 0);
    else fig_chat_reply(open_id, FIG_REPLY_TEXT, READY[i - 3], LEN(READY[i - 3]));
}
FIG_EXPORT(edge_tap) void edge_tap(void) { if (fig_page() == P_CHAT) fig_chat_open(open_id); else ask(); }

// ----- what shows with no list -----
static void page(int icon, const char *t, int tn, const char *s, int n)
{
    fig_fill_circle(233, 134, 48, FIG_C_PRIMARY_CONTAINER, 1);
    fig_icon(icon, 233, 134, 48, FIG_C_ON_PRIMARY_CONTAINER, 1);
    fig_text(FIG_T_TITLE_MEDIUM, t, tn, 233, 218, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_text_box(FIG_T_BODY_MEDIUM, s, n, 53, 244, 360, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
}
FIG_EXPORT(draw) void draw(void)
{
    const int w = fig_page() == P_CHAT, *o = st[w];
    if (fig_page() > P_CHAT || (w ? nln : nch)) return;
    if (!w && rc[0] == FIG_ERR_BUSY) page(FIG_I_LOCK, FIG_S("Your messages"), FIG_S("It shows the chats your phone was notified of"));
    else if (rc[w] != FIG_OK) page(FIG_I_LOCK, FIG_S("Not allowed"), FIG_S("Turn on Messages for it in Settings, Apps"));
    else if (o[O_STATE] == FIG_CHATS_FAILED) {
        char t[48], s[120];
        const int tn = fig_phone_why(o[O_ERR], 0, t, sizeof t), n = fig_phone_why(o[O_ERR], 1, s, sizeof s);
        page(FIG_I_INFO, t, tn, s, n);
    } else if (o[O_STATE] == FIG_CHATS_HERE) page(FIG_I_LIST, w ? name : "No chats yet", w ? LEN(name) : 12, w ? "Its messages are no longer on the phone" : "A chat shows here when its next message reaches your phone", w ? 39 : 58);
    else page(FIG_I_TIMELAPSE, w ? name : "Getting your chats", w ? LEN(name) : 18, "", 0);
}
