// (the OS's) The charging motion (sys/charge.c): a layer over everything, from the moment the device meets its charger.
#pragma once
#include <stdbool.h>
/// Every pass of the frame loop. Not 0: it was just put on the charger (the caller turns the screen on, then _start; 2: as
/// it stands, a full battery's charger only stopped and started).
int fig__charge_step(double now, bool dark);
void fig__charge_start(double now, bool rest);   // rest: as it stands at its end, not played
void fig__charge_end(void);                      // away with it
/// On the charger with something else showing: it may stand there in place of a dark screen.
bool fig__charge_docked(double now);
bool fig__charge_dim(double now);                // nobody has touched it for a while: at the brightness of a screen about to go off
bool fig__charge_on(void);
bool fig__charge_look(int set);                  // the user wants it (set 0 or 1: from now on; < 0: only asks)
/// The finger is its own while it shows (a touch puts it away) and until it lifts.
bool fig__charge_touch(bool on);
void fig__charge_draw(void);
int fig__charge_boxes(int b[][4], int max);      // what of it moves now; 0: draw all of it
