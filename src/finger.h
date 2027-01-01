/* SPDX-License-Identifier: MIT */
/* One finger on a game's touch panel, made into the libretro pointer (TortOS
 * plorpos-vnkw): the ports with a panel feed it their events and ask it once
 * a frame. No SDL, no port: test/finger_test.c drives it on a fake clock.
 *
 * A finger reaches the game in the frame it is seen, but where it is held
 * back, one wait or the other and never both: in an edge band, where it
 * may be the launcher's swipe (FINGER_EDGE_US, TortOS platform.h
 * GESTURE_TIGHT_*), and everywhere with `hold`, where a second finger makes
 * it the launcher's pinch, or with `tap3`, where a third makes it the
 * launcher's three-finger tap (TortOS plorpos-vnkw.2). It then goes down where it landed, whatever it did
 * meanwhile, and stays there FINGER_START_US, so a drag starts on what was
 * under it. A tap lasts FINGER_MIN_US: a game that looks once a frame or two
 * would miss a shorter one. */
#ifndef DIATOM_FINGER_H
#define DIATOM_FINGER_H

#include <stdbool.h>
#include <stdint.h>

#include "diatom_port.h"

#define FINGER_BAND_PX  12         /* the top and bottom edges' bands, ... */
#define FINGER_BAND_HOLD_PX 32     /* ... and with `hold` (GESTURE_BAND_PX) */
#define FINGER_IN_PX    30         /* this far in from one is a swipe */
#define FINGER_EDGE_US  100000ull
#define FINGER_HOLD_US  45000ull
#define FINGER_START_US 20000ull
#define FINGER_MIN_US   50000ull

typedef struct {
	bool     hold;                 /* the caller's: wait for a second finger, too */
	bool     tap3;                 /* the caller's: ... and for a third */
	bool     on, waits, lifted;    /* followed; not yet the game's; up since */
	int64_t  id;
	int      n, edge;              /* fingers on the glass; +1 top band, -1 bottom */
	float    x0, y0, x, y;
	uint64_t t0, pressed;
	bool     gap;                  /* one frame up between two taps */
	bool     down;                 /* what the game sees: this, at px, py */
	float    px, py;
} finger;

static inline void finger_end(finger *f) { f->on = f->waits = f->lifted = f->down = false; }

/* The launcher had the screen: whatever is on the glass now is not the
 * game's until it lifts. `n`: how many are, 0 where the port cannot tell. */
static inline void finger_reset(finger *f, int n) { finger_end(f); f->gap = false; f->n = n; }

/* `w`, `h`: the panel it came down on; h 0 where no edge is the launcher's. */
static inline void finger_down(finger *f, int64_t id, float x, float y, int w, int h, uint64_t now)
{
	int band = f->hold ? FINGER_BAND_HOLD_PX : FINGER_BAND_PX;

	f->n++;
	if ((f->hold && f->n > 1) || (f->tap3 && f->n > 2)) { finger_end(f); return; }   /* a gesture, till all are up */
	if (f->on && !f->lifted) return;                         /* the first one is the game's */
	f->gap = f->down;
	f->down = f->lifted = false;
	f->on = f->waits = true;
	f->id = id;
	f->edge = h <= 0 || x < band || x > w - band ? 0 : y < band ? 1 : y > h - band ? -1 : 0;
	f->x0 = f->x = x;
	f->y0 = f->y = y;
	f->t0 = now;
}

static inline void finger_move(finger *f, int64_t id, float x, float y)
{
	if (!f->on || f->lifted || id != f->id) return;
	f->x = x;
	f->y = y;
	if (f->waits && f->edge && (y - f->y0) * f->edge >= FINGER_IN_PX) finger_end(f);
}

static inline void finger_up(finger *f, int64_t id)
{
	if (f->n > 0) f->n--;
	if (f->on && id == f->id) f->lifted = true;
}

/* Once a frame, after its events. */
static inline void finger_frame(finger *f, uint64_t now)
{
	uint64_t wait = f->edge ? FINGER_EDGE_US : f->hold || f->tap3 ? FINGER_HOLD_US : 0;

	if (f->gap) { f->gap = false; return; }
	if (f->on && f->waits && (f->lifted || now - f->t0 >= wait)) {
		f->waits = false;
		f->down = true;
		f->pressed = now;
		f->px = f->x0;
		f->py = f->y0;
	} else if (f->down) {
		if (now - f->pressed >= FINGER_START_US) { f->px = f->x; f->py = f->y; }
		if (f->lifted && now - f->pressed >= FINGER_MIN_US) finger_end(f);
	}
}

/* The game's finger over `r`, as the pointer: -1..1 across, and down 0..1
 * where `r` is the bottom one of two stacked screens, -1..1 where it is the
 * whole picture. Not over `cover`, which is drawn on top of it. */
static inline bool finger_over(const finger *f, diatom_rect r, bool bottom, diatom_rect cover, int16_t *x, int16_t *y)
{
	float fx, fy;

	if (!f->down || r.w <= 0 || r.h <= 0) return false;
	if (f->px >= cover.x && f->px < cover.x + cover.w && f->py >= cover.y && f->py < cover.y + cover.h) return false;
	fx = (f->px - r.x) / r.w;
	fy = (f->py - r.y) / r.h;
	if (fx < 0 || fx > 1 || fy < 0 || fy > 1) return false;
	*x = (int16_t)((fx * 2 - 1) * 0x7fff);
	*y = (int16_t)((bottom ? fy : fy * 2 - 1) * 0x7fff);
	return true;
}

#endif
