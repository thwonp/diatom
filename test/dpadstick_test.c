/* SPDX-License-Identifier: MIT */
/* D-pad as Stick (dpadstick.h): off by default, the d-pad's directions as
 * full tilt while on, nothing once off or after a new game. */
#include <stdio.h>
#include "dpadstick.h"

static int fails;
#define CK(c, m) do { if (!(c)) { printf("  FAIL: %s\n", m); fails++; } } while (0)

int main(void)
{
	dps_reset();
	dps_dirs(DPS_RIGHT);
	CK(!dps_on() && dps_axis(0) == 0, "off: the d-pad moves no stick");
	dps_toggle();
	dps_dirs(DPS_RIGHT);
	CK(dps_on() && dps_axis(0) == 32767 && dps_axis(1) == 0, "right: x full, y centred");
	dps_dirs(DPS_UP | DPS_LEFT);
	CK(dps_axis(0) == -32767 && dps_axis(1) == -32767, "up-left: both axes, up negative");
	dps_dirs(DPS_DOWN);
	CK(dps_axis(1) == 32767, "down positive");
	dps_dirs(DPS_LEFT | DPS_RIGHT);
	CK(dps_axis(0) == 0, "left and right cancel");
	CK(dps_axis(2) == 0, "no third axis");
	dps_toggle();
	CK(!dps_on() && dps_axis(1) == 0, "toggled off: centred at once");
	dps_toggle();
	dps_dirs(DPS_DOWN);
	dps_reset();
	CK(!dps_on() && dps_axis(1) == 0, "a new game: off");
	if (fails) { printf("%d check(s) failed\n", fails); return 1; }
	printf("ok: d-pad as stick\n");
	return 0;
}
