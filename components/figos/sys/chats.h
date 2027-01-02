// (the OS's) The phone's chats for an installed app (sys/chats.c; its API is fig_chats_* in tools/wasm/figos_app.h)
#pragma once
#include <stdbool.h>
#include <stdint.h>
struct fig_app;
struct fig_screen;
#define FIG__CHAT_FACE 100               // a chat's face and a message's picture as numbers of fig_image
#define FIG__CHAT_PIC 200
int fig__chats_open(const struct fig_app *a, int app);
int fig__chat_open(const struct fig_app *a, uint32_t id);
int fig__chats_state(const struct fig_app *a, bool lines, int32_t o[5]);
int fig__chat_at(const struct fig_app *a, bool lines, int i, void *out, int cap);
const uint16_t *fig__chat_pic(const struct fig_app *a, int i, int *w, int *h, uint32_t *v);
int fig__chat_reply(const struct fig_app *a, uint32_t id, int how, const char *text);
void fig__chats_end(const struct fig_app *a);
void fig__chats_frame(const struct fig_app *a, const struct fig_screen *base);
