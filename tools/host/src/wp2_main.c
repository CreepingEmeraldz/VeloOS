// The CMF Watch Pro 2 in the simulator, with everything it can run: its built-in apps in its order (boards/wp2/main.c),
// then the games and the rest that are store apps there (`make wp2`, `python tools/watch-sim.py`: that installs the store's
// WebAssembly modules too).
#include "fig_os.h"
#include "../../../boards/wp2/apps.h"

void app_main(void)
{
    wp2_apps_register();
    fig_run();
}
