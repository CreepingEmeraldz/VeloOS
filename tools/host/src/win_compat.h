// Windows (MSYS2 clang64, MinGW-w64): the few POSIX names the host harness uses that MinGW spells differently.
// Forced into every host file by tools/host/Makefile and tools/link/Makefile on Windows only (-include); nothing on
// macOS or Linux sees it. It includes as little as it can: MinGW's io.h would bring names like tell() into every file.
// (localtime_r and gmtime_r: MinGW has them with _POSIX_THREAD_SAFE_FUNCTIONS, which the Makefiles define too.)
#pragma once
#ifdef _WIN32
#define _CRT_RAND_S                 // (rand_s for link/lk_crypto.c: this header's stdlib.h comes before its own define)
#include <stdlib.h>
// The firmware's clock is the harness's (-Dtime=host_time, tools/host/Makefile). MinGW's time.h defines time() as an
// inline function: seen through that macro it became a local host_time reading the real clock. So time.h is read here
// without the macro, and the macro comes back after it, naming board_host.c's host_time.
#ifdef time
#undef time
#include <time.h>
#define time host_time
time_t host_time(time_t *out);
#else
#include <time.h>
#endif

int __cdecl _mkdir(const char *path);
// mkdir(path, mode) → _mkdir(path): no modes on Windows. Variadic, so MinGW's own one-argument declaration of mkdir
// (io.h, direct.h, when a file includes them) becomes a harmless second declaration of _mkdir.
#define mkdir(path, ...) _mkdir(path)

static inline int setenv(const char *k, const char *v, int overwrite)
{
    if (!overwrite && getenv(k)) return 0;
    return _putenv_s(k, v);
}
#endif

#ifndef FIGOS_WIN_STRCASESTR
#define FIGOS_WIN_STRCASESTR
#include <ctype.h>
#include <stddef.h>
static inline char *strcasestr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    for (; *haystack; haystack++) {
        const char *h = haystack, *n = needle;
        while (*h && *n && tolower((unsigned char)*h) == tolower((unsigned char)*n)) {
            h++;
            n++;
        }
        if (!*n) return (char *)haystack;
    }
    return NULL;
}
#endif
