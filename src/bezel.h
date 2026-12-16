/* SPDX-License-Identifier: MIT */
#ifndef DIATOM_BEZEL_H
#define DIATOM_BEZEL_H
#include "diatom_port.h"
/* DTBZ1: "DTBZ", six little-endian u32 (canvas w/h, aperture x/y/w/h),
 * then canvas w*h BGRA8 straight-alpha pixels. Maximum canvas 1024x1024.
 * The launcher prepares this from its artwork format; the host knows no packs. */
/* Invalid replacements preserve the active layer. NULL/empty clears it. */
bool diatom_bezel_load(const char *path, int sw, int sh);
void diatom_bezel_clear(void);
bool diatom_bezel_aperture(diatom_rect *out);
#endif
