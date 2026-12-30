// (the OS's) The charging motion (sys/charge.c): a layer over everything, from the moment the device meets its charger.
#pragma once
#include <stdbool.h>
/// Every pass of the frame loop. 1: it was just put on the charger (the caller turns the screen on, then _start); −1: it is
/// over and the screen was off before it (lock it again); 0: nothing.
int fig__charge_step(double now, bool dark);
void fig__charge_start(double now, bool dark);
void fig__charge_end(bool stay);                 // away with it; stay: the user is here, the screen stays on
bool fig__charge_on(void);
/// The finger is its own while it shows (a touch puts it away) and until it lifts.
bool fig__charge_touch(bool on);
void fig__charge_draw(void);
int fig__charge_boxes(int b[][4], int max);      // what of it moves now; 0: draw all of it
