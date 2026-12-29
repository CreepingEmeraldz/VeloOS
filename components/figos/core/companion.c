// IDK Companion's messages (companion.h, docs/r1-extensions.md). The state is one block in PSRAM, made at the first use.
#include "companion.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fig_err.h"

double fig_now(void);

__attribute__((weak)) bool board_companion_link(void) { return false; }
__attribute__((weak)) int board_companion_recv(void *buf, int cap) { (void)buf; (void)cap; return 0; }

#define MSG 128                          // a message, at most
#define TXN 12                           // messages waiting for the link
#define OFFLINE_S 6                      // a link gone this long is gone (it drops and comes back within a few seconds)
#define ANSWER_S 12                      // a small request's answer
#define VOICE_S 45                       // a clip's transcription and its reply
#define ASK_S 60                         // Gemini's answer
#define SOS_AGAIN_S 3                    // an SOS nobody answered goes again
#define SOS_S 90                         // … for this long
#define MEDIA_AGAIN_S 5                  // the player asked for again while nothing has come

typedef struct { uint8_t n, b[MSG]; } tx_t;
typedef struct { cp_state_t state; cp_err_t err; double until; } req_t;

static struct {
    tx_t tx[TXN];
    int txn;
    double linkAt;                       // when the link was last there
    bool linked;
    // the clip on its way (one)
    uint8_t *clip;
    size_t clipN, clipAt;
    uint16_t seq;
    uint8_t again;                       // sent again after the phone missed a part
    uint32_t key;
    req_t reply;
    uint32_t noteKey;                    // the notification replies are for, and its first words (R1N): 0 told, or none
    char noteTitle[45], noteText[77];
    // Gemini
    req_t ask;
    uint32_t askV;
    int heardN, answerN, part;
    char heard[256], answer[CP_ANSWER_MAX];
    // the player
    bool heardOf;                        // it said something since the link came
    uint8_t noAccess;
    cp_media_t m;
    double posAt, askedAt, queueAskedAt;
    uint8_t queueHave, queueTotal, queueTries;
    cp_item_t q[CP_QUEUE_MAX], qIn[CP_QUEUE_MAX];
    // calls
    req_t dial;
    cp_contact_t favs[CP_FAVS_MAX];
    int favsN;
    uint32_t favsV;
    // SOS
    req_t sos;
    uint8_t sosKind, sosId;
    cp_sos_how_t sosHow;
    double sosNext;
} *S;

static bool st(void)
{
    if (!S) {
        S = heap_caps_calloc(1, sizeof *S, MALLOC_CAP_SPIRAM);
        if (S) { S->linkAt = -1e9; S->m.volume = -1; }
    }
    return S != NULL;
}

static bool link_now(void) { return board_companion_link(); }
bool cp_on(void) { return link_now() || (S && fig_now() - S->linkAt < OFFLINE_S); }

const char *cp_err_title(cp_err_t e)
{
    switch (e) {
    case CP_ERR_OFFLINE: return "Phone not connected";
    case CP_ERR_NO_ANSWER: return "No answer from the phone";
    case CP_ERR_NO_SPEECH: return "Didn't catch that";
    case CP_ERR_NO_KEY: return "Add a Gemini key";
    case CP_ERR_NO_NET: return "Phone is offline";
    case CP_ERR_PERMISSION: return "Not allowed yet";
    case CP_ERR_MEMORY: return "Not enough memory";
    default: return "That didn't work";
    }
}
const char *cp_err_text(cp_err_t e)
{
    switch (e) {
    case CP_ERR_OFFLINE: return "Open IDK Companion on your phone";
    case CP_ERR_NO_ANSWER: return "Check that IDK Companion is running";
    case CP_ERR_NO_SPEECH: return "Speak closer to the watch";
    case CP_ERR_NO_KEY: return "In IDK Companion, under Gemini";
    case CP_ERR_NO_NET: return "It needs the internet for this";
    case CP_ERR_PERMISSION: return "Allow it in IDK Companion";
    case CP_ERR_MEMORY: return "Close an app and try again";
    default: return "Try again in a moment";
    }
}

// ----- sending -----

static int tx_raw(const void *b, int n)
{
    int rc = board_phone_rpc(b, n);
    return rc;
}

static int send_at(const void *msg, int n, bool first)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (n < 1 || n > MSG) return FIG_ERR_ARG;
    if (!cp_on()) return FIG_ERR_OFFLINE;
    if (!S->txn && tx_raw(msg, n) == FIG_OK) return FIG_OK;
    if (S->txn == TXN) return FIG_ERR_BUSY;
    int at = first ? 0 : S->txn;
    memmove(&S->tx[at + 1], &S->tx[at], (size_t)(S->txn - at) * sizeof S->tx[0]);
    S->tx[at].n = (uint8_t)n;
    memcpy(S->tx[at].b, msg, (size_t)n);
    S->txn++;
    return FIG_OK;
}
int cp_send(const void *msg, int n) { return send_at(msg, n, false); }

static bool pump_tx(void)                // false: the link takes no more now
{
    while (S->txn) {
        if (tx_raw(S->tx[0].b, S->tx[0].n) != FIG_OK) return false;
        memmove(&S->tx[0], &S->tx[1], (size_t)--S->txn * sizeof S->tx[0]);
    }
    return true;
}

bool cp_sending(void) { return S && (S->txn || (S->clip && S->clipAt < S->clipN)); }
bool cp_waiting(void)
{
    if (!S) return false;
    const req_t *r[] = { &S->reply, &S->ask, &S->sos, &S->dial };
    for (int i = 0; i < 4; i++) if (r[i]->state == CP_SENDING || r[i]->state == CP_WORKING) return true;
    return false;
}

static bool open_req(const req_t *r) { return r->state == CP_SENDING || r->state == CP_WORKING; }
static void fail(req_t *r, cp_err_t e) { r->state = CP_FAILED; r->err = e; }
static void done(req_t *r) { r->state = CP_DONE; r->err = CP_OK; }
static cp_err_t err_of(int rc) { return rc == FIG_ERR_OFFLINE ? CP_ERR_OFFLINE : rc == FIG_ERR_NO_MEM ? CP_ERR_MEMORY : CP_ERR_REFUSED; }

// ----- a clip: 16 kHz → 8 kHz (each sample with its neighbours, so what is over 4 kHz doesn't fold into the voice) →
// IMA ADPCM, 4 KB a second, the low nibble first. ponytail: made in one go as the recording ends (a 20 s clip: tens of
// ms on the watch); made while it records if that frame ever shows -----
static const int16_t IMA_STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
    8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static uint8_t ima(int s, int *pred, int *idx)
{
    static const int8_t IDX[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    int step = IMA_STEP[*idx], diff = s - *pred, code = 0, delta = step >> 3;
    if (diff < 0) { code = 8; diff = -diff; }
    for (int bit = 4; bit; bit >>= 1, step >>= 1) if (diff >= step) { code |= bit; diff -= step; delta += step; }
    *pred += code & 8 ? -delta : delta;
    *pred = *pred > 32767 ? 32767 : *pred < -32768 ? -32768 : *pred;
    *idx += IDX[code & 7];
    *idx = *idx < 0 ? 0 : *idx > 88 ? 88 : *idx;
    return (uint8_t)code;
}
static uint8_t *encode(const int16_t *pcm, size_t n, size_t *out)
{
    size_t n8 = n / 2 & ~(size_t)1;
    uint8_t *b = n8 ? heap_caps_malloc(n8 / 2, MALLOC_CAP_SPIRAM) : NULL;
    if (!b) return NULL;
    int pred = 0, idx = 0;
    for (size_t i = 0; i < n8; i++) {
        size_t k = i * 2;
        int s = ((k ? pcm[k - 1] : pcm[0]) + 2 * pcm[k] + pcm[k + 1]) / 4;
        uint8_t c = ima(s, &pred, &idx);
        if (i & 1) b[i / 2] |= (uint8_t)(c << 4); else b[i / 2] = c;
    }
    *out = n8 / 2;
    return b;
}

static void clip_free(void) { heap_caps_free(S->clip); S->clip = NULL; S->clipN = S->clipAt = 0; }

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static req_t *clip_req(void) { return S->key == CP_ASK ? &S->ask : &S->reply; }

static void pump_clip(double t)
{
    while (S->clip && S->clipAt < S->clipN) {
        uint8_t m[MSG] = { 'R', '1', 'V' };
        bool first = S->clipAt == 0;
        int h = first ? 12 : 10;
        size_t k = S->clipN - S->clipAt;
        if (k > (size_t)(MSG - h)) k = (size_t)(MSG - h);
        m[3] = (uint8_t)((first ? 1 : 0) | (S->clipAt + k == S->clipN ? 2 : 0));
        put32(m + 4, S->key);
        m[8] = (uint8_t)S->seq; m[9] = (uint8_t)(S->seq >> 8);
        if (first) { m[10] = 8000 & 0xFF; m[11] = 8000 >> 8; }
        memcpy(m + h, S->clip + S->clipAt, k);
        if (tx_raw(m, h + (int)k) != FIG_OK) return;
        S->clipAt += k; S->seq++;
        if (S->clipAt == S->clipN) {     // all of it gone: kept until the phone says it has it
            clip_req()->state = CP_WORKING;
            clip_req()->until = t + ANSWER_S;     // to say it has it (R1V 2); then as long as the words take
        }
    }
}

static void cut(char *to, size_t cap, const char *s, int n);
void cp_reply_about(uint32_t key, const char *title, const char *text)
{
    if (!st()) return;
    S->noteKey = key;
    cut(S->noteTitle, sizeof S->noteTitle, title, (int)strlen(title));
    cut(S->noteText, sizeof S->noteText, text, (int)strlen(text));
}
// Which notification the reply is for, before the reply: the key is this watch's own (its clock, its cut of the words),
// so the phone finds the message by its words
static void tell_note(uint32_t key)
{
    if (S->noteKey != key || key == CP_ASK) return;
    uint8_t m[MSG] = { 'R', '1', 'N' };
    int a = (int)strlen(S->noteTitle), b = (int)strlen(S->noteText);
    put32(m + 3, key);
    memcpy(m + 7, S->noteTitle, (size_t)a + 1);
    memcpy(m + 8 + a, S->noteText, (size_t)b);
    cp_send(m, 8 + a + b);
}

int cp_reply_voice(uint32_t key, const int16_t *pcm, size_t n)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (!pcm || n < 2) return FIG_ERR_ARG;
    clip_free();
    S->key = key;
    req_t *r = clip_req();
    *r = (req_t){ .state = CP_SENDING };
    if (key == CP_ASK) { S->heardN = S->answerN = S->part = 0; S->heard[0] = S->answer[0] = 0; S->askV++; }
    if (!cp_on()) { fail(r, CP_ERR_OFFLINE); return FIG_ERR_OFFLINE; }
    S->clip = encode(pcm, n, &S->clipN);
    if (!S->clip) { fail(r, CP_ERR_MEMORY); return FIG_ERR_NO_MEM; }
    S->seq = 0; S->again = 0;
    tell_note(key);
    if (pump_tx()) pump_clip(fig_now());
    return FIG_OK;
}

int cp_reply_text(uint32_t key, const char *s)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[MSG] = { 'R', '1', 'R', 0 };
    size_t n = s ? strlen(s) : 0;
    if (!n) return FIG_ERR_ARG;
    if (n > MSG - 8) { n = MSG - 8; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }    // never half a letter
    put32(m + 4, key);
    memcpy(m + 8, s, n);
    if (cp_on()) tell_note(key);
    int rc = cp_send(m, 8 + (int)n);
    S->key = key;
    S->reply = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    if (rc != FIG_OK) fail(&S->reply, err_of(rc));
    return rc;
}

cp_state_t cp_reply_state(cp_err_t *err, float *progress)
{
    if (err) *err = S ? S->reply.err : CP_OK;
    if (progress) *progress = S && S->clipN && S->key != CP_ASK ? (float)S->clipAt / S->clipN : 0;
    return S ? S->reply.state : CP_IDLE;
}
void cp_reply_cancel(void)
{
    if (!S) return;
    if (S->key != CP_ASK) clip_free();
    S->reply = (req_t){ 0 };
}

// ----- Gemini -----

void cp_ask(cp_ask_t *o)
{
    memset(o, 0, sizeof *o);
    o->heard = o->answer = "";
    if (!S) return;
    o->state = S->ask.state; o->err = S->ask.err; o->version = S->askV;
    o->progress = S->clipN && S->key == CP_ASK ? (float)S->clipAt / S->clipN : 0;
    o->heard = S->heard; o->answer = S->answer;
}
void cp_ask_cancel(void)
{
    if (!S) return;
    if (S->key == CP_ASK) clip_free();
    if (open_req(&S->ask)) cp_send("R1G\x03", 4);        // (it stops asking)
    S->ask = (req_t){ 0 };
}
int cp_open_assistant(void) { return cp_send("R1G\0", 4); }

static void append(char *to, int cap, int *n, const uint8_t *s, int k)
{
    if (k > cap - 1 - *n) { k = cap - 1 - *n; while (k > 0 && (s[k] & 0xC0) == 0x80) k--; }
    if (k <= 0) return;
    memcpy(to + *n, s, (size_t)k);
    *n += k; to[*n] = 0;
}

static void on_gemini(const uint8_t *m, int n)           // m: after "R1G"
{
    if (!open_req(&S->ask)) return;                      // an answer to a question that was dropped
    S->ask.until = fig_now() + ASK_S;
    switch (m[0]) {
    case 0x20:                                           // what was heard: flags (bit 0: the last part), text
        if (n < 2) return;
        clip_free();                                     // (it has the clip)
        S->ask.state = CP_WORKING;
        append(S->heard, sizeof S->heard, &S->heardN, m + 2, n - 2);
        break;
    case 0x21:                                           // the answer: part, flags (bit 0: the last), text
        if (n < 3) return;
        if (m[1] != (uint8_t)S->part) return;            // one sent twice
        S->part++;
        append(S->answer, sizeof S->answer, &S->answerN, m + 3, n - 3);
        if (m[2] & 1) { clip_free(); done(&S->ask); }
        break;
    case 0x2F: {
        static const cp_err_t E[] = { CP_ERR_REFUSED, CP_ERR_NO_KEY, CP_ERR_NO_SPEECH, CP_ERR_NO_NET, CP_ERR_REFUSED };
        clip_free();
        fail(&S->ask, n > 1 && m[1] < 5 ? E[m[1]] : CP_ERR_REFUSED);
        break;
    }
    default: return;
    }
    S->askV++;
}

// ----- the player -----

// "one|two" into two strings, each cut at a whole character
static void cut(char *to, size_t cap, const char *s, int n)
{
    if (n > (int)cap - 1) { n = (int)cap - 1; while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    memcpy(to, s, (size_t)n); to[n] = 0;
}
static void pair(const uint8_t *s, int n, char *a, size_t ac, char *b, size_t bc)
{
    const uint8_t *bar = memchr(s, '|', (size_t)n);
    int k = bar ? (int)(bar - s) : n;
    cut(a, ac, (const char *)s, k);
    cut(b, bc, bar ? (const char *)bar + 1 : "", bar ? n - k - 1 : 0);
}

static int pos_now(void)
{
    int p = S->m.pos_s;
    if (S->m.now.playing) p += (int)(fig_now() - S->posAt);
    return S->m.dur_s && p > S->m.dur_s ? S->m.dur_s : p;
}

static void queue_state(cp_queue_state_t q, int n)
{
    if (S->m.queue == q && S->m.queue_n == n) return;
    S->m.queue = q; S->m.queue_n = n; S->m.version++;
}

static void on_media(const uint8_t *m, int n)            // m: after "R1M"
{
    cp_media_t *M = &S->m;
    S->heardOf = true;
    if (m[0] == 0x10 && n >= 2) {                        // what plays: playing, "title|artist"
        fig_media_t f = { .available = true, .playing = m[1] != 0 };
        pair(m + 2, n - 2, f.title, sizeof f.title, f.artist, sizeof f.artist);
        S->noAccess = 0;
        if (strcmp(f.title, M->now.title) || strcmp(f.artist, M->now.artist)) { M->pos_s = M->dur_s = 0; S->posAt = fig_now(); }
        else if (f.playing != M->now.playing) { M->pos_s = pos_now(); S->posAt = fig_now(); }
        if (memcmp(&f, &M->now, sizeof f)) { M->now = f; M->version++; }
    } else if (m[0] == 0x11 && n >= 3) {                 // an item of the queue: which, how many, "title|artist"
        int i = m[1], total = m[2] > CP_QUEUE_MAX ? CP_QUEUE_MAX : m[2];
        S->queueAskedAt = 0;
        if (!total) { queue_state(CP_QUEUE_EMPTY, 0); return; }
        if (i >= total) return;
        if (i == 0 || total != S->queueTotal) { S->queueHave = 0; S->queueTotal = (uint8_t)total; }
        pair(m + 3, n - 3, S->qIn[i].title, sizeof S->qIn[i].title, S->qIn[i].artist, sizeof S->qIn[i].artist);
        S->queueHave |= (uint8_t)(1u << i);
        if (S->queueHave != (uint8_t)((1u << total) - 1)) { S->queueAskedAt = fig_now(); return; }     // (the rest is asked for again if it doesn't come)
        if (memcmp(S->q, S->qIn, (size_t)total * sizeof S->q[0]) || M->queue_n != total) M->version++;
        memcpy(S->q, S->qIn, sizeof S->q);               // shown whole, never half a list
        queue_state(CP_QUEUE_ON, total);
    } else if (m[0] == 0x12 && n >= 2) {                 // 0 nothing plays, 1 no access to the players, 2 this player shares no queue
        if (m[1] == 2) { S->queueAskedAt = 0; queue_state(CP_QUEUE_UNSHARED, 0); return; }
        S->noAccess = m[1] == 1;
        memset(&M->now, 0, sizeof M->now);
        S->queueAskedAt = 0; queue_state(CP_QUEUE_EMPTY, 0);
        M->version++;
    } else if (m[0] == 0x13 && n >= 6) {                 // position s, length s (u16 each), volume 0…100
        int dur = m[3] | m[4] << 8, vol = m[5] > 100 ? -1 : m[5];
        if (dur != M->dur_s || vol != M->volume) M->version++;
        M->pos_s = m[1] | m[2] << 8; S->posAt = fig_now();
        M->dur_s = dur; M->volume = vol;
    }
}

void cp_media(cp_media_t *o)
{
    if (!st()) { memset(o, 0, sizeof *o); return; }
    *o = S->m;
    o->pos_s = pos_now();
    o->state = !cp_on() ? CP_MEDIA_OFFLINE : S->noAccess ? CP_MEDIA_NO_ACCESS : S->m.now.available ? CP_MEDIA_ON
             : S->heardOf || (S->askedAt && fig_now() - S->askedAt > 2 * MEDIA_AGAIN_S) ? CP_MEDIA_NONE : CP_MEDIA_ASKING;
}
bool cp_media_item(int i, cp_item_t *out)
{
    if (!S || i < 0 || i >= S->m.queue_n) return false;
    *out = S->q[i];
    return true;
}
int cp_media_cmd(int cmd, int arg)
{
    uint8_t m[5] = { 'R', '1', 'M', (uint8_t)cmd, (uint8_t)arg };
    int rc = cp_send(m, sizeof m);
    if (rc != FIG_OK) return rc;
    double t = fig_now();
    if (cmd == CP_MEDIA_REFRESH) {
        S->askedAt = S->queueAskedAt = t; S->queueTries = 0;
        if (S->m.queue != CP_QUEUE_ON) queue_state(CP_QUEUE_ASKING, 0);
    }
    if (cmd == FIG_MEDIA_PLAY || cmd == FIG_MEDIA_PAUSE) {      // as if it had: the phone's word, a moment later, is what counts
        S->m.pos_s = pos_now(); S->posAt = t;
        S->m.now.playing = cmd == FIG_MEDIA_PLAY; S->m.version++;
    }
    return FIG_OK;
}

// ----- calls -----

int cp_dial(const char *number)
{
    if (!st()) return FIG_ERR_NO_MEM;
    size_t n = number ? strlen(number) : 0;
    if (!n || n > 24) return FIG_ERR_ARG;
    uint8_t m[4 + 24] = { 'R', '1', 'D', 1 };
    memcpy(m + 4, number, n);
    int rc = cp_send(m, 4 + (int)n);
    S->dial = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    if (rc != FIG_OK) fail(&S->dial, err_of(rc));
    return rc;
}
cp_state_t cp_dial_state(cp_err_t *err) { if (err) *err = S ? S->dial.err : CP_OK; return S ? S->dial.state : CP_IDLE; }
int cp_favs(cp_contact_t *out, int max_n)
{
    int n = S ? S->favsN < max_n ? S->favsN : max_n : 0;
    if (n > 0) memcpy(out, S->favs, (size_t)n * sizeof *out);
    return n;
}
uint32_t cp_favs_version(void) { return S ? S->favsV : 0; }
int cp_favs_ask(void) { return cp_send("R1D\x02", 4); }

static void on_calls(const uint8_t *m, int n)            // m: after "R1D"
{
    if (m[0] == 0x11 && n >= 2) {                        // the call: 1 dials, 2 may not (the number is shown there), 0 failed
        if (!open_req(&S->dial)) return;
        if (m[1] == 1) done(&S->dial); else fail(&S->dial, m[1] == 2 ? CP_ERR_PERMISSION : CP_ERR_REFUSED);
    } else if (m[0] == 0x10 && n >= 3) {                 // a favourite: which, how many, "name|number"
        int i = m[1], total = m[2] > CP_FAVS_MAX ? CP_FAVS_MAX : m[2];
        if (!total) { S->favsN = 0; S->favsV++; return; }
        if (i >= total) return;
        pair(m + 3, n - 3, S->favs[i].name, sizeof S->favs[i].name, S->favs[i].number, sizeof S->favs[i].number);
        if (S->favsN > total) S->favsN = total;
        if (i + 1 > S->favsN) S->favsN = i + 1;
        S->favsV++;
    }
}

// ----- SOS -----

static void sos_send(double t)
{
    uint8_t m[5] = { 'R', '1', 'F', S->sosKind, S->sosId };      // (the same id each time: one call, however often it came)
    if (send_at(m, sizeof m, true) == FIG_OK) S->sosNext = t + SOS_AGAIN_S;
}
int cp_sos(uint8_t kind)
{
    if (!st()) return FIG_ERR_NO_MEM;
    double t = fig_now();
    S->sosKind = kind;
    S->sosId = S->sosId == 255 ? 1 : (uint8_t)(S->sosId + 1);
    S->sosHow = CP_SOS_ALARM;
    S->sos = (req_t){ .state = CP_SENDING, .until = t + SOS_S };
    S->sosNext = 0;
    sos_send(t);
    return FIG_OK;
}
cp_state_t cp_sos_state(cp_err_t *err, cp_sos_how_t *how)
{
    if (err) *err = S ? S->sos.err : CP_OK;
    if (how) *how = S ? S->sosHow : CP_SOS_ALARM;
    return S ? S->sos.state : CP_IDLE;
}
void cp_sos_end(void) { if (S) S->sos = (req_t){ 0 }; }

// ----- the phone's messages -----

bool cp_msg(const void *msg, int n)
{
    const uint8_t *m = msg;
    if (n < 4 || m[0] != 'R' || m[1] != '1' || !st()) return false;
    switch (m[2]) {
    case 'M': if (n >= 5) on_media(m + 3, n - 3); return true;
    case 'D': on_calls(m + 3, n - 3); return true;
    case 'G': if (n >= 5) on_gemini(m + 3, n - 3); return true;   // (4 bytes: Gemini opened on the phone, or not)
    case 'R':                                             // a reply's: 1 sent, 0 no such notification, 2 it takes no reply
        if (n < 8 || !open_req(&S->reply) || get32(m + 4) != S->key) return true;
        if (m[3] == 1) done(&S->reply); else fail(&S->reply, CP_ERR_REFUSED);
        return true;
    case 'V': {                                           // a clip's: 1 its words are sent, 0 not, 2 it has all of it,
        if (n < 8 || get32(m + 4) != S->key) return true; // 3 no words in it, 4 no key, 5 a part is missing, 6 no internet
        req_t *r = clip_req();
        if (!open_req(r)) return true;
        if (m[3] == 5 && S->clip && !S->again) { S->again = 1; S->clipAt = 0; S->seq = 0; r->state = CP_SENDING; return true; }
        clip_free();
        if (m[3] == 2) r->until = fig_now() + (S->key == CP_ASK ? ASK_S : VOICE_S);
        else if (m[3] == 1) { if (r == &S->reply) done(r); }
        else fail(r, m[3] == 3 ? CP_ERR_NO_SPEECH : m[3] == 4 ? CP_ERR_NO_KEY : m[3] == 6 ? CP_ERR_NO_NET : CP_ERR_REFUSED);
        return true;
    }
    case 'F':                                             // an SOS's (5 bytes; 4: find my phone): 1 it calls, 2 only the alarm,
        // 3 the alarm and its dial screen (an emergency number: Android leaves the last press to the user), 0 failed
        if (n != 5 || m[3] != 0x10) return false;
        if (!open_req(&S->sos)) return true;
        if (m[4] >= CP_SOS_CALLS && m[4] <= CP_SOS_DIALLED) { S->sosHow = (cp_sos_how_t)m[4]; done(&S->sos); }
        else fail(&S->sos, CP_ERR_REFUSED);
        return true;
    default: return false;
    }
}

// ----- each pass -----

static void timeout(req_t *r, double t)
{
    if (!open_req(r)) return;
    if (r->state == CP_WORKING && t > r->until) fail(r, CP_ERR_NO_ANSWER);
    else if (!cp_on()) fail(r, CP_ERR_OFFLINE);
}

void cp_step(void)
{
    if (!S && !link_now()) return;                        // no companion yet: nothing kept, nothing to do
    if (!st()) return;
    double t = fig_now();
    bool on = link_now();
    if (on) S->linkAt = t;
    uint8_t in[MSG];
    for (int n; (n = board_companion_recv(in, sizeof in)) > 0; ) cp_msg(in, n);
    bool here = cp_on();
    if (here != S->linked) {
        S->linked = here;
        S->m.version++;
        ESP_LOGI("companion", "%s", here ? "connected" : "gone");
        if (here) { S->heardOf = false; S->askedAt = 0; }
        else {                                           // what it said is no longer known
            S->txn = 0; S->noAccess = 0;
            memset(&S->m.now, 0, sizeof S->m.now);
            S->m.pos_s = S->m.dur_s = 0; S->m.volume = -1;
            S->queueAskedAt = 0; queue_state(CP_QUEUE_ASKING, 0);
        }
    }
    timeout(&S->reply, t); timeout(&S->ask, t); timeout(&S->dial, t);
    if (S->clip && !open_req(clip_req())) clip_free();
    if (open_req(&S->sos)) {                              // the phone may only be out of reach for a moment: kept trying
        if (t > S->sos.until) fail(&S->sos, here ? CP_ERR_NO_ANSWER : CP_ERR_OFFLINE);
        else if (t >= S->sosNext && on) sos_send(t);
    }
    if (here && S->queueAskedAt && t - S->queueAskedAt > MEDIA_AGAIN_S) {   // a queue that didn't come, or not all of it
        S->queueAskedAt = 0;
        if (S->queueTries++ < 2) { cp_send("R1M\x08\0", 5); S->queueAskedAt = t; }
        else queue_state(CP_QUEUE_UNSHARED, 0);
    }
    if (on && pump_tx()) pump_clip(t);
}
