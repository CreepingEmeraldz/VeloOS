// A small baseline JPEG reader: what the phone sends as pictures (the camera, album art, icons, a wallpaper) is a JPEG
// Android made, five to ten times smaller than pixels over a slow link. 8-bit, grey or YCbCr, any sampling up to 2 × 2,
// restart markers; no progressive, no arithmetic coding (Android's encoder makes neither). A damaged file gives false or
// a damaged picture, never a write outside px.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/// The picture's size; false: not a JPEG this reads.
bool fig__jpeg_size(const uint8_t *b, size_t n, int *w, int *h);
/// Into px (w × h RGB565, as fig__jpeg_size gave them). Works in about 10 KB of PSRAM, given back.
bool fig__jpeg(const uint8_t *b, size_t n, uint16_t *px, int w, int h);
