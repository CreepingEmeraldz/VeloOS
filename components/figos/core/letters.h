// Letters the watch has no font for (Chinese, Hindi, Thai, Hebrew, Urdu, a new emoji …): the phone draws them and sends their
// pictures (R1L, docs/r1-extensions.md), a unit at a time: one letter where each stands alone, else the whole word, whose letters
// change with their neighbours. Kept in PSRAM, the longest unused go first. Until one is here it takes the room it will about have.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LETTERS_EM 32                      // px: the size the phone draws them at
typedef struct {
    uint32_t key;                          // its bytes' FNV-1a
    uint32_t gen;                          // another one's in this place: another number
    uint8_t state;                         // 0 free, 1 wanted, 2 asked, 3 here, 4 there is none
    bool colour;                           // LETTERS_EM square, 15 colours and a hole (else coverage, 0…15)
    uint16_t w, h, adv;                    // px at LETTERS_EM
    int16_t ox, oy;                        // its first pixel from the pen, on the baseline
} letter_t;

/// Bumped when some came: what was laid out with fig__letters_missed() is laid out again.
extern uint32_t fig__letters_ver;
/// The unit that starts at s (its first codepoint is cp, and no font has it): its bytes. has: a font has that one (the unit ends there).
int fig__letters_unit(const char *s, const char *e, uint32_t cp, bool (*has)(void *ctx, uint32_t cp), void *ctx);
/// Its place, −2: not here (and not asked for), −1: it can't be had (no phone, or the phone has none either). want: ask for it if it isn't here.
int fig__letters_find(const char *s, int n, bool want);
const letter_t *fig__letter(int i);
/// How far the pen goes, in ems: what it is, or about.
float fig__letter_adv(int i, const char *s, int n);
/// w × h values of 0…15 (a colour one: numbers of pal's 16 colours, RGB565, 0 a hole). False: no memory, or damaged.
bool fig__letter_pixels(int i, uint8_t *out, uint16_t pal[16]);
void fig__letters_step(void);
void fig__letters_msg(const uint8_t *m, int n);     // after "R1L"
void fig__letters_drop(void);
