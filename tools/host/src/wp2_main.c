// The CMF Watch Pro 2 in the simulator, with everything it can run: its built-in apps in its order (boards/wp2/main.c),
// then the games and the rest that are store apps there (`make wp2`, `python tools/watch-sim.py`: that installs the store's
// WebAssembly modules too).
#include "fig_os.h"
#include "../../../boards/wp2/apps.h"

void app_main(void)
{
    extern void host_gpu_fake(const char *a, const char *rest);
    fig_console_add("gpufake", host_gpu_fake);
    wp2_apps_register();
    fig_run();
}
