// Lightweight contextual Arabic shaping + RTL visual line reordering (100% const .rodata, 0 B RAM).
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// Fast byte scan: true if [s, end) contains Arabic codepoints (U+0600..06FF or U+FE70..FEFF).
bool fig_arabic_has(const char *s, const char *end);

/// True if codepoint belongs to Arabic or Arabic Presentation Forms-B.
static inline bool fig_arabic_cp(uint32_t cp)
{
    return (cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0xFE70u && cp <= 0xFEFFu);
}

/// True if [s, end) (or up to its NUL) is written from the right: most of its letters are Arabic.
bool fig_arabic_rtl(const char *s, const char *end);

/// Decodes UTF-8 [s, end), applies contextual Arabic joining + Lam-Alef ligatures,
/// strips transparent harakat, and reorders for RTL display while keeping LTR runs
/// (Latin words, ASCII digits, times) left-to-right. Returns count written to out.
int fig_arabic_visual_line(const char *s, const char *end, uint32_t *out, int cap);
