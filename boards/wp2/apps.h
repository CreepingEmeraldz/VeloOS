// The watch's built-in apps, in the launcher's order: main.c registers them on the watch, tools/host/src/wp2_main.c in the
// simulator. An app added here goes into the Makefile's APPS too.
#pragma once
#include "activity.h"
#include "alarm.h"
#include "calendar.h"
#include "camera.h"
#include "dialer.h"
#include "flashlight.h"
#include "forecast.h"
#include "gemini.h"
#include "heart.h"
#include "level.h"
#include "media.h"
#include "memo.h"
#include "oxygen.h"
#include "shop.h"
#include "sleep.h"
#include "storage.h"
#include "stress.h"
#include "timer.h"
#include "whatsapp.h"
#include "workout.h"

static inline void wp2_apps_register(void)
{
    static const fig_app_t *const APPS[] = {
        &TIMER_APP, &ALARM_APP, &CALENDAR_APP, &FORECAST_APP, &GEMINI_APP, &MEMO_APP, &WHATSAPP_APP, &CAMERA_APP, &HEART_APP,
        &ACTIVITY_APP, &WORKOUT_APP, &SLEEP_APP, &STRESS_APP, &OXYGEN_APP, &MEDIA_APP, &MUSIC_APP,
        &DIALER_APP, &SHOP_APP, &STORAGE_APP, &LEVEL_APP, &FLASHLIGHT_APP,
    };
    for (unsigned i = 0; i < sizeof APPS / sizeof APPS[0]; i++) fig_app_register(APPS[i]);
}
