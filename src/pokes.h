/* SPDX-License-Identifier: MIT */
#ifndef DIATOM_POKES_H
#define DIATOM_POKES_H

#include "diatom.h"

/* Cheats that write the game's memory (TortOS plorpos-4k08.1): RetroArch's
 * "handler 1" entries, for cores that take no codes. They come in the same
 * file as the codes, one a line (cheats.c hands them over):
 *
 *     @poke <type> <size> <big endian> <address> <value> <count> <address step> <value step> <mask>
 *
 * Nine decimal numbers with RetroArch's meanings: cheat_type, memory_search_size,
 * big_endian, address, value, repeat_count, repeat_add_to_address,
 * repeat_add_to_value, address_bit_position.
 *
 * With no such line nothing is asked of the core and no memory is touched. */
#define DIATOM_POKE "@poke "

/* False: not a line this can do, and it is left out. */
bool diatom_pokes_add(const char *line);
void diatom_pokes_clear(void);

/* Once a frame, after the core's. */
void diatom_pokes_frame(diatom_core *c);

/* The memory map a core declares (SET_MEMORY_MAPS). Forgotten before each load,
 * with the memory it points into. */
void diatom_pokes_note_map(const void *mmap);
void diatom_pokes_reset(void);

#endif
