/* SPDX-License-Identifier: MIT */
#ifndef DIATOM_CHEATS_H
#define DIATOM_CHEATS_H

#include "diatom.h"

/* Cheat codes for the running game (TortOS plorpos-4a6l). The launcher owns
 * the .cht file, which cheats are on and what each core can read; what reaches
 * here is a file of codes, one retro_cheat_set each, all of them on. As with an
 * achievement set (ADR-0026) it is a path, because a code can be longer than a
 * protocol line.
 *
 * With no code to give and none given, the core is never called. */

/* Replaces the list with the one at `path` and gives it to the core; NULL or
 * "" empties it. Returns how many codes are on, -1 if the file will not read
 * (none are on then). */
int diatom_cheats_load(diatom_core *c, const char *path);

/* CHEATS count=<n> [failed=<i>,... [stopped=<i>,...]]: how many are on, and which
 * of the codes the core turned off over an error in them, counted from 0 in the
 * file's order; `stopped` are those of them that ran for too long.
 * Only a core that has retro_cheat_failed can say (our fake-08, whose codes are
 * lines of Lua). */
void diatom_cheats_emit(diatom_core *c);

/* As the game ends, before diatom_core_stop: the same line, unasked, if a code
 * was stopped, so that the launcher does not start the next session with it. */
void diatom_cheats_farewell(diatom_core *c);

/* Around a state load, a reset and a disc change: the codes are taken back
 * before (some cores put the bytes a code replaced back into memory, which must
 * be the old memory) and given again after. */
void diatom_cheats_lift(diatom_core *c);
void diatom_cheats_apply(diatom_core *c);

/* Once a frame: a core that was still booting gets its codes when it is up,
 * and what writes memory itself does (pokes.h). */
void diatom_cheats_tick(diatom_core *c);

/* The game is ending: nothing stays in a core that outlives it (ADR-0006).
 * Before retro_unload_game. */
void diatom_cheats_drop(diatom_core *c);

#endif
