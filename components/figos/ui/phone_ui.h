// What the screens that use the phone share (the Media and Phone apps, Gemini, replies): a page that says why there is
// nothing to show and what to do about it, and a list row whose words run the way their own script does.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "fig_nav.h"
#include "fig_text.h"

/// A whole page: the icon in its disc, a title, a line or three under it. An action is the screen's EdgeButton.
void fig__phone_page(const fig_xf_t *f, float a, int icon, const char *title, const char *text);
/// A row (fig_list's callback hands w, h, r, pressed): icon, title, sub. Arabic words stand at the right.
void fig__phone_row(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, int icon, const char *title, const char *sub);
/// The same with a picture in place of the icon (a cover, an app's icon); px NULL: the icon until it comes.
void fig__phone_row_pic(const fig_xf_t *f, float a, float w, float h, float r, bool pressed, int icon, const uint16_t *px, int pw, int ph, uint32_t version,
                        const char *title, const char *sub);
#define FIG_PHONE_ROW_H 104
/// A second action above the EdgeButton: a tonal button in the middle of the glass, and whether a point is on it.
void fig__phone_action(const fig_xf_t *f, float a, const char *label, bool pressed);
bool fig__phone_action_hit(float x, float y);
/// One centred line, cut with … at max_w; y is its middle.
void fig__phone_line(const fig_text_style_t *st, const char *s, const fig_xf_t *f, float cx, float y, float max_w, fig_color_t c, float a);
/// An RGB565 picture over the whole glass (its middle, cut to the circle), smoothed. version: changes with its pixels.
void fig__phone_picture(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version);
/// The same as what stands behind words: dim (0…1) of it over black, whole, in half the lines each way (under words and at
/// that darkness nobody sees it), so it costs about a sixth. For a screen's first drawing: it covers what is under it.
void fig__phone_backdrop(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version, float dim);
/// The same in a box of its own, its corners round (r half the side: a disc), its edge smooth.
void fig__phone_image(const fig_xf_t *f, float a, const uint16_t *px, int w, int h, uint32_t version, float x, float y, float bw, float bh, float r);
