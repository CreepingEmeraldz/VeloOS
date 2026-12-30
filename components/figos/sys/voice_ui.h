// Talking to the phone (voice_ui.c): the OS's own screens for it.
#pragma once
#include <stdint.h>

/// A question for Gemini, asked and answered on the watch.
void fig__assistant_open(void);
/// The same with the question in words, and an earlier answer read again.
void fig__assistant_ask(const char *text);
void fig__assistant_show(const char *heard, const char *words);
/// Words said to the watch, written down by the phone (a search): got has them, back on the screen that asked.
void fig__say_words(const char *title, void (*got)(const char *words));
/// The same typed on the watch's own keyboard (type_ui.c). done: its EdgeButton's label ("Search", "Ask").
void fig__type_words(const char *title, const char *done, void (*got)(const char *words));
/// got(words) once the screen going back has gone (nothing can be pushed before).
void fig__words_later(const char *words, void (*got)(const char *words));
/// A voice reply, or a written one, to the notification key: its screen shows until the phone has sent it; then back()
/// returns to where it began.
void fig__reply_voice(uint32_t key, void (*back)(void));
void fig__reply_text(uint32_t key, const char *text, void (*back)(void));
/// Every frame.
void fig__voice_frame(void);
