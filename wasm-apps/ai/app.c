// Lightweight AI Assistant (Gemini / Claude / OpenAI via IDK Companion) — WebAssembly ABI 1 app.
// Protocol: docs/r1-extensions.md (R1Q prompt -> chunked R1A UTF-8 response).
// Zero OS static RAM; ~85 KB runtime loads from the 3.5 MB heap only while open.
#include "figos_app.h"

#define MAX_PROMPTS 6
#define RESP_CAP 1024
#define TIMEOUT_S 15.0f

static const char *const LABELS[MAX_PROMPTS] = {
    "Daily brief",
    "Explain simply",
    "Quick math",
    "Draft reply",
    "Focus tip",
    "Fun fact",
};
static const char *const PROMPTS[MAX_PROMPTS] = {
    "Give me a 2-sentence morning brief and top tip.",
    "Explain quantum computing in 2 simple sentences.",
    "What is 15% tip on $84? Reply briefly.",
    "Draft a polite 1-sentence busy reply.",
    "Give one 2-sentence focus tip for work.",
    "Tell me one surprising science fact briefly.",
};

static const int LIST_ROWS[1 + MAX_PROMPTS] = { -72, 92, 92, 92, 92, 92, 92 };

enum { M_LIST, M_WAIT, M_DONE, M_ERR };

static int mode;
static int active_idx;
static int req_id;
static float wait_s;
static float scroll_y, resp_h;   // resp_h: how tall the answer is, as last drawn
static char resp[RESP_CAP];
static int resp_len;
static char err_msg[64];

static void set_str(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void scroll_to_text(void)   // the answer's end stops above the button
{
    float least = 330 - 114 - resp_h;
    if (scroll_y < least) scroll_y = least;
    if (scroll_y > 0) scroll_y = 0;
}

static void show_list(void)
{
    mode = M_LIST;
    scroll_y = 0;
    fig_edge_button(FIG_S(""), FIG_I_NONE);
    fig_list(LIST_ROWS, sizeof LIST_ROWS, 0);
}

static void send_prompt(int idx)
{
    active_idx = idx;
    resp[0] = 0;
    resp_len = 0;
    err_msg[0] = 0;
    scroll_y = 0;
    wait_s = 0;
    req_id = (req_id + 1) & 0xFF;

    fig_list(0, 0, 0);
    if (!fig_phone_linked()) {
        mode = M_ERR;
        set_str(err_msg, sizeof err_msg, "Phone offline. Connect IDK Companion.");
        fig_edge_button(FIG_S("Retry"), FIG_I_REFRESH);
        return;
    }

    uint8_t pkt[FIG_PHONE_MSG];
    pkt[0] = 'R';
    pkt[1] = '1';
    pkt[2] = 'Q';
    pkt[3] = (uint8_t)req_id;
    pkt[4] = 0x01;   // cmd: ask text
    const char *p = PROMPTS[idx];
    int n = 5;
    while (*p && n < FIG_PHONE_MSG) pkt[n++] = (uint8_t)*p++;

    int rc = fig_phone_send(pkt, n);
    if (rc != 0) {
        mode = M_ERR;
        set_str(err_msg, sizeof err_msg, "BLE busy. Tap Retry.");
        fig_edge_button(FIG_S("Retry"), FIG_I_REFRESH);
        return;
    }
    mode = M_WAIT;
    fig_edge_button(FIG_S("Back"), FIG_I_CLOSE);
}

FIG_APP("ai", "AI", "8858F8", "bolt");

FIG_EXPORT(enter) void enter(void)
{
    show_list();
}

FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed)
{
    if (i == 0) {
        int linked = fig_phone_linked();
        const char *hdr = linked ? "AI \xC2\xB7 Online" : "AI \xC2\xB7 Offline";
        fig_text(FIG_T_TITLE_MEDIUM, hdr, fig_strlen(hdr), w * 0.5f, 36, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
        return;
    }
    int idx = i - 1;
    if (idx < 0 || idx >= MAX_PROMPTS) return;
    fig_fill_rrect(0, 0, w, h, r,
                   pressed ? FIG_C_SURFACE_CONTAINER_HIGH : FIG_C_SURFACE_CONTAINER, 1);
    fig_icon(FIG_I_BOLT, 44, h * 0.5f, 28, FIG_C_PRIMARY, 1);
    const char *lbl = LABELS[idx];
    fig_text(FIG_T_TITLE_SMALL, lbl, fig_strlen(lbl), 78 + 0.5f * fig_text_width(FIG_T_TITLE_SMALL, lbl, fig_strlen(lbl)), h * 0.5f, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
}

FIG_EXPORT(list_tap) void list_tap(int i)
{
    int idx = i - 1;
    if (idx >= 0 && idx < MAX_PROMPTS) {
        fig_sfx(FIG_SFX_CLICK);
        send_prompt(idx);
    }
}

FIG_EXPORT(edge_tap) void edge_tap(void)
{
    fig_sfx(FIG_SFX_CLICK);
    if (mode == M_ERR) send_prompt(active_idx);
    else show_list();
}

FIG_EXPORT(rotary) int rotary(int detents)
{
    if (mode != M_DONE) return 0;
    scroll_y -= detents * 36.0f;
    scroll_to_text();
    return 1;
}

FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    (void)phase; (void)dx; (void)v;
    if (mode != M_DONE || axis != 1) return 0;
    scroll_y += dy * 0.15f;
    scroll_to_text();
    return 1;
}

FIG_EXPORT(step) void step(float dt)
{
    if (mode != M_WAIT) return;
    wait_s += dt;
    uint8_t msg[FIG_PHONE_MSG];
    for (int k = 0; k < 8; k++) {
        int n = fig_phone_recv(msg, sizeof msg);
        if (n <= 0) break;
        if (n < 6 || msg[0] != 'R' || msg[1] != '1' || msg[2] != 'A') continue;
        if (msg[3] != (uint8_t)req_id) continue;
        uint8_t flags = msg[5];
        if (flags & 2) {
            mode = M_ERR;
            int m = n - 6;
            if (m > (int)sizeof(err_msg) - 1) m = (int)sizeof(err_msg) - 1;
            for (int j = 0; j < m; j++) err_msg[j] = (char)msg[6 + j];
            err_msg[m] = 0;
            fig_edge_button(FIG_S("Retry"), FIG_I_REFRESH);
            return;
        }
        int take = n - 6;
        if (resp_len + take >= RESP_CAP) take = RESP_CAP - 1 - resp_len;
        for (int j = 0; j < take; j++) resp[resp_len++] = (char)msg[6 + j];
        resp[resp_len] = 0;
        if (flags & 1) {
            mode = M_DONE;
            fig_sfx(FIG_SFX_SUCCESS);
            fig_edge_button(FIG_S("Back"), FIG_I_CLOSE);
            return;
        }
    }
    if (wait_s >= TIMEOUT_S) {
        mode = M_ERR;
        set_str(err_msg, sizeof err_msg, "Timed out waiting for Companion.");
        fig_sfx(FIG_SFX_FAILURE);
        fig_edge_button(FIG_S("Retry"), FIG_I_REFRESH);
    }
}

FIG_EXPORT(draw) void draw(void)
{
    if (mode == M_LIST) return;   // OS renders fig_list
    const char *title = LABELS[active_idx];
    float gone = -scroll_y / 24;   // the title leaves as the answer comes up under it
    if (gone < 1) fig_text(FIG_T_TITLE_SMALL, title, fig_strlen(title), 233, 66 + scroll_y, FIG_ALIGN_CENTER, FIG_C_PRIMARY, 1 - gone);
    if (mode == M_WAIT) {
        fig_text(FIG_T_BODY_LARGE, FIG_S("Thinking\xE2\x80\xA6"), 233, 210, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
        return;
    }
    if (mode == M_ERR) {
        fig_text_box(FIG_T_BODY_MEDIUM, err_msg, fig_strlen(err_msg),
                     58, 160, 350, 5, FIG_ALIGN_CENTER, FIG_C_ERROR, 1);
        return;
    }
    resp_h = fig_text_box(FIG_T_BODY_MEDIUM, resp, resp_len,
                 52, 114 + scroll_y, 362, 16, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
}
