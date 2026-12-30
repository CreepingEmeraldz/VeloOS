// What WAMR's own queue and timer refer to and figOS never runs (one thread: boards/wp2/wamr/wamr_wp2.c). The watch's
// linker drops the code that asks for them; the simulator's keeps it.
#include "platform_api_vmcore.h"
#include "platform_api_extension.h"

int os_cond_init(korp_cond *c) { *c = 0; return BHT_OK; }
int os_cond_destroy(korp_cond *c) { (void)c; return BHT_OK; }
int os_cond_reltimedwait(korp_cond *c, korp_mutex *m, uint64 us) { (void)c; (void)m; (void)us; return BHT_ERROR; }
int os_cond_signal(korp_cond *c) { (void)c; return BHT_OK; }
int os_dumps_proc_mem_info(char *out, unsigned int size) { (void)out; (void)size; return -1; }
