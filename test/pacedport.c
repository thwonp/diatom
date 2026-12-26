/* SPDX-License-Identifier: MIT */
/* The desktop port as a paced one whose present does not wait for the panel, for test/lateframes.py: what the H700's port
 * says while a core draws in its GL window. */
#include "diatom_port.h"

double   diatom_port_refresh_hz(void)    { return 59.57; }
bool     diatom_port_pace(bool want)     { return want; }
bool     diatom_port_present_waits(void) { return false; }
bool     diatom_port_present_waited(void) { return false; }
uint64_t diatom_port_blit_us(void)       { return 1000; }
