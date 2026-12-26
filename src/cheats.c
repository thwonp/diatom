/* SPDX-License-Identifier: MIT */
/* Cheat codes, from the launcher's file to the core. See cheats.h. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cheats.h"
#include "pokes.h"

/* A launcher sends what a person switched on by hand; this only bounds a file
 * that is not one of its. */
#define MAX_CODES 4096

static char **g_code;
static int    g_n;
static int    g_pokes;   /* lines of the file that pokes.c took */
static bool   g_given;   /* the core holds codes of ours */
static bool   g_waiting; /* codes to give once the core has booted */

static void forget(void)
{
	for (int i = 0; i < g_n; i++) free(g_code[i]);
	free(g_code);
	g_code = NULL;
	g_n = g_pokes = 0;
	diatom_pokes_clear();
}

#define PPSSPP_FIRST 1000000u   /* past the end of any file */

static bool usable(const diatom_core *c)
{
	return c && c->game_loaded && c->cheat_reset && c->cheat_set;
}

/* PPSSPP boots over its first retro_runs, a big game over many. Until that is
 * done it does not know which game's file its codes go in, and runs them
 * against memory that is not there. It says so in one place: this is the state
 * size it answers with before it has a GPU. */
static bool booting(diatom_core *c)
{
	return diatom_options_get("ppsspp_cheats") &&
	       c->serialize_size() == (size_t)128 << 20;
}

void diatom_cheats_lift(diatom_core *c)
{
	g_waiting = false;
	if (!g_given || !usable(c)) return;
	c->cheat_reset();
	g_given = false;
}

void diatom_cheats_apply(diatom_core *c)
{
	if (!g_n || !usable(c)) return;
	if ((g_waiting = booting(c))) return;
	unsigned first = 0;
	/* PPSSPP runs no code until this option of its own is on. It is this
	 * game's, dropped with the rest of its options. It also miscounts the
	 * codes in its file: numbered from 0, each takes the place of the one
	 * before and only the last is left. A number past the end is added. */
	if (diatom_options_get("ppsspp_cheats")) {
		diatom_options_set("ppsspp_cheats", "enabled");
		first = PPSSPP_FIRST;
	}
	/* Reset first: a core may keep codes where a crash leaves them (PPSSPP's
	 * are a file). */
	c->cheat_reset();
	for (int i = 0; i < g_n; i++) c->cheat_set(first + (unsigned)i, true, g_code[i]);
	g_given = true;
}

void diatom_cheats_tick(diatom_core *c)
{
	if (g_waiting) diatom_cheats_apply(c);
	diatom_pokes_frame(c);
}

int diatom_cheats_load(diatom_core *c, const char *path)
{
	char *line = NULL;
	size_t cap = 0;
	ssize_t len;
	FILE *f = NULL;
	int rc = 0;

	diatom_cheats_lift(c);
	forget();
	if (path && *path && !(f = fopen(path, "re"))) {
		fprintf(stderr, "diatom: cheats: %s: %s\n", path, strerror(errno));
		rc = -1;
	}
	while (f && g_n < MAX_CODES && (len = getline(&line, &cap, f)) >= 0) {
		char **more;

		while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
		if (!len) continue;
		if (!strncmp(line, DIATOM_POKE, strlen(DIATOM_POKE))) {
			g_pokes += diatom_pokes_add(line);
			continue;
		}
		more = realloc(g_code, (size_t)(g_n + 1) * sizeof *g_code);
		if (!more) break;
		g_code = more;
		if (!(g_code[g_n] = strdup(line))) break;
		g_n++;
	}
	free(line);
	if (f) fclose(f);
	diatom_cheats_apply(c);
	if (g_n || g_pokes) fprintf(stderr, "diatom: cheats: %d codes on\n", g_n + g_pokes);
	return rc ? rc : g_n + g_pokes;
}

void diatom_cheats_emit(diatom_core *c)
{
	char failed[400] = "", stopped[400] = "";
	size_t f = 0, s = 0;

	for (int i = 0; g_given && c->cheat_failed && i < g_n && f < sizeof failed - 16; i++) {
		int why = c->cheat_failed((unsigned)i);

		if (why) f += (size_t)snprintf(failed + f, sizeof failed - f, "%s%d", f ? "," : "\tfailed=", i);
		if (why == 2) s += (size_t)snprintf(stopped + s, sizeof stopped - s, "%s%d", s ? "," : "\tstopped=", i);
	}
	diatom_proto_send("CHEATS\tcount=%d%s%s", g_n + g_pokes, failed, stopped);
}

void diatom_cheats_farewell(diatom_core *c)
{
	for (int i = 0; g_given && c->cheat_failed && i < g_n; i++)
		if (c->cheat_failed((unsigned)i) == 2) { diatom_cheats_emit(c); return; }
}

void diatom_cheats_drop(diatom_core *c)
{
	diatom_cheats_lift(c);
	forget();
}
