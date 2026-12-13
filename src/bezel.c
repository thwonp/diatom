/* SPDX-License-Identifier: MIT */
#include "bezel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static diatom_rect aperture;
static bool active;
static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
void diatom_bezel_clear(void)
{
	diatom_port_backdrop(NULL, 0, 0);
	active = false;
	aperture = (diatom_rect){0, 0, 0, 0};
}
bool diatom_bezel_aperture(diatom_rect *out)
{
	if (!active) return false;
	*out = aperture;
	return true;
}
bool diatom_bezel_load(const char *path, int sw, int sh)
{
	uint8_t hdr[28], *next = NULL;
	uint32_t v[6];
	FILE *f;
	size_t n;
	bool ok = false;
	/* Validate before replacing a live layer. Session boundaries explicitly
	 * clear it, so an invalid initial load still falls back to plain video. */
	if (!path || !*path) { diatom_bezel_clear(); return true; }
	f = fopen(path, "rb");
	if (!f) return false;
	if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr || memcmp(hdr, "DTBZ", 4)) goto done;
	for (int i = 0; i < 6; i++) v[i] = le32(hdr + 4 + i * 4);
	if (!v[0] || !v[1] || v[0] > 1024 || v[1] > 1024 ||
	    (int)v[0] != sw || (int)v[1] != sh || !v[4] || !v[5] ||
	    v[2] >= v[0] || v[3] >= v[1] || v[4] > v[0] - v[2] || v[5] > v[1] - v[3]) goto done;
	n = (size_t)v[0] * v[1] * 4;
	next = malloc(n);
	if (!next || fread(next, 1, n, f) != n || fgetc(f) != EOF || ferror(f)) goto done;
	/* Decorations cannot act as a second screen filter. The entire aperture
	 * must stay transparent, even for manually supplied prepared packs. */
	for (uint32_t y = v[3]; y < v[3] + v[5]; y++)
		for (uint32_t x = v[2]; x < v[2] + v[4]; x++)
			if (next[((size_t)y * v[0] + x) * 4 + 3]) goto done;
	if (!diatom_port_backdrop(next, (int)v[0], (int)v[1])) goto done;
	/* The port has copied/uploaded the pixels. Keep only geometry here. */
	active = true;
	aperture = (diatom_rect){(int)v[2], (int)v[3], (int)v[4], (int)v[5]};
	ok = true;
done:
	free(next);
	fclose(f);
	return ok;
}
