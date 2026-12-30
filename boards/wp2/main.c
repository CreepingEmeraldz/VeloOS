// figOS's main on the Watch Pro 2: the reference apps that need nothing the watch lacks (Makefile APPS), then the OS.
// The games and Pomodoro are store apps here (wasm-apps/), under the built-in ones' ids, so their settings carry over
// (but Orbit: orbit-rim).
// The entry (shell/src/main.rs) runs it as figOS's first task.
#include "figos.h"
#include "activity.h"
#include "camera.h"
#include "dialer.h"
#include "flashlight.h"
#include "forecast.h"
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
#include "workout.h"

void wp2_figos_main(void *arg)
{
    (void)arg;
    fig_app_register(&TIMER_APP);
    fig_app_register(&FORECAST_APP);
    fig_app_register(&MEMO_APP);
    fig_app_register(&CAMERA_APP);
    fig_app_register(&HEART_APP);
    fig_app_register(&ACTIVITY_APP);
    fig_app_register(&WORKOUT_APP);
    fig_app_register(&SLEEP_APP);
    fig_app_register(&STRESS_APP);
    fig_app_register(&OXYGEN_APP);
    fig_app_register(&MEDIA_APP);
    fig_app_register(&DIALER_APP);
    fig_app_register(&SHOP_APP);
    fig_app_register(&STORAGE_APP);
    fig_app_register(&LEVEL_APP);
    fig_app_register(&FLASHLIGHT_APP);
    fig_run();
}
