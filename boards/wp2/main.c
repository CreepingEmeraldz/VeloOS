// figOS's main on the Watch Pro 2: the reference apps that need nothing the watch lacks (Makefile APPS), then the OS.
// The games and Pomodoro are store apps here (wasm-apps/), under the built-in ones' ids, so their settings carry over
// (but Orbit: orbit-rim).
// The entry (shell/src/main.rs) runs it as figOS's first task.
#include "figos.h"
#include "apps.h"

void wp2_figos_main(void *arg)
{
    (void)arg;
    wp2_apps_register();
    fig_run();
}
