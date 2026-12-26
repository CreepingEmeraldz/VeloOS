// figOS WebAssembly App Template (ABI 1) — compatible with CMF Watch Pro 2 (WAMR 2.4.5, 256 KB max linear memory).
// Build:   ./build.sh
// Deploy:  See README.md for wasm.py (BLE) and wp2apps pack (WP2A store package).
#include "figos_app.h"

FIG_APP("my_app", "My App", "9BC2E5", "bolt");

static int count;
static int btn_pressed;

static void save_state(void)
{
    fig_store_put(FIG_S("count"), &count, sizeof count);
}

FIG_EXPORT(start) void start(void)
{
    if (fig_store_get(FIG_S("count"), &count, sizeof count) != (int)sizeof count) {
        count = 0;
    }
}

FIG_EXPORT(enter) void enter(void)
{
    fig_edge_button(FIG_S("Action"), FIG_I_ADD);
}

static int hit_reset(float x, float y)
{
    float dx = x - 233.0f, dy = y - 300.0f;
    return dx * dx + dy * dy <= 48.0f * 48.0f;
}

FIG_EXPORT(press) void press(float x, float y, int down)
{
    btn_pressed = down && hit_reset(x, y);
}

FIG_EXPORT(tap) void tap(float x, float y)
{
    if (hit_reset(x, y) && count != 0) {
        count = 0;
        save_state();
    }
}

FIG_EXPORT(edge_tap) void edge_tap(void)
{
    count++;
    save_state();

    // Optional FMC Companion RPC hook (R1Q -> R1A, see docs/r1-extensions.md):
    // if (fig_phone_linked()) {
    //     static const char req[] = "R1Q{\"t\":\"ping\"}";
    //     fig_phone_send(req, sizeof(req) - 1);
    // }
}

FIG_EXPORT(step) void step(float dt)
{
    (void)dt;
    // Optional: poll companion replies when waiting for R1A chunks:
    // uint8_t buf[128];
    // int n = fig_phone_recv(buf, sizeof buf);
    // if (n > 0) { ... }
}

FIG_EXPORT(draw) void draw(void)
{
    fig_text(FIG_T_TITLE_MEDIUM, FIG_S("My App"), 233, 86, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);

    char num[16];
    int len = fig_itoa(count, num);
    fig_text(FIG_T_NUMERAL_EXTRA_LARGE, num, len, 233, 190, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);

    fig_fill_circle(233, 300, 40,
                    btn_pressed ? FIG_C_SURFACE_CONTAINER_HIGH : FIG_C_SURFACE_CONTAINER, 1);
    fig_icon(FIG_I_REFRESH, 233, 300, 34, count ? FIG_C_ON_SURFACE : FIG_C_OUTLINE, 1);
}
