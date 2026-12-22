/* SPDX-License-Identifier: MIT */
/* port/android.c's half of the sound: see port/android_audio.c. */
#ifndef DIATOM_ANDROID_AUDIO_H
#define DIATOM_ANDROID_AUDIO_H

#include <stdbool.h>

/* What rate control is told, in frames at 48 kHz: it aims at half, sampled
 * just after a frame's 800 went in, so ~15 ms are left when the next arrive. */
#define ANDROID_AUDIO_RATE     48000
#define ANDROID_AUDIO_CAPACITY 3072

void android_audio_init(void);
void android_audio_pause(void);          /* a pause or a game's end: the streams rest */
void android_audio_game_begin(bool verbose);   /* counters to zero; verbose: each gap is logged */
void android_audio_game_end(void);       /* one summary line */

#endif
