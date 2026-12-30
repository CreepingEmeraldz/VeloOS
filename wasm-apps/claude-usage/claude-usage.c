// Claude Usage as an installable app: how much of Claude's 5-hour session and of its week is used, and when each starts
// again. The phone reads them (IDK Companion, R1Q 0x20) from the address in its settings; the last answer stays here.
// The idea comes from the Claude usage app by Egor Kolesnikov; the code is written anew.
#include "../util.h"

FIG_APP("claude-usage", "Claude Usage", "D97757", "timelapse");
FIG_ICON("claude-usage.icon");

#define ASK 0x20
#define KEPT 0x31555343
static struct { int magic, pct[2], end[2], at; } C;             // %, -1: not told; the minute each starts again; when told
static int waiting, seq;
static double since;
static char why[128]; static int nwhy;                          // what went wrong, in the phone's words

/// Minutes on the local clock, since a day long gone (-1: no time yet).
static int minute(void)
{
    int d = fig_date(), s = fig_clock();
    if (!d || s < 0) return -1;
    int y = d / 10000, m = d / 100 % 100;
    if (m < 3) { y--; m += 12; }
    return (365 * (y - 2000) + (y / 4 - y / 100 + y / 400) + (153 * (m - 3) + 2) / 5 + d % 100) * 1440 + s / 60;
}
static void edge(void) { if (waiting) fig_edge_button("", 0, 0); else fig_edge_button(FIG_S("Refresh"), 0); }
static void fail(const char *s, int n) { waiting = 0; nwhy = n > (int)sizeof why ? (int)sizeof why : n; memcpy(why, s, (size_t)nwhy); edge(); }
static void ask(void)
{
    const uint8_t q[] = { 'R', '1', 'Q', (uint8_t)++seq, ASK };
    int r = fig_phone_send(q, sizeof q);
    if (r == FIG_OK) { waiting = 1; since = fig_now(); nwhy = 0; edge(); }
    else fail(FIG_S("Your phone isn\u2019t connected."));
}
FIG_EXPORT(enter) void enter(void)
{
    if (fig_store_get(FIG_S("last"), &C, sizeof C) != (int)sizeof C || C.magic != KEPT) C.magic = 0;
    ask();
}

/// "42 8100 63 342000 120": the session's % and the seconds it has left, the week's, and how old they are.
static void take(const char *s, int n)
{
    int v[5] = { -1, 0, -1, 0, 0 }, k = 0, i = 0, now = minute();
    while (k < 5 && i < n) {
        int neg = s[i] == '-', x = 0, digits = 0;
        for (i += neg; i < n && s[i] >= '0' && s[i] <= '9'; i++) { if (x < 100000000) x = x * 10 + s[i] - '0'; digits++; }
        if (!digits) return fail(FIG_S("IDK Companion on your phone is too old for this."));
        v[k++] = neg ? -x : x;
        while (i < n && s[i] == ' ') i++;
    }
    if (k < 5) return fail(FIG_S("IDK Companion on your phone is too old for this."));
    C.magic = KEPT;
    C.at = now < 0 ? -1 : now - v[4] / 60;
    for (int j = 0; j < 2; j++) { C.pct[j] = v[2 * j]; C.end[j] = now + (v[2 * j + 1] + 59) / 60; }
    fig_store_put(FIG_S("last"), &C, sizeof C);
    waiting = 0;
    edge();
    fig_sfx(FIG_SFX_SUCCESS);
}
FIG_EXPORT(step) void step(float dt)
{
    char m[FIG_PHONE_MSG];
    (void)dt;
    for (int k = 0, n; k < 4 && (n = fig_phone_recv(m, sizeof m)) > 0; k++) {
        if (n < 6 || memcmp(m, "R1A", 3) || (uint8_t)m[3] != (uint8_t)seq || !waiting) continue;
        if (m[5] & 2) fail(m + 6, n - 6); else take(m + 6, n - 6);
    }
    if (waiting && fig_now() - since > 45) fail(FIG_S("No answer. Open IDK Companion on your phone."));
}
FIG_EXPORT(edge_tap) void edge_tap(void) { fig_sfx(FIG_SFX_CLICK); ask(); }

static int put_left(char *b, int n, int m)                      // "2 h 15 min", "3 d 4 h"
{
    if (m >= 1440) return put(b, putn(b, put(b, putn(b, n, m / 1440), " d "), m % 1440 / 60), " h");
    if (m >= 60) n = put(b, putn(b, n, m / 60), " h ");
    return put(b, putn(b, n, m % 60), " min");
}
static int used(int j, int now) { return now >= 0 && now >= C.end[j] ? 0 : C.pct[j]; }
static int tone(int pct) { return pct >= 90 ? FIG_C_ERROR : pct >= 75 ? FIG_C_WARNING : FIG_C_PRIMARY; }
static void ring(float r, float w, int pct, int color)          // open at the bottom, where the button is
{
    fig_arc(233, 233, r, w, 150, 390, FIG_C_TRACK, 1);
    if (pct > 0) fig_arc(233, 233, r, w, 150, 150 + 2.4f * (pct > 100 ? 100 : pct), color, 1);
}
FIG_EXPORT(draw) void draw(void)
{
    char b[64];
    int n, now = minute();
    if (!C.magic) {
        if (waiting) {
            fig_icon(FIG_I_TIMELAPSE, 233, 150, 64, FIG_C_PRIMARY, 1);
            fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Asking your phone"), 233, 204, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
            fig_text_box(FIG_T_BODY_MEDIUM, FIG_S("Allow it in IDK Companion the first time."), 73, 252, 320, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        } else {
            fig_icon(FIG_I_INFO, 233, 96, 64, FIG_C_PRIMARY, 1);
            fig_text(FIG_T_TITLE_MEDIUM, FIG_S("No usage yet"), 233, 144, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
            fig_text_box(FIG_T_BODY_MEDIUM, why, nwhy, 63, 194, 340, 4, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        }
        return;
    }
    int s = used(0, now), w = used(1, now);
    ring(215, 18, s, s < 0 ? FIG_C_TRACK : tone(s));
    ring(189, 10, w, w < 0 ? FIG_C_TRACK : FIG_C_TERTIARY);
    fig_text(FIG_T_LABEL_SMALL, FIG_S("Session"), 233, 78, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    n = s < 0 ? put(b, 0, "--") : put(b, putn(b, 0, s), "%");
    fig_text(FIG_T_NUMERAL_MEDIUM, b, n, 233, 148, FIG_ALIGN_MIDDLE, s < 0 ? FIG_C_ON_SURFACE : tone(s), 1);
    n = s < 0 ? 0 : now >= 0 && now >= C.end[0] ? put(b, 0, "Starts again now") : put_left(b, put(b, 0, "New in "), C.end[0] - now);
    fig_text(FIG_T_BODY_SMALL, b, n, 233, 190, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    fig_fill_rrect(103, 232, 260, 2, 1, FIG_C_OUTLINE_VARIANT, 0.6f);
    n = put(b, 0, "Week ");
    n = w < 0 ? put(b, n, "--") : put(b, putn(b, n, w), "%");
    fig_text(FIG_T_TITLE_MEDIUM, b, n, 233, 246, FIG_ALIGN_CENTER, FIG_C_TERTIARY, 1);
    n = w < 0 ? 0 : now >= 0 && now >= C.end[1] ? put(b, 0, "Starts again now") : put_left(b, put(b, 0, "New in "), C.end[1] - now);
    fig_text(FIG_T_BODY_SMALL, b, n, 233, 284, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
    int old = now < 0 || C.at < 0 ? 0 : now - C.at;
    if (waiting) n = put(b, 0, "Updating");
    else if (nwhy) n = put(b, 0, "Couldn\u2019t update");
    else if (old < 2) n = put(b, 0, "Updated now");
    else n = put(b, put_left(b, 0, old), " ago");
    fig_text(FIG_T_BODY_SMALL, b, n, 233, waiting ? 330 : 318, FIG_ALIGN_CENTER, nwhy && !waiting ? FIG_C_ERROR : FIG_C_OUTLINE, 1);
}
