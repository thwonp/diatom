/* The frame-skip rule of a paced port (DIATOM_PORT_PACED): how late the loop is, in microseconds. Pure, so
 * test/pacedebt_test.c can run it against panels of any rate (TortOS plorpos-lti4). */
#ifndef DIATOM_PACEDEBT_H
#define DIATOM_PACEDEBT_H

#include <stdbool.h>
#include <string.h>

/* The debt after an iteration of `per` us on a panel said to take `panel` us, never below 0 (waiting is not credit).
 *
 * `waited`: present found a picture still queued and waited for the panel to take it. No refresh was missed then, so
 * what the iteration is over is only `panel` being off from the real panel - 59.57 Hz against 59.53 on an RG35XXSP,
 * 11 us a frame. It may pay debt back, never add to it: summed up, that error dropped two frames in three.
 *
 * `sound`: us of the iteration spent waiting for a full sound queue. The loop is ahead of real time then, so it owes
 * nothing, and the wait is not work: counted as such, it kept a loop skipping that had nothing left to repay.
 *
 * Two frames at most: repaying a long debt would run the core flat out for seconds, faster than the sound device
 * drains, and the queue overflows. Two is what it can take back; a scene that cannot hold speed plays slow. */
static inline double diatom_pace_debt(double debt, double per, double panel, bool waited, double sound)
{
	if (per > 100000.0) return 0;   /* a stall (menu, pause) is not debt */
	if (sound > 0) { debt = 0; per -= sound; }
	if (per < panel || !waited) debt += per - panel;
	if (debt < 0) return 0;
	return debt > 2 * panel ? 2 * panel : debt;
}

/* Whether presenting now leaves the loop later than `tol`: `core` us since the last present left (`sound` of them
 * waiting for the sound queue), plus the blit, against the panel's period, on top of the debt already carried. */
static inline bool diatom_pace_late(double debt, double core, double sound, double blit, double panel, double tol)
{
	return tol > 0 && (sound > 0 ? 0 : debt) + core - sound + blit - panel > tol;
}

/* PPSSPP, by its library_name: every picture it draws is shown (TortOS plorpos-0spp.63). Its slow games are slow in the
 * core, so leaving out the blit won back a point of speed in fifty and cost two pictures in three; and with its frame
 * skip on (plorpos-5usn) one call covers several frames, which looks late even at full speed. */
static inline bool diatom_core_shows_late(const char *library_name)
{
	return library_name && !strcmp(library_name, "PPSSPP");
}

/* How many frames of the game a call covers, by the sound it makes: `made` of it in this call, `per_frame` in one frame of
 * the game, averaged over eight calls. One call says nothing: Daxter without frame skip makes none in one and two frames'
 * in the next, and counting that as two ran it at three quarters of its speed. Below 1.5 it is one. */
typedef struct { double f[8]; unsigned i; } diatom_calls;

static inline double diatom_call_frames(diatom_calls *c, double made, double per_frame)
{
	double sum = 0;

	c->f[c->i++ & 7] = per_frame > 0 ? made / per_frame : 1;
	for (int k = 0; k < 8; k++) sum += c->f[k];
	return sum < 12 ? 1 : sum / 8;
}

#endif
