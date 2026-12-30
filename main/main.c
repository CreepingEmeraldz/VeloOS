#include "figos.h"
#include "activity.h"
#include "alarm.h"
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

void app_main(void)
{
    fig_app_register(&TIMER_APP);
    fig_app_register(&ALARM_APP);
    fig_app_register(&LEVEL_APP);
    fig_app_register(&NOTES_APP);
    fig_app_register(&FLASHLIGHT_APP);
    fig_app_register(&HEART_APP);
    fig_app_register(&ACTIVITY_APP);
    fig_app_register(&STRESS_APP);
    fig_app_register(&OXYGEN_APP);
    fig_app_register(&SLEEP_APP);
    fig_app_register(&MEDIA_APP);
    fig_app_register(&MUSIC_APP);
    fig_app_register(&DIALER_APP);
    fig_app_register(&WORKOUT_APP);
    fig_run();
}
