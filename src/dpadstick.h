/* SPDX-License-Identifier: MIT */
/* D-pad as Stick (TortOS plorpos-0spp.21): on a pad with no stick, a hotkey
 * turns the d-pad into the left analog stick for the cores that steer with
 * one - the PSP's nub (PPSSPP), the Dreamcast's and the N64's sticks - and
 * back. While on, the game sees no d-pad, only the stick: full tilt in each
 * direction held, both axes on a diagonal. Off for every new game.
 *
 * No SDL, no port, no libretro.h: a test drives it directly. */
#ifndef DIATOM_DPADSTICK_H
#define DIATOM_DPADSTICK_H

#include <stdbool.h>
#include <stdint.h>

#define DPS_UP    1u
#define DPS_DOWN  2u
#define DPS_LEFT  4u
#define DPS_RIGHT 8u

void dps_reset(void);              /* a new game: off */
void dps_toggle(void);
bool dps_on(void);
void dps_dirs(unsigned dirs);      /* every frame: the d-pad held (DPS_*) */
/* The left stick's axis while on: x for axis 0, y for axis 1 (libretro's
 * ANALOG_X/Y: right and down positive), 0 when off or nothing held. */
int16_t dps_axis(unsigned axis);

#endif
