// (the OS's own) drawing by the board's GPU: an option, and what happens when it fails (sys/gpu_draw.c)
#pragma once
#include <stdbool.h>

void fig__gpu_start(void);               // once, at start: the console's `gpu`
void fig__gpu_step(double now);          // each frame
bool fig__gpu_there(void);               // the board has one
bool fig__gpu_on(void);                  // what the user chose
void fig__gpu_want(bool on);             // (any task: done on the frame loop)
const char *fig__gpu_state(void);        // in a few words, for its row in Settings
/// A line in its log, and with say a notification (a fall back to slower drawing the board decided by itself).
void fig__gpu_note(const char *line, bool say);
