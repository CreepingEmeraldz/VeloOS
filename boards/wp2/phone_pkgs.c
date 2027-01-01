// The app a notification of the phone's came from (sys/notify.c board_note_app): from its Android package the icon
// phone_apps.c has, else its own name with the bell. The notifications keep the pointer.
#include <stdio.h>
#include <string.h>
#include "phone_apps.h"
#include "phone_names.h"

static const struct { const char *pkg; uint8_t type; } PKG[] = {       // a package that begins so
    { "com.whatsapp", 0x08 }, { "org.telegram", 0x0C }, { "org.thunderdog.challegram", 0x0C }, { "com.facebook.orca", 0x0D },
    { "com.facebook.mlite", 0x0D }, { "com.facebook.katana", 0x11 }, { "com.facebook.lite", 0x11 }, { "com.instagram.", 0x12 },
    { "com.zhiliaoapp.musically", 0x13 }, { "com.ss.android.ugc", 0x13 }, { "jp.naver.line", 0x14 }, { "com.discord", 0x15 },
    { "com.twitter.android", 0x19 }, { "com.google.android.gm", 0x1B }, { "com.microsoft.office.outlook", 0x1D },
    { "com.viber", 0x02 }, { "com.snapchat", 0x09 }, { "com.tencent.mm", 0x01 }, { "com.Slack", 0x06 },
    { "com.google.android.youtube", 0x07 }, { "com.linear", 0x0B }, { "com.github.android", 0x0E }, { "com.vkontakte", 0x10 },
    { "org.thoughtcrime.securesms", 0x16 }, { "com.microsoft.teams", 0x17 }, { "com.google.android.calendar", 0x0F },
    { "com.samsung.android.calendar", 0x0F }, { "com.google.android.apps.messaging", 0x00 }, { "com.samsung.android.messaging", 0x00 },
    { "com.android.mms", 0x00 }, { "com.samsung.android.email", 0x05 }, { "com.google.android.dialer", 0xFD },
    { "com.samsung.android.dialer", 0xFD }, { "com.android.dialer", 0xFD }, { "com.android.server.telecom", 0xFD },
};

// ponytail: 32 names in one run, the apps after them are "Notification"; reuse the ones no notification has if it fills
const fig_app_t *phone_named(const fig_app_t *base, const char *name)
{
    static fig_app_t named[32];
    static char names[32][24];
    char n[24];
    snprintf(n, sizeof n, "%s", name);
    for (size_t k = strlen(n); k && ((uint8_t)n[k - 1] & 0xC0) == 0x80; ) {            // never half a letter
        size_t lead = k - 1;
        while (lead && ((uint8_t)n[lead] & 0xC0) == 0x80) lead--;
        const uint8_t c = (uint8_t)n[lead];
        if (k - lead < (c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u)) n[lead] = 0;
        break;
    }
    if (!n[0]) return base;
    for (int i = 0; i < 32; i++) {
        if (!names[i][0]) { strcpy(names[i], n); named[i] = *base; named[i].name = names[i]; }
        if (!strcmp(names[i], n)) return &named[i];
    }
    return base;
}

const fig_app_t *board_note_app(const char *pkg, const char *name)
{
    for (size_t i = 0; i < sizeof PKG / sizeof *PKG; i++) if (!strncmp(pkg, PKG[i].pkg, strlen(PKG[i].pkg))) return phone_app(PKG[i].type);
    char n[24];
    if (!name[0]) { phone_name(pkg, n, sizeof n); name = n; }
    return phone_named(phone_app(0xFF), name);
}
