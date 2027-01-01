// The phone's apps, for their notifications (phone_apps.c, made by phone_apps.py). They aren't registered: they have no
// screens, only a name, a colour and an icon, so a tap on one's notification shows its text (sys/notify.c).
#pragma once
#include <stdint.h>
#include "figos.h"

/// The app of the stock's app type (its message list entry's byte 1); one it doesn't name: "Notification", a bell.
const fig_app_t *phone_app(uint8_t type);
/// base with another name (phone_pkgs.c: the same pointer for the same name).
const fig_app_t *phone_named(const fig_app_t *base, const char *name);
