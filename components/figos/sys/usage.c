// What the battery loses an hour with the screen on, on the always-on face and dark, for Settings > Battery: measured, since
// nothing tells what a part of the device draws. Counted since the start (no writes to flash for it).
#include <stdbool.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "usage.h"

static struct { float s[3], lostS[3], lost[3]; time_t at, look; int bat; } U;   // s: seconds since the last whole percent

void fig__usage_step(int mode)
{
    time_t t = time(NULL);
    long dt = (long)(t - U.at);
    if (mode < 0 || mode > 2 || dt == 0) return;
    U.at = t;
    if (dt < 0 || dt > 7200) { memset(U.s, 0, sizeof U.s); U.bat = 0; return; }      // the clock was set
    U.s[mode] += (float)dt;
    if (t - U.look < 30 && t >= U.look) return;
    U.look = t;
    bool usb = false, charging = false;
    int b = board_battery(&usb, &charging);
    if (usb || charging || b <= 0 || !U.bat || b > U.bat) { memset(U.s, 0, sizeof U.s); U.bat = usb || charging || b <= 0 ? 0 : b; return; }
    if (b == U.bat) return;
    // a percent counts for the way most of its time was spent, when it was nearly all of it
    float all = U.s[0] + U.s[1] + U.s[2];
    for (int k = 0; k < 3; k++) if (U.s[k] > 0.85f * all) { U.lost[k] += (float)(U.bat - b); U.lostS[k] += all; }
    memset(U.s, 0, sizeof U.s);
    U.bat = b;
}
float fig__usage_rate(int mode) { return U.lost[mode] >= 2 ? U.lost[mode] * 3600 / U.lostS[mode] : -1; }
