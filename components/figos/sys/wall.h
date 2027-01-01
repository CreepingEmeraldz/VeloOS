// The face's picture (Minimal's background), sent by the phone as a JPEG: kept in the store as it came, so it is there
// after a restart, and decoded when a face needs it. The pixels are given back a minute after they were last drawn.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FIG_WALL_MAX (15 * 1024)          // its JPEG: one transaction of the store
/// A new one (n 0: none any more). False: not a picture this can read, or no room for it; the old one stays.
/// It takes the frames of the one before with it.
bool fig__wall_set(const uint8_t *jpeg, int n);
/// Frame i (1…FIG_WALL_FRAMES, one after the other) of a picture that moves, FIG_WALL_SIDE px a side at most: they play
/// twice when the face wakes, then the picture rests. False: not a picture, no room, or one is missing before it.
#define FIG_WALL_FRAMES 12
#define FIG_WALL_SIDE 240
#define FIG_WALL_FRAME_MAX (7 * 1024)
#define FIG_WALL_FPS 8
bool fig__wall_frame(int i, const uint8_t *jpeg, int n);
/// The face woke: they play from the first.
void fig__wall_play(void);
/// Its pixels, or NULL: there is none (or no memory for it now). version changes with them.
const uint16_t *fig__wall(int *w, int *h, uint32_t *version);
bool fig__wall_has(void);
/// Each pass: what isn't drawn any more goes.
void fig__wall_step(void);
