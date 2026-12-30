// What the Media app's screens lend the Music app (music.c): what plays and its queue, in the Music app's name.
#pragma once
#include "../../components/figos/core/companion.h"
#include "media.h"

extern const fig_screen_t MUSIC_NOW, MUSIC_QUEUE;
/// The page that says why there is nothing to control.
void media_why_not(const fig_xf_t *f, float a, cp_media_state_t s);
