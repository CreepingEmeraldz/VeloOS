// The paired phone's IDK Companion, over the board's link (board_phone_rpc and board_companion_link; its messages are
// docs/r1-extensions.md's "R1…"). One file serves every board and the simulator: what is sent waits its turn (the
// link takes a few messages at a time), what the phone says is kept with when it said it, and each request ends in an
// answer or in "no answer": nothing here reports a send as done because it was queued. All of it on the frame loop.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board.h"

typedef struct { char title[48], artist[40]; } cp_item_t;        // an item of the queue
typedef struct { char name[36], number[24]; } cp_contact_t;

/// The companion answers now (its link has a host listening).
bool cp_on(void);
/// Every pass of the frame loop, and of a board's own poll while the frame loop waits: what waits is sent, what got no
/// answer ends.
void cp_step(void);
/// One of the phone's messages ("R1…"). False: not the companion service's (an app's RPC: fig__wasm_phone).
bool cp_msg(const void *msg, int n);
/// Something waits to be sent: the board polls its link often.
bool cp_sending(void);
/// The user waits for the phone (a clip on its way, an answer, an SOS): the screen stays on.
bool cp_waiting(void);
/// A message to the phone, sent now or as soon as the link takes it. FIG_OK, FIG_ERR_OFFLINE, FIG_ERR_BUSY (too many
/// already wait).
int cp_send(const void *msg, int n);

/// Where a request stands.
typedef enum { CP_IDLE, CP_SENDING, CP_WORKING /* the phone has it */, CP_DONE, CP_FAILED } cp_state_t;
/// Why it failed.
typedef enum { CP_OK, CP_ERR_OFFLINE, CP_ERR_NO_ANSWER, CP_ERR_REFUSED /* the phone couldn't */, CP_ERR_NO_SPEECH,
               CP_ERR_NO_KEY /* no Gemini key in the companion */, CP_ERR_NO_NET, CP_ERR_PERMISSION, CP_ERR_MEMORY } cp_err_t;
/// The error in the user's words: a title and what to do about it.
const char *cp_err_title(cp_err_t e);
const char *cp_err_text(cp_err_t e);

// ----- a reply to a notification: text (R1R) or a voice clip (R1V). One at a time. -----
/// The notification note_key is: its title and words (their beginnings go with the reply, the phone finds it by them).
void cp_reply_about(uint32_t note_key, const char *title, const char *text);
int cp_reply_text(uint32_t note_key, const char *utf8);
/// pcm: 16 kHz mono; made 8 kHz IMA ADPCM here and sent in the background. note_key CP_ASK: a question for Gemini.
int cp_reply_voice(uint32_t note_key, const int16_t *pcm, size_t n);
/// progress: how much of a clip has gone, 0…1.
cp_state_t cp_reply_state(cp_err_t *err, float *progress);
/// Dropped (the screen went): nothing more is sent.
void cp_reply_cancel(void);

// ----- Gemini: a spoken question (cp_reply_voice(CP_ASK, …)) answered here, or opened on the phone -----
#define CP_ASK 0xFFFFFFFFu
#define CP_ANSWER_MAX 2048
typedef struct {
    cp_state_t state;                    // CP_WORKING: sent, being answered; CP_DONE: the whole answer is here
    cp_err_t err;
    float progress;                      // of the clip, while CP_SENDING
    uint32_t version;                    // changes with the words
    const char *heard, *answer;          // UTF-8, "" until they come
} cp_ask_t;
void cp_ask(cp_ask_t *out);
void cp_ask_cancel(void);
/// Gemini on the phone itself.
int cp_open_assistant(void);

// ----- the player (R1M) -----
#define CP_QUEUE_MAX 8
typedef enum {
    CP_MEDIA_OFFLINE,                    // the companion isn't connected
    CP_MEDIA_ASKING,                     // connected, its word on the way
    CP_MEDIA_NONE,                       // nothing plays
    CP_MEDIA_NO_ACCESS,                  // the companion may not see the players (notification access is off)
    CP_MEDIA_ON,
} cp_media_state_t;
typedef enum { CP_QUEUE_ASKING, CP_QUEUE_ON, CP_QUEUE_EMPTY, CP_QUEUE_UNSHARED /* the player doesn't share one */ } cp_queue_state_t;
typedef struct {
    cp_media_state_t state;
    fig_media_t now;
    int pos_s, dur_s;                    // where it is now, how long it is (0: not given)
    int volume;                          // 0…100 (−1: not given)
    cp_queue_state_t queue;
    int queue_n;
    uint32_t version;                    // changes with anything above but pos_s
} cp_media_t;
void cp_media(cp_media_t *out);
bool cp_media_item(int i, cp_item_t *out);
/// cmd: fig_media_cmd_t, or play item arg of the queue, or send all of it again. FIG_OK: on its way.
enum { CP_MEDIA_PLAY_ITEM = 7, CP_MEDIA_REFRESH = 8 };
int cp_media_cmd(int cmd, int arg);

// ----- calls (R1D) -----
#define CP_FAVS_MAX 12
/// Rings the number from the phone. cp_dial_state: CP_DONE: it dials; CP_ERR_PERMISSION: it may not, and shows it instead.
int cp_dial(const char *number);
cp_state_t cp_dial_state(cp_err_t *err);
int cp_favs(cp_contact_t *out, int max_n);
uint32_t cp_favs_version(void);
int cp_favs_ask(void);

// ----- SOS (R1F): sent until the phone answers -----
enum { CP_SOS_FALL = 0x10, CP_SOS_ASKED = 0x11 };
int cp_sos(uint8_t kind);
/// CP_DONE: *how the phone helps. It calls; only its alarm rings (no number, or calls off); or the alarm rings and its
/// dial screen has the number (a public emergency number: Android has the user press Call).
typedef enum { CP_SOS_CALLS = 1, CP_SOS_ALARM = 2, CP_SOS_DIALLED = 3 } cp_sos_how_t;
cp_state_t cp_sos_state(cp_err_t *err, cp_sos_how_t *how);
void cp_sos_end(void);
