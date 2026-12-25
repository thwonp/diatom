/* SPDX-License-Identifier: MIT */
/* Cheats that write the game's memory. See pokes.h.
 *
 * What an entry means is what RetroArch's cheat_manager_apply_retro_cheats
 * does with it: files are made there, against its idea of an address. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pokes.h"

#define MAX_POKES   4096
#define MAX_REGIONS 32
/* Items written a frame by all entries together. It only keeps a broken file
 * from spending the frame. */
#define MAX_WRITES  (1u << 20)

enum { NOTHING, SET, INCREASE, DECREASE, IF_EQUAL, IF_NOT_EQUAL, IF_LESS, IF_GREATER };

typedef struct {
	unsigned type, size, big, address, value, count, address_step, value_step, mask;
} poke;

typedef struct { uint8_t *p; size_t n; } region;

static poke  *g_poke;
static int    g_n, g_cap;
static unsigned g_writes;
static region g_map[MAX_REGIONS];   /* what the core declared */
static int    g_nmap;

bool diatom_pokes_add(const char *line)
{
	poke p;
	bool fits;
	char end;

	if (g_n == MAX_POKES ||
	    sscanf(line, DIATOM_POKE "%u %u %u %u %u %u %u %u %u %c", &p.type, &p.size, &p.big, &p.address,
	           &p.value, &p.count, &p.address_step, &p.value_step, &p.mask, &end) != 9 ||
	    p.type > IF_GREATER || p.size > 5 ||
	    /* A step of bits is walked. */
	    (p.size < 3 && p.count && p.address_step > MAX_WRITES / p.count)) return false;
	if (p.type >= IF_EQUAL) p.count = 0;   /* writes nothing */
	/* One too many keeps its place, or the condition before it would decide
	 * about the entry after it. */
	if (!(fits = p.count <= MAX_WRITES - g_writes)) p = (poke){ .type = NOTHING };
	if (g_n == g_cap) {
		int cap = g_cap ? g_cap * 2 : 16;
		poke *more = realloc(g_poke, (size_t)cap * sizeof *more);

		if (!more) return false;
		g_poke = more;
		g_cap = cap;
	}
	g_writes += p.count;
	g_poke[g_n++] = p;
	return fits;
}

void diatom_pokes_clear(void)
{
	free(g_poke);
	g_poke = NULL;
	g_n = g_cap = 0;
	g_writes = 0;
}

void diatom_pokes_reset(void) { g_nmap = 0; }

void diatom_pokes_note_map(const void *mmap)
{
	const struct retro_memory_map *m = mmap;
	unsigned i;

	g_nmap = 0;
	for (i = 0; m && m->descriptors && i < m->num_descriptors && g_nmap < MAX_REGIONS; i++) {
		const struct retro_memory_descriptor *d = &m->descriptors[i];

		if (!(d->flags & RETRO_MEMDESC_SYSTEM_RAM) || !d->ptr || !d->len) continue;
		g_map[g_nmap].p = (uint8_t *)d->ptr + d->offset;
		g_map[g_nmap++].n = d->len;
	}
}

/* An address counts through the regions as if they were one. An item lies in
 * one of them whole, or is nowhere. */
static uint8_t *at(const region *r, int n, size_t address, unsigned bytes)
{
	for (int i = 0; i < n; address -= r[i++].n)
		if (address < r[i].n) return bytes <= r[i].n - address ? r[i].p + address : NULL;
	return NULL;
}

static unsigned get(const uint8_t *p, unsigned bytes, bool big)
{
	unsigned v = 0;

	for (unsigned i = 0; i < bytes; i++) v |= (unsigned)p[big ? bytes - 1 - i : i] << (8 * i);
	return v;
}

/* Only what differs is written: Flycast write-protects pages that hold
 * translated code, and each write there costs a fault and the translation. */
static void set(uint8_t *p, unsigned bytes, bool big, unsigned v)
{
	for (unsigned i = 0; i < bytes; i++) {
		uint8_t *b = &p[big ? bytes - 1 - i : i], w = (uint8_t)(v >> (8 * i));

		if (*b != w) *b = w;
	}
}

static void write_all(const poke *p, unsigned v, unsigned bytes, const region *r, int n, size_t total)
{
	static const unsigned limit[] = { 1, 3, 15, 0xFF, 0xFFFF, 0xFFFFFFFF };
	const unsigned bits = p->size < 3 ? 1u << p->size : 8;
	unsigned mask = p->mask & 0xFF;
	size_t address = p->address;

	for (unsigned i = 0; i < p->count; i++) {
		uint8_t *b = at(r, n, address, bytes);

		if (!b) return;
		if (bits < 8) set(b, 1, false, (*b & ~mask) | (v & mask));
		else set(b, bytes, p->big, v);
		v = (v + p->value_step) % limit[p->size];
		if (bits < 8) {
			/* The next bits up, then the next byte's lowest. */
			for (unsigned s = 0; s < p->address_step; s++)
				if (!(mask = (mask << bits) & 0xFF)) { mask = limit[p->size]; address++; }
		} else address += (size_t)p->address_step * bytes;
		address %= total;
	}
}

void diatom_pokes_frame(diatom_core *c)
{
	region one, *r = g_map;
	int n = g_nmap;
	size_t total = 0;
	bool skip = false;

	if (!g_n || !c || !c->game_loaded) return;
	if (!n) {
		/* Asked each frame: PPSSPP has none until it has booted, and a core
		 * may move it. */
		if (!c->get_memory_data || !c->get_memory_size) return;
		one.p = c->get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
		one.n = one.p ? c->get_memory_size(RETRO_MEMORY_SYSTEM_RAM) : 0;
		if (!one.n) return;
		r = &one;
		n = 1;
	}
	for (int i = 0; i < n; i++) total += r[i].n;

	for (int i = 0; i < g_n; i++) {
		const poke *p = &g_poke[i];
		const unsigned bytes = p->size < 4 ? 1 : p->size == 4 ? 2 : 4;
		const uint8_t *b;
		unsigned now;

		if (skip) { skip = false; continue; }
		if (!(b = at(r, n, p->address, bytes))) {
			skip = p->type >= IF_EQUAL;   /* what cannot be read does not hold */
			continue;
		}
		now = get(b, bytes, p->big);
		switch (p->type) {
		case SET:          write_all(p, p->value, bytes, r, n, total); break;
		case INCREASE:     write_all(p, now + p->value, bytes, r, n, total); break;
		case DECREASE:     write_all(p, now - p->value, bytes, r, n, total); break;
		case IF_EQUAL:     skip = now != p->value; break;
		case IF_NOT_EQUAL: skip = now == p->value; break;
		case IF_LESS:      skip = !(p->value < now); break;
		case IF_GREATER:   skip = !(p->value > now); break;
		}
	}
}
