// Talking to the phone (voice_ui.c): the OS's own screens for it.
#pragma once
#include <stdint.h>

/// A question for Gemini, asked and answered on the watch.
void fig__assistant_open(void);
/// A voice reply, or a written one, to the notification key: its screen shows until the phone has sent it; then back()
/// returns to where it began.
void fig__reply_voice(uint32_t key, void (*back)(void));
void fig__reply_text(uint32_t key, const char *text, void (*back)(void));
/// Every frame.
void fig__voice_frame(void);
