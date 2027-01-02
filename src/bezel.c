/* SPDX-License-Identifier: MIT */
/* Bezels (ADR-0055): picks the art for where the bars are and scales it: a logo into
 * the middle of each bar, or a frame round the picture. Once per picture rect; the
 * port keeps the result. */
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

/* The panel's pixels from x0, y0 up to x1, y1, as the two axes say. */
static bool draw(uint32_t *out, int sw, const art *a, const tap *tx, const tap *ty,
                 int x0, int y0, int x1, int y1)
{
	const size_t row = (size_t)sw * 3;
	uint32_t *sum;
	int have[2] = { -1, -1 };    /* the art's rows at the panel's width, behind `sum`: the */
	int x, y, k;                 /* next line needs the last one or two again */

	if (x0 >= x1 || y0 >= y1) return true;
	sum = malloc(3 * row * sizeof *sum);
	if (!sum) return false;
	for (y = y0; y < y1; y++) {
		uint32_t *o = out + (size_t)y * (size_t)sw;

		memset(sum, 0, row * sizeof *sum);
		for (k = 0; k < ty[y].n; k++) {
			const int r = ty[y].from + k, slot = r & 1;
			const uint32_t w = ty[y].w[k];
			uint32_t *h = sum + row * (size_t)(1 + slot);

			if (have[slot] != r) across(h, a->px + (size_t)r * (size_t)a->w, tx, x0, x1);
			have[slot] = r;
			for (x = x0 * 3; x < x1 * 3; x++) sum[x] += h[x] * w;
		}
		for (x = x0; x < x1; x++)
			o[x] = 0xff000000u | (sum[x * 3] + HALF) >> 24 << 16 | (sum[x * 3 + 1] + HALF) >> 24 << 8
			       | (sum[x * 3 + 2] + HALF) >> 24;
	}
	free(sum);
	return true;
}

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

/* A frame: the window on the picture, or with none all of it over the panel. */
static bool frame(uint32_t *out, const art *a, int sw, int sh, diatom_rect pic)
{
	const bool all = a->win.w == 0 || a->win.h == 0;
	const diatom_rect to = all ? (diatom_rect){ 0, 0, sw, sh } : pic;
	const diatom_rect win = all ? (diatom_rect){ 0, 0, a->w, a->h } : a->win;
	const int l = max(pic.x, 0), r = min(pic.x + pic.w, sw);
	const int t = max(pic.y, 0), b = min(pic.y + pic.h, sh);
	tap *tx = taps(sw, to.x, to.w, a->w, win.x, win.w);
	tap *ty = taps(sh, to.y, to.h, a->h, win.y, win.h);
	const bool ok = tx && ty && draw(out, sw, a, tx, ty, 0, 0, sw, t)
	                && draw(out, sw, a, tx, ty, 0, t, l, b) && draw(out, sw, a, tx, ty, r, t, sw, b)
	                && draw(out, sw, a, tx, ty, 0, b, sw, sh);

	free(tx); free(ty);
	return ok;
}

#define LOGO_BAR 12   /* a thinner bar stays black: a logo in it is a smudge */

/* The part `s` of the art, whole and in its own shape, in the middle of `bar`, as large
 * as fits there but at most `k` times its size. */
static bool strip(uint32_t *out, const art *a, int sw, int sh, diatom_rect s, diatom_rect bar, double k)
{
	diatom_rect to;
	tap *tx, *ty;
	bool ok;

	if (s.w <= 0 || s.h <= 0 || min(bar.w, bar.h) < LOGO_BAR) return true;
	k = fmin(k, fmin((double)bar.w / s.w, (double)bar.h / s.h));
	to.w = max(1, (int)(s.w * k + 0.5));
	to.h = max(1, (int)(s.h * k + 0.5));
	to.x = bar.x + (bar.w - to.w) / 2;
	to.y = bar.y + (bar.h - to.h) / 2;
	tx = taps(sw, to.x, to.w, a->w, s.x, s.w);
	ty = taps(sh, to.y, to.h, a->h, s.y, s.h);
	ok = tx && ty && draw(out, sw, a, tx, ty, to.x, to.y, to.x + to.w, to.y + to.h);
	free(tx); free(ty);
	return ok;
}

typedef enum { NONE, FRAME, SIDE, UNDER } kind;

/* `a` over the whole panel, black where the picture goes. NULL: no memory. */
static uint32_t *fit(const art *a, kind how, int sw, int sh, diatom_rect pic)
{
	const diatom_rect win = a->win;
	const int r = win.x + win.w, b = win.y + win.h;              /* the window's far edges */
	const int pr = pic.x + pic.w, pb = pic.y + pic.h;            /* the picture's */
	const int x = max(pic.x, 0), y = max(pic.y, 0);              /* what is seen of it */
	const int w = min(pr, sw) - x, h = min(pb, sh) - y;
	const size_t n = (size_t)sw * (size_t)sh;
	uint32_t *out = malloc(n * sizeof *out);
	bool ok;
	size_t i;

	if (!out) return NULL;
	for (i = 0; i < n; i++) out[i] = 0xff000000u;
	if (how == FRAME || !win.w || !win.h)
		ok = frame(out, a, sw, sh, pic);
	else if (how == SIDE)
		ok = strip(out, a, sw, sh, (diatom_rect){ 0, 0, win.x, a->h },
		           (diatom_rect){ 0, y, pic.x, h }, (double)h / win.h)
		     && strip(out, a, sw, sh, (diatom_rect){ r, 0, a->w - r, a->h },
		              (diatom_rect){ pr, y, sw - pr, h }, (double)h / win.h);
	else
		ok = strip(out, a, sw, sh, (diatom_rect){ 0, 0, a->w, win.y },
		           (diatom_rect){ x, 0, w, pic.y }, (double)w / win.w)
		     && strip(out, a, sw, sh, (diatom_rect){ 0, b, a->w, a->h - b },
		              (diatom_rect){ x, pb, w, sh - pb }, (double)w / win.w);
	if (!ok) { free(out); out = NULL; }
	return out;
}

/* Into g_art: the strips for where the bigger bars are, else the frame for both. */
static kind choose(diatom_rect pic)
{
	const kind how = pic.x > pic.y ? SIDE : UNDER;
	char path[1100];

	snprintf(path, sizeof path, "%s/%s.bez", g_dir, how == SIDE ? "side" : "under");
	if (load(path)) return how;
	snprintf(path, sizeof path, "%s/art.bez", g_dir);
	return load(path) ? FRAME : NONE;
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

bool diatom_bezel_pick(int sw, int sh, diatom_rect pic)
{
	const bool bars = pic.w > 0 && pic.h > 0
	                  && (pic.x > 0 || pic.y > 0 || pic.x + pic.w < sw || pic.y + pic.h < sh);
	const double start = now_ms();
	uint32_t *old = g_px;
	char msg[1300];

	if (sw == g_sw && sh == g_sh && !memcmp(&pic, &g_pic, sizeof pic)) return g_px != NULL;
	g_sw = sw;
	g_sh = sh;
	g_pic = pic;

	g_px = NULL;
	if (g_dir[0] && bars) {
		const kind how = choose(pic);

		if (how) g_px = fit(&g_art, how, sw, sh, pic);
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
	return g_px != NULL;
}
