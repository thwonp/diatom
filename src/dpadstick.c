/* SPDX-License-Identifier: MIT */
/* See dpadstick.h. */
#include "dpadstick.h"

#define FULL 32767

static bool     g_on;
static unsigned g_dirs;

void dps_reset(void) { g_on = false; g_dirs = 0; }
void dps_toggle(void) { g_on = !g_on; g_dirs = 0; }
bool dps_on(void) { return g_on; }
void dps_dirs(unsigned dirs) { g_dirs = g_on ? dirs : 0; }

int16_t dps_axis(unsigned axis)
{
	unsigned lo = axis ? DPS_UP : DPS_LEFT, hi = axis ? DPS_DOWN : DPS_RIGHT;

	if (!g_on || axis > 1) return 0;
	return (int16_t)(((g_dirs & hi) ? FULL : 0) - ((g_dirs & lo) ? FULL : 0));
}
