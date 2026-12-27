// figOS's main on the Watch Pro 2: the reference apps that need nothing the watch lacks (Makefile APPS), then the OS.
// The games and Pomodoro are store apps here (wasm-apps/), under the built-in ones' ids, so their settings carry over
// (but Orbit: orbit-rim).
// The entry (shell/src/main.rs) runs it as figOS's first task.
#include "figos.h"
#include "activity.h"
#include "dialer.h"
#include "flashlight.h"
#include "heart.h"
#include "level.h"
#include "media.h"
#include "notes.h"
#include "oxygen.h"
#include "sleep.h"
#include "stress.h"
#include "timer.h"
#include "workout.h"

void wp2_figos_main(void *arg)
{
    (void)arg;
    fig_app_register(&TIMER_APP);
    fig_app_register(&LEVEL_APP);
    fig_app_register(&NOTES_APP);
    fig_app_register(&FLASHLIGHT_APP);
    fig_app_register(&HEART_APP);
    fig_app_register(&ACTIVITY_APP);
    fig_app_register(&STRESS_APP);
    fig_app_register(&OXYGEN_APP);
    fig_app_register(&SLEEP_APP);
    fig_app_register(&MEDIA_APP);
    fig_app_register(&DIALER_APP);
    fig_app_register(&WORKOUT_APP);
    fig_run();
}
