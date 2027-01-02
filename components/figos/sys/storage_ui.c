// Settings › System › Memory & storage: live heap, text cache, nav stack / WASM runtime state,
// storage breakdown (FSTORE.bin, read-only FREC.bin, protected system/OTA partitions), installed WASM slots,
// and per-app store usage. Every cleanup or delete action requires confirmation and excludes system namespaces.
// Static RAM rule: one file-scope pointer only (all state lives in PSRAM/heap allocated on enter).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_list.h"
#include "fig_os.h"
#include "fig_store_int.h"
#include "fig_wasm.h"
#include "figos.h"
#include "part.h"
#include "store.h"
#include "text.h"
#include "widgets.h"

#define MAXROWS 48

enum { K_BUTTON, K_SUB, K_NOTE };
enum { A_NONE, A_FLUSH_TEXT, A_UNLOAD_WASM, A_RECENTS, A_GC_STORE, A_CLEAN_LEGACY, A_WASM_UNINSTALL, A_CLEAR_APP };
extern const fig_screen_t FIG_SCREEN_RECENTS;

typedef struct {
    fig_list_t L;
    fig_button_t b[MAXROWS];
    int kind[MAXROWS], act[MAXROWS];
    char text[MAXROWS][64];
    char sub[MAXROWS][64];
    char id[MAXROWS][24];
    fig_wasm_info_t wasm[FIG_WASM_MAX];
    char pending_id[24];
    char pending_name[32];
    const fig_app_t *pending_app;
    board_nand_info_t nand;
    bool nand_ok;
    char clean_msg[64];
    int n;
} st_ui_t;

static st_ui_t *U;

__attribute__((weak)) bool board_mem_stats(board_mem_stats_t *out)
{
    if (!out) return false;
    size_t fr = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t lg = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    out->total_kb = 0;
    out->used_kb = 0;
    out->free_kb = (uint32_t)(fr / 1024);
    out->largest_kb = (uint32_t)(lg / 1024);
    return true;
}

// Exclude internal/system store namespaces and partition labels from any user delete action.
static bool safe_app_id(const char *id)
{
    if (!id || !id[0]) return false;
    if (!strncmp(id, "figos.", 6) || id[0] == '_') return false;
    if (!strcmp(id, "sysrec") || !strcmp(id, "storage")) return false;
    return true;
}

static void row_draw(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    st_ui_t *R = L->ctx;
    if (i == 0) { fig_list_header(f, a, "Memory & storage", w / 2, 32); return; }
    if (R->kind[i] == K_SUB) { fig_list_subheader(f, a, R->text[i], 28, 32); return; }
    if (R->kind[i] == K_NOTE) {
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->text[i], w - 48, 4, FIG_TEXT_CENTER),
                  f, 24, 10, fig_theme()->onSurfaceVariant, a);
        return;
    }
    fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
}

static int add_row(st_ui_t *R, int kind, const char *label, const char *sub, int icon, int act, const char *id)
{
    if (R->n >= MAXROWS) return -1;
    int i = R->n++;
    R->kind[i] = kind;
    R->act[i] = act;
    snprintf(R->text[i], sizeof R->text[i], "%s", label ? label : "");
    snprintf(R->sub[i], sizeof R->sub[i], "%s", sub ? sub : "");
    snprintf(R->id[i], sizeof R->id[i], "%s", id ? id : "");
    if (kind == K_BUTTON) {
        R->b[i] = (fig_button_t){
            .icon = icon,
            .label = R->text[i],
            .sub = R->sub[i][0] ? R->sub[i] : NULL,
            .trailing = FIG_TRAIL_NONE,
        };
    }
    return i;
}

static int16_t note_h(const char *text)
{
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_SMALL, text, 340 - 48, 4, FIG_TEXT_CENTER);
    int h = l ? (int)ceilf(l->box_h) + 20 : 88;
    return (int16_t)(h > 88 ? h : 88);
}

static void layout(st_ui_t *R)
{
    R->L.n = R->n;
    R->L.draw = row_draw;
    R->L.ctx = R;
    R->L.h[0] = FIG_LIST_HEADER_H;
    R->L.w[0] = FIG_LIST_HEADER_W;
    R->L.r0[0] = 0;
    for (int i = 1; i < R->n; i++) {
        R->L.w[i] = R->kind[i] == K_NOTE ? 340 : FIG_ROW_W;
        R->L.r0[i] = R->kind[i] == K_BUTTON ? FIG_RADIUS_L : 0;
        R->L.h[i] = R->kind[i] == K_SUB ? 80
                  : R->kind[i] == K_NOTE ? note_h(R->text[i])
                  : (int16_t)fig_button_height(&R->b[i], FIG_ROW_W);
    }
    fig_list_reset(&R->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static void rebuild(void)
{
    if (!U) return;
    U->n = 1;

    // ----- Memory & runtime -----
    add_row(U, K_SUB, "Memory", NULL, 0, A_NONE, NULL);
    board_mem_stats_t ms = { 0 };
    board_mem_stats(&ms);
    int wloaded = fig__wasm_loaded_count();
    char lbl[64], sub[64];
    if (ms.total_kb > 0) snprintf(lbl, sizeof lbl, "Heap: %lu / %lu KB free", (unsigned long)ms.free_kb, (unsigned long)ms.total_kb);
    else snprintf(lbl, sizeof lbl, "Heap: %lu KB free", (unsigned long)ms.free_kb);
    snprintf(sub, sizeof sub, "Used %lu KB \xC2\xB7 Stack %d \xC2\xB7 %d WASM",
             (unsigned long)ms.used_kb, fig_nav_depth(), wloaded);
    add_row(U, K_BUTTON, lbl, sub, FIG_ICON_INFO, A_NONE, NULL);

    text_stats_t ts = { 0 };
    text_stats(&ts);
    uint32_t ly_kb = (uint32_t)(ts.layer_bytes / 1024);
    uint32_t gl_kb = (uint32_t)(ts.glyph_arena_used / 1024);
    uint32_t tb_kb = (uint32_t)(TEXT_LAYER_BUDGET / 1024);
    snprintf(sub, sizeof sub, "%lu of %lu KB \xC2\xB7 %lu KB letters", (unsigned long)ly_kb, (unsigned long)tb_kb, (unsigned long)gl_kb);
    add_row(U, K_BUTTON, "Text cache", sub, FIG_ICON_REFRESH, A_FLUSH_TEXT, NULL);

    if (wloaded > 0) {
        snprintf(sub, sizeof sub, "%d loaded \xC2\xB7 Tap to unload", wloaded);
        add_row(U, K_BUTTON, "WASM runtimes", sub, FIG_ICON_CLOSE, A_UNLOAD_WASM, NULL);
    } else {
        add_row(U, K_BUTTON, "WASM runtimes", "None loaded", FIG_ICON_CLOSE, A_NONE, NULL);
    }
    add_row(U, K_BUTTON, "Recent apps", "Switch apps & free RAM", FIG_ICON_APPS, A_RECENTS, NULL);

    // ----- Storage partitions -----
    add_row(U, K_SUB, "Storage", NULL, 0, A_NONE, NULL);
    struct fstore *st = fig__store();
    if (st) {
        int used_sec = 0, free_sec = 0, keys = 0;
        fstore_stats(st, &used_sec, &free_sec, &keys, NULL, NULL);
        uint32_t room_kb = fstore_room(st) / 1024;
        snprintf(sub, sizeof sub, "%lu KB free \xC2\xB7 %d/%d sec \xC2\xB7 %d keys",
                 (unsigned long)room_kb, used_sec, used_sec + free_sec, keys);
        add_row(U, K_BUTTON, "App store (FSTORE)", sub, FIG_ICON_REFRESH, A_GC_STORE, NULL);
    } else {
        add_row(U, K_BUTTON, "App store (FSTORE)", "Unavailable", FIG_ICON_INFO, A_NONE, NULL);
    }

    static int16_t sysrec = -1;                     // KB, asked once: it opens the file, and its size never changes
    if (sysrec < 0) {
        part_t p;
        sysrec = (int16_t)(part_open("sysrec", &p) && p.size > 0 ? p.size / 1024 : 0);
    }
    if (sysrec > 0) snprintf(sub, sizeof sub, "%d KB \xC2\xB7 Read-only", sysrec);
    else snprintf(sub, sizeof sub, "Read-only");
    add_row(U, K_BUTTON, "Recovery (FREC)", sub, FIG_ICON_LOCK, A_NONE, NULL);
    add_row(U, K_BUTTON, "System & OTA", "Protected (S.pkg, S.dat, NOR)", FIG_ICON_LOCK, A_NONE, NULL);

    U->nand_ok = board_nand_scan(&U->nand);
    if (U->nand_ok) {
        if (U->nand.total_kb > 0) {
            snprintf(sub, sizeof sub, "%lu / %lu KB free", (unsigned long)U->nand.free_kb, (unsigned long)U->nand.total_kb);
            add_row(U, K_BUTTON, "NAND storage", sub, FIG_ICON_INFO, A_NONE, NULL);
        }
        if (U->nand.legacy_count > 0) {
            snprintf(sub, sizeof sub, "%lu files \xC2\xB7 %lu KB reclaimable",
                     (unsigned long)U->nand.legacy_count, (unsigned long)U->nand.legacy_kb);
            add_row(U, K_BUTTON, "Clean legacy files", sub, FIG_ICON_CLOSE, A_CLEAN_LEGACY, NULL);
        } else {
            add_row(U, K_BUTTON, "Clean legacy files", "No legacy files found", FIG_ICON_CHECK, A_NONE, NULL);
        }
    }

    // ----- Installed WASM app slots -----
    int wn = fig__wasm_list(U->wasm, FIG_WASM_MAX);
    snprintf(lbl, sizeof lbl, "WASM apps (%d / %d)", wn, FIG_WASM_MAX);
    add_row(U, K_SUB, lbl, NULL, 0, A_NONE, NULL);
    snprintf(sub, sizeof sub, "%d of %d places used", fig__wasm_faces(), FIG_FACES_MAX);
    add_row(U, K_BUTTON, "Watch faces", sub, FIG_ICON_WATCH, A_NONE, NULL);
    if (wn == 0) {
        add_row(U, K_NOTE, "No WASM apps installed", NULL, 0, A_NONE, NULL);
    } else {
        int show = wn < FIG_WASM_MAX ? wn : FIG_WASM_MAX;
        for (int i = 0; i < show; i++) {
            const fig_wasm_info_t *w = &U->wasm[i];
            const char *state = w->damaged ? "Damaged" : w->loaded ? "Loaded" : "Idle";
            uint32_t kb = (w->size + 1023) / 1024;
            if (w->version > 0) snprintf(sub, sizeof sub, "%lu KB \xC2\xB7 %s \xC2\xB7 v%lu", (unsigned long)kb, state, (unsigned long)w->version);
            else snprintf(sub, sizeof sub, "%lu KB \xC2\xB7 %s", (unsigned long)kb, state);
            add_row(U, K_BUTTON, w->name[0] ? w->name : w->id, sub, FIG_ICON_APPS, A_WASM_UNINSTALL, w->id);
        }
    }

    // ----- Per-app store data (safe cleanup only; internal namespaces excluded) -----
    add_row(U, K_SUB, "App data", NULL, 0, A_NONE, NULL);
    int app_rows = 0;
    for (int i = 0; i < fig_app_count(); i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a || !safe_app_id(a->id)) continue;
        int bytes = fig_store_used(a);
        if (bytes <= 0) continue;
        uint32_t kb = (uint32_t)((bytes + 1023) / 1024);
        snprintf(sub, sizeof sub, "%lu KB \xC2\xB7 Tap to clear", (unsigned long)kb);
        add_row(U, K_BUTTON, a->name ? a->name : a->id, sub, FIG_ICON_APPS, A_CLEAR_APP, a->id);
        app_rows++;
    }
    if (app_rows == 0) add_row(U, K_NOTE, "No app data stored", NULL, 0, A_NONE, NULL);
    add_row(U, K_NOTE, "CMF Watch Pro 2 \xC2\xB7 Ported by IDK", NULL, 0, A_NONE, NULL);
}

static void refresh_list(void)
{
    if (!U) return;
    rebuild();
    layout(U);
}

// ----- what another firmware left behind: cleared by itself, once a start -----

__attribute__((weak)) bool board_nand_tidies(void) { return false; }
void fig__storage_tidy(double now)               // every pass of the frame loop: nothing but a comparison until its time
{
    static bool done;
    if (done || now < 40 || fig_nav_moving()) return;
    done = true;
    if (!board_nand_tidies()) return;
    board_nand_info_t n;
    uint32_t kb = 0, all = 0;
    int files = 0;
    if (!board_nand_scan(&n) || !n.legacy_count) return;
    for (int i = 0, k; i < 4 && (k = board_nand_clean_legacy(&kb)) > 0; i++) { files += k; all += kb; }    // (32 files a time)
    if (!files) return;
    char t[72];
    if (all >= 1024) snprintf(t, sizeof t, "%lu.%lu MB of another firmware's files are gone", (unsigned long)(all / 1024), (unsigned long)(all % 1024 * 10 / 1024));
    else snprintf(t, sizeof t, "%lu KB of another firmware's files are gone", (unsigned long)all);
    fig_notify(NULL, "More space", t, NULL, NULL);
}

// ----- Confirmed cleanup actions -----

static void do_flush_text(void *ctx)
{
    (void)ctx;
    text_flush();
    refresh_list();
}

static void do_unload_wasm(void *ctx)
{
    (void)ctx;
    fig__wasm_unload_all_idle();
    refresh_list();
}

static void do_gc_store(void *ctx)
{
    (void)ctx;
    struct fstore *st = fig__store();
    if (st) fstore_gc_idle(st, 64);
    refresh_list();
}

static void do_clean_legacy(void *ctx)
{
    (void)ctx;
    if (!U) return;
    uint32_t freed = 0;
    int del = board_nand_clean_legacy(&freed);
    refresh_list();
    if (del > 0) {
        snprintf(U->clean_msg, sizeof U->clean_msg, "Freed %lu KB (%d files)", (unsigned long)freed, del);
        fig_confirm_show(true, U->clean_msg, NULL);
    } else if (del == 0) {
        fig_confirm_show(true, "No legacy files found", NULL);
    } else {
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Cleanup unavailable",
            .text = "Could not scan /NAND:/wp2apps/.", .dismiss_only = true });
    }
}

static void do_wasm_uninstall(void *ctx)
{
    (void)ctx;
    if (!U || !safe_app_id(U->pending_id)) return;
    const char *err = fig__wasm_uninstall(U->pending_id);
    if (err) {
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Uninstall failed",
            .text = err, .dismiss_only = true });
        return;
    }
    refresh_list();
}

static void do_clear_app(void *ctx)
{
    (void)ctx;
    if (!U || !U->pending_app || !safe_app_id(U->pending_app->id)) return;
    fig_store_clear(U->pending_app);
    refresh_list();
}

extern const fig_screen_t FIG_SCREEN_STORAGE;
static void storage_enter(void)
{
    if (!fig__screen_mem(&U, sizeof *U, &FIG_SCREEN_STORAGE)) return;
    refresh_list();
}

static void storage_step(float dt) { if (U) fig_list_step(&U->L, dt); }
static void storage_draw(const fig_xf_t *f, float a) { if (U) fig_list_draw(&U->L, f, a); }
static void storage_press(float x, float y, bool d) { if (U) fig_list_press(&U->L, x, y, d); }

static void storage_tap(float x, float y)
{
    if (!U) return;
    int i = fig_list_hit(&U->L, x, y);
    if (i < 1 || i >= U->n) return;
    int act = U->act[i];
    if (act == A_NONE) return;
    fig_sfx(FIG_SFX_CLICK);
    switch (act) {
    case A_FLUSH_TEXT:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_REFRESH, .title = "Flush text cache?",
            .text = "Cached glyph and text layers are cleared and rebuilt on demand.",
            .on_confirm = do_flush_text });
        break;
    case A_UNLOAD_WASM:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Unload idle WASM?",
            .text = "Closes loaded WASM runtimes that are not on screen to free RAM.",
            .on_confirm = do_unload_wasm });
        break;
    case A_RECENTS:
        fig_nav_push(&FIG_SCREEN_RECENTS, FIG_ENTER_PUSH);
        break;
    case A_GC_STORE:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_REFRESH, .title = "Compact app store?",
            .text = "Reclaims deleted space in FSTORE.bin. App data and settings stay safe.",
            .on_confirm = do_gc_store });
        break;
    case A_CLEAN_LEGACY:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Clean legacy files?",
            .text = "Removes unknown old files in /wp2apps/. S.pkg, S.dat, FSTORE, FREC and W.pkg stay protected.",
            .on_confirm = do_clean_legacy });
        break;
    case A_WASM_UNINSTALL:
        snprintf(U->pending_id, sizeof U->pending_id, "%s", U->id[i]);
        snprintf(U->pending_name, sizeof U->pending_name, "Remove %s?", U->text[i]);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = U->pending_name,
            .text = "Uninstalls this WASM app and removes its saved data.",
            .on_confirm = do_wasm_uninstall });
        break;
    case A_CLEAR_APP: {
        const fig_app_t *a = fig__app_any(U->id[i]);
        if (!a || !safe_app_id(a->id)) break;
        U->pending_app = a;
        snprintf(U->pending_name, sizeof U->pending_name, "Clear %s data?", a->name ? a->name : a->id);
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = U->pending_name,
            .text = "Erases stored data for this app only. System and OTA stay protected.",
            .on_confirm = do_clear_app });
        break;
    }
    default: break;
    }
}

static bool storage_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return U && fig_list_drag(&U->L, p, axis, dy);
}

const fig_screen_t FIG_SCREEN_STORAGE = {
    .name = "storage",
    .time = true,
    .enter = storage_enter,
    .step = storage_step,
    .draw = storage_draw,
    .press = storage_press,
    .tap = storage_tap,
    .drag = storage_drag,
};
