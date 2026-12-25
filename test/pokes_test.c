/* SPDX-License-Identifier: MIT */
/* What an entry that writes memory does (TortOS plorpos-4k08.1), against
 * RetroArch's cheat_manager_apply_retro_cheats. The bytes around the game's
 * memory are watched. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pokes.h"

static uint8_t *ram;
static size_t   ram_n;
static int      asked, fails;

static void  *mem(unsigned id) { asked++; return id == RETRO_MEMORY_SYSTEM_RAM ? ram : NULL; }
static size_t mem_n(unsigned id) { return id == RETRO_MEMORY_SYSTEM_RAM ? ram_n : 0; }

static diatom_core core;

static void ck(bool ok, const char *what)
{
	printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
	fails += !ok;
}

/* One frame of `lines` over memory that starts as `before`; what it is after. */
static void one(const char *what, const char *lines, const char *before, const char *after)
{
	char copy[1024], got[256] = "", *l, *save;
	size_t i;

	uint8_t all[256];

	memset(all, 0xA5, sizeof all);
	ram = all + 64;
	ram_n = strlen(before) / 2;
	for (i = 0; i < ram_n; i++) { unsigned v; sscanf(before + i * 2, "%2x", &v); ram[i] = (uint8_t)v; }
	snprintf(copy, sizeof copy, "%s", lines);
	diatom_pokes_clear();
	for (l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) diatom_pokes_add(l);
	diatom_pokes_frame(&core);
	for (i = 0; i < ram_n; i++) sprintf(got + i * 2, "%02x", ram[i]);
	ck(!strcmp(got, after), what);
	if (strcmp(got, after)) printf("         got  %s\n         want %s\n", got, after);
	for (i = 0; i < sizeof all; i++)
		if ((i < 64 || i >= 64 + ram_n) && all[i] != 0xA5) ck(false, "nothing outside it");
	ram = NULL;
}

int main(void)
{
	core.game_loaded = true;
	core.get_memory_data = mem;
	core.get_memory_size = mem_n;

	/*                            type size big addr value count astep vstep mask */
	one("8 bits",                "@poke 1 3 0 1 255 1 1 0 0",         "00000000", "00ff0000");
	one("16 bits, little",       "@poke 1 4 0 1 4660 1 1 0 0",        "00000000", "00341200");
	one("16 bits, big",          "@poke 1 4 1 1 4660 1 1 0 0",        "00000000", "00123400");
	one("32 bits, little",       "@poke 1 5 0 0 305419896 1 1 0 0",   "00000000", "78563412");
	one("32 bits, big",          "@poke 1 5 1 0 305419896 1 1 0 0",   "00000000", "12345678");
	one("32 bits over the top",  "@poke 1 5 0 0 4294967295 1 1 0 0",  "00000000", "ffffffff");
	one("bits by their mask",    "@poke 1 0 0 0 255 1 1 0 4",         "00000000", "04000000");
	one("and cleared by it",     "@poke 1 2 0 0 0 1 1 0 240",         "ff000000", "0f000000");
	one("more",                  "@poke 2 4 0 0 1 1 1 0 0",           "ff000000", "00010000");
	one("less",                  "@poke 3 4 0 0 1 1 1 0 0",           "00010000", "ff000000");
	one("repeats step in items", "@poke 1 4 0 0 1 2 2 1 0",           "0000000000000000", "0100000002000000");
	one("and go round the end",  "@poke 1 3 0 3 7 2 1 1 0",           "00000000", "08000007");
	one("bits step to the next byte", "@poke 1 2 0 0 5 3 1 0 15",     "ffffffff", "05f5ffff");
	one("no repeats is no write","@poke 1 3 0 0 7 0 1 0 0",           "00000000", "00000000");
	one("disabled",              "@poke 0 3 0 0 7 1 1 0 0",           "00000000", "00000000");

	one("if equal",       "@poke 4 3 0 0 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0", "01000000", "01090000");
	one("not equal: only the next is left out",
	    "@poke 4 3 0 0 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0\n@poke 1 3 0 2 9 1 1 0 0", "00000000", "00000900");
	one("if not equal",   "@poke 5 3 0 0 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0", "02000000", "02090000");
	one("6: the value is under it", "@poke 6 3 0 0 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0", "02000000", "02090000");
	one("7: the value is over it",  "@poke 7 3 0 0 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0", "02000000", "02000000");
	one("out of reach does not hold", "@poke 5 3 0 99 1 1 1 0 0\n@poke 1 3 0 1 9 1 1 0 0", "00000000", "00000000");
	one("at the end it goes nowhere", "@poke 4 3 0 0 1 1 1 0 0", "00000000", "00000000");

	one("the last whole item",   "@poke 1 5 0 4 4294967295 1 1 0 0", "0000000000000000", "00000000ffffffff");
	one("one that hangs over",   "@poke 1 5 0 5 4294967295 1 1 0 0", "0000000000000000", "0000000000000000");
	one("past the end",          "@poke 1 3 0 8 255 1 1 0 0\n@poke 1 3 0 4294967295 255 1 1 0 0\n@poke 1 5 0 4294967294 255 1 1 0 0",
	    "0000000000000000", "0000000000000000");
	one("a repeat stops where one hangs over", "@poke 1 4 0 1 65534 9 1 0 0", "0000000000", "fefffeffff");

	diatom_pokes_clear();
	ck(!diatom_pokes_add("@poke 8 3 0 0 1 1 1 0 0") && !diatom_pokes_add("@poke 1 6 0 0 1 1 1 0 0") &&
	   !diatom_pokes_add("@poke 1 3 0 0 1 1 1 0") && !diatom_pokes_add("@poke 1 3 0 0 1 1 1 0 0 0") &&
	   !diatom_pokes_add("@poke x"), "a line that is not one is refused");
	ck(!diatom_pokes_add("@poke 1 3 0 0 1 4294967295 1 0 0") && !diatom_pokes_add("@poke 1 0 0 0 1 2 4294967295 0 1"),
	   "and one that would take the frame");
	diatom_pokes_clear();
	asked = 0;
	diatom_pokes_frame(&core);
	ck(!asked, "with none on the core is not asked");
	diatom_pokes_add("@poke 1 3 0 0 1 1 1 0 0");
	diatom_pokes_frame(&core);
	ck(asked == 1, "a core with no memory to show is left alone");

	{
		uint8_t *a = calloc(1, 3), *b = calloc(1, 4), *rom = calloc(1, 4);
		struct retro_memory_descriptor d[4];
		struct retro_memory_map m = { d, 4 };

		memset(d, 0, sizeof d);
		d[0].ptr = rom;                                       d[0].len = 4;
		d[1].ptr = a;    d[1].flags = RETRO_MEMDESC_SYSTEM_RAM; d[1].len = 3;
		d[2].ptr = NULL; d[2].flags = RETRO_MEMDESC_SYSTEM_RAM; d[2].len = 9;
		d[3].ptr = b;    d[3].flags = RETRO_MEMDESC_SYSTEM_RAM; d[3].len = 3; d[3].offset = 1;
		diatom_pokes_note_map(&m);
		diatom_pokes_clear();
		diatom_pokes_add("@poke 1 3 0 2 1 2 1 1 0");
		diatom_pokes_add("@poke 1 4 0 2 65535 1 1 0 0");
		diatom_pokes_add("@poke 1 3 0 5 9 1 1 0 0");
		diatom_pokes_add("@poke 1 3 0 6 9 1 1 0 0");
		diatom_pokes_frame(&core);
		ck(!memcmp(a, "\0\0\1", 3) && !memcmp(b, "\0\2\0\11", 4) && !memcmp(rom, "\0\0\0\0", 4),
		   "a map's system RAM counts through, an item over the seam is none");
		free(a); free(b); free(rom);
		diatom_pokes_reset();
		diatom_pokes_frame(&core);
		ck(true, "a new game forgets the old one's map");
	}
	{
		uint8_t four[4] = { 0 };
		int i, n = 0;

		diatom_pokes_clear();
		ram = four; ram_n = 4;
		for (i = 0; i < 16; i++) n += diatom_pokes_add("@poke 1 3 0 0 7 65536 0 0 0");
		ck(n == 16 && diatom_pokes_add("@poke 4 3 0 1 1 1 1 0 0") && !diatom_pokes_add("@poke 1 3 0 2 5 1 1 0 0"),
		   "2^20 writes a frame fit, one more does not; a condition writes nothing");
		diatom_pokes_clear();
		for (i = 0; i < 15; i++) diatom_pokes_add("@poke 1 3 0 0 7 65536 0 0 0");
		diatom_pokes_add("@poke 4 3 0 1 1 1 1 0 0");       /* does not hold */
		diatom_pokes_add("@poke 1 3 0 2 5 65537 0 0 0");   /* too many: its own, and left out */
		diatom_pokes_add("@poke 1 3 0 3 9 1 1 0 0");       /* another cheat's */
		diatom_pokes_frame(&core);
		ck(four[0] == 7 && !four[2] && four[3] == 9, "a condition before one left out does not decide about the next");
		ram = NULL;
	}
	diatom_pokes_clear();
	printf(fails ? "\n%d FAILED\n" : "\nok: pokes\n", fails);
	return fails != 0;
}
