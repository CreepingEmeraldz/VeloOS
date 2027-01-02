// Installed apps where WAMR isn't built yet (the Windows simulator): none, and the console says so (sys/wasm_apps.c).
#include <stdio.h>
#include "figos.h"
#include "fig_wasm.h"
void fig__wasm_boot(void) {}
void fig__wasm_frame(void) {}
const char *fig__wasm_install(const uint8_t *b, uint32_t n, uint32_t v, char *id, int cap) { (void)b; (void)n; (void)v; (void)id; (void)cap; return "installed apps aren't in this build"; }
const char *fig__wasm_uninstall(const char *id) { (void)id; return "installed apps aren't in this build"; }
void fig__wasm_phone(const void *m, int n) { (void)m; (void)n; }
int fig__wasm_count(void) { return 0; }
int fig__wasm_faces(void) { return 0; }
int fig__wasm_list(fig_wasm_info_t *out, int cap) { (void)out; (void)cap; return 0; }
int fig__wasm_loaded_count(void) { return 0; }
bool fig__wasm_unload_id(const char *id) { (void)id; return false; }
int fig__wasm_unload_all_idle(void) { return 0; }
void fig__wasm_screen_off(void) {}
bool fig__wasm_is(const fig_app_t *a) { (void)a; return false; }
uint32_t fig__wasm_version(const fig_app_t *a) { (void)a; return 0; }
bool fig__wasm_face_load(const fig_app_t *a, bool chosen) { (void)a; (void)chosen; return true; }
void fig__wasm_face_rest(const fig_app_t *a) { (void)a; }
void fig__wasm_console(const char *a, const char *rest) { (void)a; (void)rest; printf("@ERR app: installed apps aren't in this build\n"); }
