// A recording as the phone gets it (docs/r1-extensions.md R1V): 8 kHz IMA ADPCM, 4 KB a second, made while it records and
// kept in blocks of one second. 30 s of 16 kHz samples in one piece are 960 KB, which a watch with a few apps open
// hasn't got: Gemini said "Not enough memory" and Notes that the mic didn't start.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VC_BLOCK 4096
#define VC_BLOCKS 30                     // a clip, at most: 30 s
typedef struct voice_clip {
    uint8_t *block[VC_BLOCKS];
    size_t bytes;                        // whole ones
    int pred, idx, half;                 // the coder; half: the low nibble waiting for the high one (-1: none)
    int16_t before, even;                // the last samples of 16 kHz, for the halving
    bool odd, any, full;                 // full: 30 s, or no memory for more: what there is stays good
    uint8_t gain;                        // made louder by this (the watch's mic is quiet; 1 as it comes)
    uint16_t hist[97];                   // its 20 ms frames by loudness, 0…−96 dBFS
    float sum;
    int inFrame;
    uint32_t samples;
} voice_clip_t;

/// NULL: not even one block is free.
voice_clip_t *vc_new(int gain);
/// 16 kHz mono samples. False once it is full.
bool vc_add(voice_clip_t *c, const int16_t *pcm, size_t n);
void vc_read(const voice_clip_t *c, size_t at, uint8_t *to, size_t n);
/// Somebody speaks in it: 200 ms or more well over the clip's own floor.
bool vc_speech(const voice_clip_t *c);
float vc_seconds(const voice_clip_t *c);
void vc_free(voice_clip_t *c);
