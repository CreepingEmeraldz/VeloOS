// Photo: shows the picture an app of yours on the phone sends it, and says back that it came. An example of pictures (fig_image*)
// and of messages between an app here and one's own there ("W1…": figos_app.h). What the phone sends, 128 bytes a message at most:
//   "W1photo" 0 size:u32             a JPEG of so many bytes comes (466 x 466 px, 48 KB at most)
//   "W1photo" 1 offset:u32 bytes…    a part of it, in any order
// and what it gets back: "W1photo" 2 (here I am, as the app opens), "W1photo" 3 result:i8 (0: shown; else figos_app.h's FIG_ERR_*),
// "W1photo" 4 offset:u32 (a part is missing: from here on, please). Without one it shows the cover of what the phone plays.
#include "figos_app.h"
#include <string.h>

FIG_APP("photo", "Photo", "9BC2E5", "center");

#define MAX 49152
#define HEAD 8                          // "W1photo" and what it is
#define PART (FIG_PHONE_MSG - HEAD - 4)
static unsigned char jpg[MAX], have[MAX / PART + 1];
static int size, got, shown;
static double heard;

static void say(int what, const void *b, int n)
{
    char m[16] = "W1photo";
    m[7] = (char)what;
    memcpy(m + HEAD, b, (size_t)n);
    fig_phone_send(m, HEAD + n);
}
FIG_EXPORT(enter) void enter(void) { shown = 0; size = 0; say(2, "", 0); }

static void take(const unsigned char *m, int n)
{
    unsigned v;
    if (n < HEAD + 4 || memcmp(m, "W1photo", 7)) return;
    memcpy(&v, m + HEAD, 4);
    heard = fig_now();
    if (m[7] == 0 && v > 0 && v <= MAX) { size = (int)v; got = 0; memset(have, 0, sizeof have); }
    if (m[7] != 1 || !size || v % PART || v >= (unsigned)size) return;
    n -= HEAD + 4;
    if (n != ((int)v + PART < size ? PART : size - (int)v) || have[v / PART]) return;
    memcpy(jpg + v, m + HEAD + 4, (size_t)n);
    have[v / PART] = 1; got += n;
    if (got < size) return;
    signed char r = (signed char)fig_image_set(0, jpg, size);
    shown = !r; size = 0;
    say(3, &r, 1);
}
FIG_EXPORT(step) void step(float dt)
{
    unsigned char m[FIG_PHONE_MSG];
    for (int n; (n = fig_phone_recv(m, sizeof m)) > 0;) take(m, n);
    if (size && fig_now() - heard > 1.5) {                  // some were lost: the first of them
        unsigned v = 0;
        while (have[v / PART]) v += PART;
        say(4, &v, 4);
        heard = fig_now();
    }
}
FIG_EXPORT(draw) void draw(void)
{
    int i = shown ? 0 : FIG_IMAGE_COVER, s = fig_image_size(i), w = s >> 16, h = s & 0xFFFF;
    if (!w || !h) {
        fig_icon(FIG_I_CENTER, 233, 190, 64, FIG_C_ON_SURFACE_VARIANT, 1);
        fig_text_box(FIG_T_BODY_LARGE, FIG_S("Send a picture from the phone"), 73, 244, 320, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE, 1);
        return;
    }
    float k = 466.0f / (w < h ? w : h);                     // over the whole glass, its middle
    if (!shown) k = 300.0f / (w < h ? w : h);
    fig_image(i, 233 - w * k / 2, 233 - h * k / 2, w * k, h * k, shown ? 0 : 36, 1);
}
