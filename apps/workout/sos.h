// Falls and the emergency call (sos.c).
#pragma once
#include <stdbool.h>

void sos_start(void);                    // at boot: the setting, and the watch for a fall when it is on
void sos_frame(void);                    // every frame, the screen off too
bool sos_watching(void);
void sos_watch(bool on);                 // the user's switch
void sos_call(void);                     // the user asks for help: a short countdown, then the phone calls
