// Lightweight contextual Arabic shaping + RTL visual line reordering (100% const .rodata, 0 B RAM).
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// Fast byte scan: true if [s, end) has letters of a script written from the right.
bool fig_arabic_has(const char *s, const char *end);

/// True if codepoint belongs to Arabic or Arabic Presentation Forms-B.
static inline bool fig_arabic_cp(uint32_t cp)
{
    return (cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0xFE70u && cp <= 0xFEFFu);
}

/// True if it is of a script written from the right (Hebrew, Arabic and its relatives, Syriac, Thaana, N'Ko), or stands for a
/// whole word of one (FIG_WORD_RIGHT + n: text.c's).
#define FIG_WORD_RIGHT 0xF0000u
#define FIG_WORD_LEFT 0xF0100u
#define FIG_WORD_SIGN 0xF0200u
static inline bool fig_rtl_cp(uint32_t cp)
{
    return (cp >= 0x0590u && cp <= 0x08FFu) || (cp >= 0xFB1Du && cp <= 0xFDFFu) || (cp >= 0xFE70u && cp <= 0xFEFCu) || (cp >= FIG_WORD_RIGHT && cp < FIG_WORD_LEFT);
}
/// A letter (or a mark) of one that the watch's own font shapes: of Arabic and Persian. The rest of them: a word at a time, from the phone.
static inline bool fig_arabic_own(uint32_t cp)
{
    return (cp >= 0x0621u && cp <= 0x065Fu) || cp == 0x0670u || cp == 0x06A9u || cp == 0x06CCu || cp == 0x06C1u || (cp >= 0xFE70u && cp <= 0xFEFFu);
}
/// … its digits, commas and question mark: no letters.
static inline bool fig_rtl_sign(uint32_t cp)
{
    return (cp >= 0x0600u && cp <= 0x0620u) || (cp >= 0x0660u && cp <= 0x066Du) || cp == 0x06D4u || (cp >= 0x06F0u && cp <= 0x06F9u) || cp == 0x05BEu || cp == 0x0700u;
}

/// True if [s, end) (or up to its NUL) is written from the right: most of its letters are Arabic.
bool fig_arabic_rtl(const char *s, const char *end);

/// Decodes UTF-8 [s, end), applies contextual Arabic joining + Lam-Alef ligatures,
/// strips transparent harakat, and reorders for RTL display while keeping LTR runs
/// (Latin words, ASCII digits, times) left-to-right. Returns count written to out.
int fig_arabic_visual_line(const char *s, const char *end, uint32_t *out, int cap);
/// The same of n codepoints (at most 256; raw is changed).
int fig_arabic_visual_cps(uint32_t *raw, int n, uint32_t *out, int cap);
