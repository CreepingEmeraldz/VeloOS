// (the OS's own side of fig_curved_text.h)
#pragma once
#include "fig_curved_text.h"

/// fig_curved_draw while the text moves with its screen, st being its style scaled k already: each character is its upright
/// picture turned and scaled (as fig_text_arc's numerals), so a frame of a transition rasterises nothing. k 1: fig_curved_draw.
void fig__curved_draw_scaled(const fig_curved_style_t *st, float k, const char *s, fig_color_t c, float a);
