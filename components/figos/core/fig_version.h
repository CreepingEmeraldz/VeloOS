// figOS's firmware version: this line is the one place it's written (README.md, "Versioning"). The root CMakeLists.txt
// reads it into PROJECT_VER, with the commit after a +. A release tag must match it.
#pragma once

#define FIG_OS_VERSION "0.1.0"
// what people see: this system is VeloOS, based on figOS (whose version that is); ids, protocols and code keep figOS's name
#define FIG_OS_NAME "VeloOS"

#ifndef HOST
#include <string.h>
#include "esp_app_desc.h"
// the commit this firmware was built from (8 hex digits, -dirty with uncommitted changes), or "unknown"
static inline const char *fig_os_commit(void)
{
    const char *p = strchr(esp_app_get_description()->version, '+');
    return p ? p + 1 : "unknown";
}
#else
// a firmware built from the host's sources (boards/wp2): its image's version code, which its build gives (firmware/build)
#ifdef FIG_FW_BUILD
#define FIG__STR2(x) #x
#define FIG__STR(x) FIG__STR2(x)
#ifndef FIG_FW_STAMP                         // when it was built (MMDD-HHMM): two builds of one number are told apart by it
#define FIG_FW_STAMP "?"
#endif
static inline const char *fig_os_commit(void) { return "build " FIG__STR(FIG_FW_BUILD) "/" FIG_FW_STAMP; }
#else
static inline const char *fig_os_commit(void) { return "simulator"; }
#endif
#endif
