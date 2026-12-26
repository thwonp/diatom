/* SPDX-License-Identifier: MIT */
/* The paced port's frame-skip rule (src/pacedebt.h) on a simulated H700: two pictures deep (one queued, one waiting to
 * latch at a refresh) with its sound queue, five minutes of play on panels slower and faster than the rate the port claims (plorpos-lti4). */
#include <math.h>
#include <stdio.h>

#include "pacedebt.h"

static int failures;
#define CHECK(c, ...) do { printf((c) ? "  ok   " : "  FAIL "); printf(__VA_ARGS__); printf("\n"); if (!(c)) failures++; } while (0)

#define CLAIMED (1e6 / 59.57)
#define SECS    300.0

#define QUEUE   6144.0   /* frames of sound at 48 kHz: full, a push waits for the device */

typedef struct { long runs, skipped; double fps; } result;

/* A core of `core` us and a blit of `blit` us; every `every` runs one takes `stall` us more. */
static result play(double panel_hz, double core, double blit, int every, double stall)
{
	const double real = 1e6 / panel_hz;
	double t = 0, latch = -1, exit_t = 0, debt = 0;
	bool queued = false;
	double q = 2048, q_t = 0;
	int run = 0;
	result r = {0};

	while (t < SECS * 1e6) {
		double c = core + (every && r.runs % every == every - 1 ? stall : 0) + (r.runs % 7) * 60.0;   /* some jitter */
		bool waited = false;
		double sound = 0;

		t += c;
		r.runs++;
		if (t > 250000) q = fmax(0, q - (t - q_t) * 0.048);   /* the device opens this late: the queue fills first */
		q += 48000 / panel_hz * (1 - 0.005 * fmin(1, (q - 2048) / 2048));   /* rate control: the loop's rate, and back to half */
		if (q > QUEUE) { sound = (q - QUEUE) / 0.048; t += sound; q = QUEUE; }
		q_t = t;
		if (exit_t > 0 && run < 2 && diatom_pace_late(debt, t - exit_t, sound, blit, CLAIMED, 8000)) {
			run++;
			r.skipped++;
		} else {
			run = 0;
			while (latch >= 0 && (latch <= t || queued)) {   /* the flip thread up to now, and the wait for a free slot */
				if (latch > t) { t = latch; waited = true; }
				latch = queued ? (floor(latch / real) + 1.5) * real : -1;
				queued = false;
			}
			t += blit;
			while (latch >= 0 && latch <= t) latch = -1;
			if (latch < 0) latch = (floor(t / real - 0.5) + 1.5) * real;
			else queued = true;
		}
		if (exit_t > 0) debt = diatom_pace_debt(debt, t - exit_t, CLAIMED, waited, sound);
		exit_t = t;
	}
	r.fps = r.runs / SECS;
	return r;
}

int main(void)
{
	static const double hz[] = { 59.00, 59.40, 59.53, 59.57, 59.61, 59.67, 60.20 };
	unsigned i;

	for (i = 0; i < sizeof hz / sizeof *hz; i++) {
		result r = play(hz[i], 3500, 3000, 0, 0);
		CHECK(r.skipped <= 2 && fabs(r.fps - hz[i]) < 0.05, "light core, panel %.2f Hz: %ld skipped of %ld, %.2f fps", hz[i], r.skipped, r.runs, r.fps);
	}
	for (i = 0; i < sizeof hz / sizeof *hz; i++) {   /* a hiccup every ten seconds is paid back, not dragged along */
		result r = play(hz[i], 5000, 4000, 600, 45000);
		CHECK(r.skipped <= 2 * (r.runs / 600) && fabs(r.fps - hz[i]) < 0.35, "a 45 ms hiccup every 600 frames, panel %.2f Hz: %ld skipped of %ld, %.2f fps", hz[i], r.skipped, r.runs, r.fps);
	}
	for (i = 0; i < sizeof hz / sizeof *hz; i++) {   /* really late: core + blit over the panel's period, the core alone under it */
		result r = play(hz[i], 14500, 5000, 0, 0);
		CHECK(r.skipped > r.runs / 4 && r.skipped < r.runs * 2 / 3 && fabs(r.fps - 59.57) < 0.7, "heavy core, panel %.2f Hz: %ld skipped of %ld, %.2f fps", hz[i], r.skipped, r.runs, r.fps);
	}
	CHECK(diatom_pace_debt(5000, 200000, CLAIMED, false, 0) == 0, "a menu pause is not debt");
	CHECK(diatom_pace_debt(30000, 40000, CLAIMED, false, 0) == 2 * CLAIMED, "two frames at most");
	CHECK(diatom_pace_debt(1000, 5000, CLAIMED, true, 0) == 0, "waiting is not credit");
	CHECK(diatom_pace_debt(30000, 20000, CLAIMED, false, 12000) == 0, "a wait for the sound queue: nothing owed");
	CHECK(!diatom_pace_late(30000, 15000, 12000, 3000, CLAIMED, 8000), "a wait for the sound queue is not core time");
	CHECK(diatom_core_shows_late("PPSSPP") && !diatom_core_shows_late("ppsspp2") && !diatom_core_shows_late("arqGBA") && !diatom_core_shows_late(NULL),
	      "PPSSPP alone shows every picture it draws");
	{
		/* Daxter's sound with skip off and at 1, and Mega Man's at 1, as recorded on the Brick Pro. */
		static const double dax[] = { 0, 2, 2, 0 }, dax1[] = { 3.83, 4.18, 3.91, 4.09 }, mm1[] = { 1.04, 2.96, 1.13, 2.87 };
		diatom_calls off = { 0 }, two = { 0 }, four = { 0 };
		bool one = true;
		double n2 = 0, n4 = 0;

		for (int i = 0; i < 64; i++) {
			one = one && diatom_call_frames(&off, dax[i & 3] * 735.7, 735.7) == 1;
			n4 = diatom_call_frames(&four, dax1[i & 3] * 735.7, 735.7);
			n2 = diatom_call_frames(&two, mm1[i & 3] * 735.7, 735.7);
		}
		CHECK(one, "sound in every other pair of calls is a frame a call");
		CHECK(n4 > 3.9 && n4 < 4.1 && n2 > 1.9 && n2 < 2.1, "frame skip's calls cover several");
	}
	printf(failures ? "FAILED\n" : "all ok\n");
	return failures != 0;
}
