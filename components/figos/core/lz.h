// A small LZ for pictures kept on flash: a byte of counts (4 bits of bytes as they are, 4 of a match's length less 4, 15: more follow), the
// bytes, how far back the match lies (2 bytes). fig__lz: how long it came out, 0 when it doesn't fit cap; work: FIG_LZ_WORK bytes.
// fig__unlz: how many bytes came out, −1: damaged (nothing is read or written past the ends).
#pragma once
#include <stdint.h>

#define FIG_LZ_WORK (4096 * sizeof(uint32_t))
int fig__lz(const uint8_t *in, int n, uint8_t *out, int cap, void *work);
int fig__unlz(const uint8_t *in, int n, uint8_t *out, int cap);
