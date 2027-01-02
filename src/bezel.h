/* SPDX-License-Identifier: MIT */
#ifndef DIATOM_BEZEL_H
#define DIATOM_BEZEL_H
#include "diatom_port.h"

/* The picture in the black bars, ADR-0055. `dir` holds a system's art: side.bez
 * and under.bez, loose strips, and art.bez, a frame, any of them; NULL or empty is none. */
void diatom_bezel_dir(const char *dir);

/* Give the port the art for where this picture leaves bars, fitted round it, or
 * none: when there is no art, or no bar. An empty `pic` is none too. Does nothing
 * when neither this nor the folder changed. True when there is art now. */
bool diatom_bezel_pick(int sw, int sh, diatom_rect pic);
#endif
