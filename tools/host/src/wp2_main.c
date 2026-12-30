// The CMF Watch Pro 2 in the simulator, with everything it can run: its built-in apps in its order (boards/wp2/main.c),
// then the games and the rest that are store apps there (`make wp2`, `python tools/watch-sim.py`: that installs the store's
// WebAssembly modules too).
#include "fig_os.h"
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

void app_main(void)
{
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
