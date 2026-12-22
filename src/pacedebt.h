/* The frame-skip rule of a paced port (DIATOM_PORT_PACED): how late the loop is, in microseconds. Pure, so
 * test/pacedebt_test.c can run it against panels of any rate (TortOS plorpos-lti4). */
#ifndef DIATOM_PACEDEBT_H
#define DIATOM_PACEDEBT_H

#include <stdbool.h>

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

#endif
