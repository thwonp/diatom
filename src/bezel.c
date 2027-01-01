/* SPDX-License-Identifier: MIT */
/* Bezels (ADR-0055): picks the art for where the bars are and scales it so that its
 * window lands on the picture. Once per picture rect; the port keeps the result. */
#include "bezel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ART_MAX 2048

typedef struct {
	char        path[1100];
	int         w, h;
	diatom_rect win;      /* where the picture goes; empty = behind all of it */
	uint32_t   *px;
} art;

static char        g_dir[1024];
static art         g_art;            /* kept, so a new rect only fits it again */
static uint32_t   *g_px;             /* what the port holds */
static int         g_sw, g_sh;       /* what g_px was made for */
static diatom_rect g_pic;

/* All u32, little-endian, as every port is: "BEZ2", width, height, the window's x, y,
 * w, h, then runs of (length - 1) << 24 | 0xRRGGBB that fill width * height exactly.
 * This reads up to the runs: NULL if missing or bad, else the file is the caller's. */
static FILE *head(art *a, const char *path)
{
	uint32_t h[7];
	FILE *f = fopen(path, "rb");

	memset(a, 0, sizeof *a);
	if (!f) return NULL;
	if (fread(h, 4, 7, f) != 7 || memcmp(h, "BEZ2", 4)
	    || h[1] - 1 >= ART_MAX || h[2] - 1 >= ART_MAX
	    || h[3] > h[1] || h[5] > h[1] - h[3] || h[4] > h[2] || h[6] > h[2] - h[4]) {
		fclose(f);
		return NULL;
	}
	snprintf(a->path, sizeof a->path, "%s", path);
	a->w = (int)h[1];
	a->h = (int)h[2];
	a->win = (diatom_rect){ (int)h[3], (int)h[4], (int)h[5], (int)h[6] };
	return f;
}

/* `path` into g_art, unless it is what is there. */
static bool load(const char *path)
{
	uint32_t buf[1024];
	size_t n, i, at = 0, total;
	bool ok;
	art a;
	FILE *f;

	if (g_art.px && !strcmp(path, g_art.path)) return true;
	f = head(&a, path);
	if (!f) return false;
	free(g_art.px);
	g_art.px = NULL;
	total = (size_t)a.w * (size_t)a.h;
	ok = (a.px = malloc(total * sizeof *a.px)) != NULL;
	while (ok && (n = fread(buf, 1, sizeof buf, f)) > 0) {
		if (n % 4) ok = false;
		for (i = 0; ok && i < n / 4; i++) {
			size_t run = (buf[i] >> 24) + 1;

			if (run > total - at) { ok = false; break; }
			while (run--) a.px[at++] = buf[i];
		}
	}
	if (ferror(f) || at != total) ok = false;
	fclose(f);
	if (ok) g_art = a;
	else    free(a.px);
	return ok;
}

/* One axis: the art's pixels under each of the panel's, with weights that add up to
 * ONE. A box as wide as the scale, never under a pixel: area when shrinking, bilinear
 * when growing. */
#define ONE 4096
#define HALF (1u << 23)      /* of ONE * ONE, both axes' */
typedef struct { int from, n; const uint16_t *w; } tap;   /* n 0: beyond the art */

/* The window `win`..+`wn` of `art` pixels lands on `pic`..+`pn` of `out`. A pixel beside
 * the picture takes nothing from inside the window, which is black. */
static tap *taps(int out, int pic, int pn, int art, int win, int wn)
{
	const double s = (double)wn / pn, half = (s > 1 ? s : 1) / 2;
	/* Each pixel's box covers at most 2 * half + 2 of the art's. */
	tap *t = malloc((size_t)out * (sizeof *t + (size_t)(2 * half + 3) * sizeof(uint16_t)));
	uint16_t *w = (uint16_t *)(t + out);
	int i, k;

	if (!t) return NULL;
	for (i = 0; i < out; i++) {
		const double c = win + (i + 0.5 - pic) * s;
		const int lo = i < pic ? 0 : i < pic + pn ? win : win + wn;
		const int hi = i < pic ? win : i < pic + pn ? win + wn : art;
		const double a = fmax(c - half, lo), b = fmin(c + half, hi);
		int sum = 0;

		t[i] = (tap){ 0, 0, w };
		if (c < lo || c >= hi || b <= a) continue;
		t[i].from = (int)a;
		t[i].n = (int)ceil(b) - t[i].from;
		for (k = 1; k <= t[i].n; k++) {
			int upto = (int)((fmin(t[i].from + k, b) - a) / (b - a) * ONE + 0.5);

			*w++ = (uint16_t)(upto - sum);
			sum = upto;
		}
	}
	return t;
}

/* Row `s` of the art at the panel's width, columns x0 up to x1. */
static void across(uint32_t *d, const uint32_t *s, const tap *t, int x0, int x1)
{
	int x, k;

	for (x = x0; x < x1; x++) {
		uint32_t r = 0, g = 0, b = 0;

		for (k = 0; k < t[x].n; k++) {
			const uint32_t p = s[t[x].from + k], w = t[x].w[k];

			r += (p >> 16 & 0xff) * w;
			g += (p >> 8 & 0xff) * w;
			b += (p & 0xff) * w;
		}
		d[x * 3] = r; d[x * 3 + 1] = g; d[x * 3 + 2] = b;
	}
}

/* `a` over the whole panel, black where the picture goes. NULL: no memory. */
static uint32_t *fit(const art *a, int sw, int sh, diatom_rect pic)
{
	const bool all = a->win.w == 0 || a->win.h == 0;
	const diatom_rect to = all ? (diatom_rect){ 0, 0, sw, sh } : pic;
	const diatom_rect win = all ? (diatom_rect){ 0, 0, a->w, a->h } : a->win;
	const int left = pic.x > 0 ? pic.x : 0, right = pic.x + pic.w < sw ? pic.x + pic.w : sw;
	const size_t row = (size_t)sw * 3;
	tap *tx = taps(sw, to.x, to.w, a->w, win.x, win.w);
	tap *ty = taps(sh, to.y, to.h, a->h, win.y, win.h);
	uint32_t *out = malloc((size_t)sw * (size_t)sh * sizeof *out);
	uint32_t *sum = malloc(3 * row * sizeof *sum);
	int have[2] = { -1, -1 };    /* art rows already at the panel's width, behind `sum`: */
	bool full[2] = { false, false };     /* the next line needs the last one or two again */
	int x, y, k, part;

	if (!tx || !ty || !out || !sum) { free(out); out = NULL; }
	for (y = 0; out && y < sh; y++) {
		const bool beside = y >= pic.y && y < pic.y + pic.h;
		/* Only the bars: the whole line, or what is left and right of the picture. */
		const int from[2] = { 0, beside ? right : sw }, upto[2] = { beside ? left : sw, sw };
		uint32_t *o = out + (size_t)y * (size_t)sw;

		for (x = 0; x < sw; x++) o[x] = 0xff000000u;
		if (!ty[y].n) continue;
		memset(sum, 0, row * sizeof *sum);
		for (k = 0; k < ty[y].n; k++) {
			const int r = ty[y].from + k, slot = r & 1;
			const uint32_t w = ty[y].w[k];
			uint32_t *h = sum + row * (size_t)(1 + slot);
			const bool got = have[slot] == r && (full[slot] || beside);

			for (part = 0; part < 2; part++) {
				if (!got) across(h, a->px + (size_t)r * (size_t)a->w, tx, from[part], upto[part]);
				for (x = from[part] * 3; x < upto[part] * 3; x++) sum[x] += h[x] * w;
			}
			if (!got) { have[slot] = r; full[slot] = !beside; }
		}
		for (part = 0; part < 2; part++)
			for (x = from[part]; x < upto[part]; x++)
				o[x] |= (sum[x * 3] + HALF) >> 24 << 16 | (sum[x * 3 + 1] + HALF) >> 24 << 8
				        | (sum[x * 3 + 2] + HALF) >> 24;
	}
	free(sum); free(tx); free(ty);
	return out;
}

/* The first of these that is there and good, in g_art: the one for where the bigger bars
 * are - its narrow one before it when the bar would cut it off - then the one for both. */
static bool choose(int sh, diatom_rect pic)
{
	const int side = pic.x, under = sh - pic.y - pic.h;
	const char *name = side > pic.y ? "side" : "under";
	char path[1100];
	double need = 0;      /* what the art has there, at the picture's scale */
	FILE *f;
	art a;

	snprintf(path, sizeof path, "%s/%s.bez", g_dir, name);
	if ((f = head(&a, path))) fclose(f);
	if (a.win.w && a.win.h) {
		const int l = a.win.x, r = a.w - l - a.win.w;

		need = side > pic.y ? (double)(l > r ? l : r) * pic.w / a.win.w
		                    : (double)(a.h - a.win.y - a.win.h) * pic.h / a.win.h;
	}
	if (need > 1.1 * (side > pic.y ? side : under)) {
		snprintf(path, sizeof path, "%s/%s-narrow.bez", g_dir, name);
		if (load(path)) return true;
		snprintf(path, sizeof path, "%s/%s.bez", g_dir, name);
	}
	if (load(path)) return true;
	snprintf(path, sizeof path, "%s/art.bez", g_dir);
	return load(path);
}

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

void diatom_bezel_dir(const char *dir)
{
	if (!dir) dir = "";
	if (!strcmp(dir, g_dir)) return;
	snprintf(g_dir, sizeof g_dir, "%s", dir);
	free(g_art.px);
	memset(&g_art, 0, sizeof g_art);
	g_sw = -1;     /* pick again */
}

void diatom_bezel_pick(int sw, int sh, diatom_rect pic)
{
	const bool bars = pic.w > 0 && pic.h > 0
	                  && (pic.x > 0 || pic.y > 0 || pic.x + pic.w < sw || pic.y + pic.h < sh);
	const double start = now_ms();
	uint32_t *old = g_px;
	char msg[1300];

	if (sw == g_sw && sh == g_sh && !memcmp(&pic, &g_pic, sizeof pic)) return;
	g_sw = sw;
	g_sh = sh;
	g_pic = pic;

	g_px = NULL;
	if (g_dir[0] && bars) {
		if (choose(sh, pic)) g_px = fit(&g_art, sw, sh, pic);
		if (g_px)
			snprintf(msg, sizeof msg, "bezel: %s, round %dx%d in %.0f ms", g_art.path, pic.w, pic.h,
			         now_ms() - start);
		else
			snprintf(msg, sizeof msg, "bezel: nothing for %dx%d in %s, or bad: black bars",
			         pic.w, pic.h, g_dir);
		diatom_port_log(g_px ? DIATOM_LOG_INFO : DIATOM_LOG_WARN, msg);
	}
	if (g_px || old) diatom_port_bezel(g_px);
	free(old);
}
