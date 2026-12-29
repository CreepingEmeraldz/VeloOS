#include "phone_ui.h"

#include <string.h>

#include "arabic.h"
#include "figos.h"

void fig__phone_page(const fig_xf_t *f, float a, int icon, const char *title, const char *text)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, FIG_REF_C, 122, 36, th->surfaceContainerHigh, a);
    fig_icon(f, icon, FIG_REF_C, 122, FIG_ICON_SIZE_M, th->primary, a);
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, title, 390, 2, FIG_TEXT_CENTER);
    float h = l ? l->box_h : 0;
    if (l) fig_layer(l, f, FIG_REF_C - l->box_w / 2, 176, th->onSurface, a);
    l = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, text, 390, 3, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, FIG_REF_C - l->box_w / 2, 176 + h + FIG_SPACE_S, th->onSurfaceVariant, a);
}

void fig__phone_line(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float y, float max_w, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, max_w, 1, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, cx - l->box_w / 2, y - l->box_h / 2, c, a);
}

static void words(const fig_text_style_t *st, const char *s, bool ar, const fig_xf_t *f, float x, float w, float y, fig_color_t c, float a)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, w, 1, ar ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    if (l) fig_layer(l, f, ar ? x + w - l->box_w : x, y - l->box_h / 2, c, a);
}

void fig__phone_row(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, int icon, const char *title, const char *sub)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    fig_icon(f, icon, 28 + FIG_ICON_SIZE_M / 2, h / 2, FIG_ICON_SIZE_M, th->primary, a);
    float x = 28 + FIG_ICON_SIZE_M + FIG_SPACE_M, tw = w - x - 28;
    bool two = sub && sub[0], ar = fig_arabic_has(title, title + strlen(title));      // (the line under it stands with it)
    words(&FIG_TYPE_LABEL_MEDIUM, title, ar, f, x, tw, two ? h / 2 - 18 : h / 2, th->onSurface, a);
    if (two) words(&FIG_TYPE_LABEL_SMALL, sub, ar, f, x, tw, h / 2 + 20, th->onSurfaceVariant, a);
}

#define ACT_W 260.0f
#define ACT_H 96.0f
#define ACT_Y 242.0f
void fig__phone_action(const fig_xf_t *f, float a, const char *label, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    const float x = FIG_REF_C - ACT_W / 2;
    fig_rrect(f, x, ACT_Y, ACT_W, ACT_H, FIG_RADIUS_FULL(ACT_H), th->surfaceContainerHigh, a);
    if (pressed) fig_rrect(f, x, ACT_Y, ACT_W, ACT_H, FIG_RADIUS_FULL(ACT_H), th->onSurface, a * FIG_STATE_PRESSED);
    fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, label, f, FIG_REF_C, ACT_Y + ACT_H / 2, th->onSurface, a);
}
bool fig__phone_action_hit(float x, float y) { return x > FIG_REF_C - ACT_W / 2 && x < FIG_REF_C + ACT_W / 2 && y > ACT_Y && y < ACT_Y + ACT_H; }
