/* SPDX-License-Identifier: MIT */
/* The desktop port as one locked to its panel but without DIATOM_PORT_FRAMESKIP, as Android's is, for test/lateframes.py. */
#include "diatom_port.h"

bool   diatom_port_vsync_lock(bool want) { return want; }
double diatom_port_panel_hz(void)        { return 59.7275; }
