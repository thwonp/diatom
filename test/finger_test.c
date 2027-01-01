/* SPDX-License-Identifier: MIT */
/* finger.h on a fake clock: 60 frames a second, a 720x720 panel. */
#include <stdio.h>
#include "finger.h"

static int failures;
#define CHECK(cond, what) do { \
	if (cond) printf("  ok   %s\n", what); \
	else { printf("  FAIL %s\n", what); failures++; } \
} while (0)

static uint64_t t = 1000000;
static finger f;
static void down(int id, float x, float y) { finger_down(&f, id, x, y, 720, 720, t); }
static void frame(void) { t += 16667; finger_frame(&f, t); }
/* Frames until the game sees it (up to 20), and then until it does not. */
static int until(bool want) { int n = 0; while (f.down != want && n < 20) { frame(); n++; } return n; }

int main(void)
{
	const diatom_rect r = { 0, 180, 720, 540 }, cover = { 432, 504, 288, 216 }, none = { 0, 0, 0, 0 };
	int16_t x, y;
	int n;

	/* An ordinary tap: no wait, 50 ms at least. */
	down(1, 300, 300); finger_up(&f, 1);
	CHECK(until(true) == 1, "a tap is seen in its first frame");
	n = until(false);
	CHECK(n >= 3 && n <= 4, "one shorter than a frame lasts 50 ms");
	down(1, 300, 300); frame(); finger_up(&f, 1); frame();
	down(1, 500, 300); frame();
	CHECK(!f.down, "a second tap in the first one's 50 ms: up for a frame");
	frame();
	CHECK(f.down && f.px == 500, "then down where it landed");
	finger_up(&f, 1); until(false);

	/* A drag. */
	down(1, 200, 300); finger_move(&f, 1, 280, 300); frame();
	CHECK(f.down && f.px == 200, "a drag starts where the finger came down");
	frame(); frame();
	CHECK(f.px == 280, "and follows, though the finger rests");
	down(2, 600, 600); finger_move(&f, 2, 610, 600); frame();
	CHECK(f.down && f.px == 280, "a second finger is nothing to a DS game");
	finger_up(&f, 2); frame();
	CHECK(f.down, "nor its lifting");
	finger_up(&f, 1); until(false);

	/* `tap3`: three fingers are the launcher's MENU. */
	f.tap3 = true;
	down(1, 300, 300); frame(); down(2, 400, 300); frame(); down(3, 500, 300);
	finger_up(&f, 1); finger_up(&f, 2); finger_up(&f, 3);
	for (n = 0; n < 10 && !f.down; n++) frame();
	CHECK(!f.down, "three fingers, 17 ms apart, never reach the game");
	down(1, 300, 300); finger_up(&f, 1);
	CHECK(until(true) == 1, "a quick tap is still seen at once");
	until(false);
	down(1, 300, 300); n = until(true);
	CHECK(n == 3, "a resting one after 45 ms");
	down(2, 600, 600); finger_move(&f, 1, 320, 300); frame(); frame();
	CHECK(f.down && f.px == 320, "a second finger is still nothing to a DS game");
	down(3, 100, 100); frame();
	CHECK(!f.down, "a third ends it");
	finger_up(&f, 1); finger_up(&f, 2); finger_up(&f, 3);
	f.tap3 = false;

	/* The edge band. */
	down(1, 300, 715); frame();
	CHECK(!f.down, "at the bottom edge: held back");
	finger_move(&f, 1, 300, 680); finger_up(&f, 1);
	CHECK(until(true) == 20, "swiped in: the launcher's, never the game's");
	down(1, 300, 715); finger_up(&f, 1); frame();
	CHECK(f.down && f.py == 715 && until(false) >= 3, "a tap there: at its lifting, 50 ms");
	down(1, 300, 715); finger_move(&f, 1, 350, 700); n = until(true);
	CHECK(n == 6 && f.px == 300 && f.py == 715, "a slow one: after 100 ms, from where it landed");
	finger_up(&f, 1); until(false);
	finger_down(&f, 1, 300, 715, 720, 0, t); frame();
	CHECK(f.down, "a panel without swipes: at once");
	finger_up(&f, 1); until(false);

	/* The launcher had the screen. */
	down(1, 300, 300); frame();
	finger_reset(&f, 1);
	finger_move(&f, 1, 310, 300);
	CHECK(until(true) == 20, "one down from the menu is not the game's");
	finger_up(&f, 1); down(1, 300, 300); frame();
	CHECK(f.down, "the next is");
	finger_up(&f, 1); until(false);

	/* PokeDaisy, where a pinch is the launcher's. */
	f.hold = true;
	down(1, 300, 300); n = until(true);
	CHECK(n == 3, "hold: 45 ms");
	finger_up(&f, 1); until(false);
	down(1, 300, 300); frame(); down(2, 400, 300);
	CHECK(until(true) == 20, "two fingers: neither is the game's");
	finger_up(&f, 1); finger_move(&f, 2, 410, 300);
	CHECK(until(true) == 20, "nor the one left");
	finger_up(&f, 2); down(1, 300, 300);
	CHECK(until(true) == 3, "the next touch is");
	down(2, 400, 300); frame();
	CHECK(!f.down, "a second finger later ends it");
	finger_up(&f, 1); finger_up(&f, 2);
	down(1, 300, 20); n = until(true);
	CHECK(n == 6, "the wider band: its 100 ms, not 145");

	/* Where. */
	finger_reset(&f, 0); f.hold = false;
	down(1, 360, 450); frame();
	CHECK(finger_over(&f, r, true, none, &x, &y) && x == 0 && y == 0x7fff / 2, "the middle of the bottom screen");
	CHECK(finger_over(&f, r, false, none, &x, &y) && x == 0 && y == 0, "the middle of a whole picture");
	finger_reset(&f, 0); down(1, 500, 600); frame();
	CHECK(finger_over(&f, r, true, none, &x, &y) && !finger_over(&f, r, true, cover, &x, &y), "not under the other screen");
	finger_reset(&f, 0); down(1, 500, 100); frame();
	CHECK(!finger_over(&f, r, true, none, &x, &y), "nor beside it");

	if (failures) { printf("%d check(s) failed\n", failures); return 1; }
	printf("ok: finger\n");
	return 0;
}
