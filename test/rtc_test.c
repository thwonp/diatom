/* SPDX-License-Identifier: MIT */
/* The .rtc conversions (src/rtcfile.h, TortOS plorpos-dntd). */
#include <assert.h>
#include <stdio.h>

#include "rtcfile.h"

#define NOW   1800000000ll
#define VALUE (5ll * 86400 + 13 * 3600 + 7 * 60 + 9)   /* day 5, 13:07:09 */

static void regs(uint8_t *f, uint64_t saved)
{
	static const uint32_t r[5] = {9, 7, 13, 5, 0};

	memset(f, 0, 48);
	for (int i = 0; i < 5; i++) rtc_put_le(f + 20 + i * 4, 4, r[i]);
	rtc_put_le(f + 40, 8, saved);
}

static int64_t base_of(const uint8_t *in, size_t n)
{
	uint8_t out[8];

	assert(rtc_convert(in, n, out, sizeof out, NOW));
	return (int64_t)rtc_le(out, 8);
}

int main(void)
{
	uint8_t f[48], g[8], out[48], back[48];

	/* mGBA's to Gambatte's: the clock ran on from the time saved. */
	regs(f, NOW - 1000);
	assert(base_of(f, 48) == NOW - 1000 - VALUE);
	assert(base_of(f, 44) == NOW - 1000 - VALUE);
	/* Saved in this console's future: the true base, ahead of now, for rtc_hold(). */
	regs(f, NOW + 1000000);
	assert(base_of(f, 48) == NOW + 1000000 - VALUE);
	regs(f, 0);
	assert(base_of(f, 48) == NOW - VALUE);

	/* Gambatte's to mGBA's and back is the same clock. */
	rtc_put_le(g, 8, NOW - VALUE);
	assert(rtc_convert(g, 8, out, 48, NOW));
	assert(rtc_le(out, 4) == 9 && rtc_le(out + 24, 4) == 7 && rtc_le(out + 28, 4) == 13);
	assert(rtc_le(out + 32, 4) == 5 && rtc_le(out + 36, 4) == 0 && rtc_le(out + 40, 8) == NOW);
	assert(base_of(out, 48) == NOW - VALUE);
	assert(rtc_convert(g, 4, back, 48, NOW) && !memcmp(back, out, 48));

	/* Past day 511 the carry is set. */
	rtc_put_le(g, 8, NOW - 600ll * 86400);
	assert(rtc_convert(g, 8, out, 48, NOW));
	assert(rtc_le(out + 32, 4) == 89 && rtc_le(out + 36, 4) == 0x80);

	/* Truncated, odd and never-written files are no clock, and the core's is untouched. */
	memset(out, 0x5a, sizeof out);
	regs(f, NOW);
	assert(!rtc_convert(f, 3, out, 8, NOW) && !rtc_convert(f, 20, out, 8, NOW));
	assert(!rtc_convert(f, 20, out, 48, NOW) && !rtc_convert(f, 47, out, 48, NOW));
	memset(f, 0xff, sizeof f);
	assert(!rtc_convert(f, 48, out, 8, NOW));
	for (size_t i = 0; i < sizeof out; i++) assert(out[i] == 0x5a);

	/* Gambatte's own file dated after the console's clock: a few minutes, a day, some years. The
	 * core is given a stand-in while it runs and the real base is back after it. */
	static const int64_t ahead[] = {300, 86400, 3 * 365 * 86400ll};
	for (size_t i = 0; i < 3; i++) {
		struct rtc_standin s = {0};
		const size_t       n = i == 1 ? 4 : 8;

		rtc_put_le(g, (int)n, NOW + ahead[i]);
		rtc_hold(&s, g, n, NOW);
		assert(s.held && rtc_le(g, (int)n) == NOW);
		rtc_release(&s, g, n);
		assert(rtc_le(g, (int)n) == (uint64_t)(NOW + ahead[i]));
		rtc_hold(&s, g, n, NOW + 60); /* the same stand-in all session */
		assert(rtc_le(g, (int)n) == NOW);
		rtc_release(&s, g, n);
		rtc_hold(&s, g, n, NOW - 3600); /* unless the clock goes back again */
		assert(rtc_le(g, (int)n) == NOW - 3600);
		rtc_put_le(g, (int)n, NOW - 7200); /* the game set its clock: that stays */
		rtc_release(&s, g, n);
		assert(rtc_le(g, (int)n) == NOW - 7200);
	}

	/* A normal clock and mGBA's registers are never touched. */
	{
		struct rtc_standin s = {0};

		rtc_put_le(g, 8, NOW);
		rtc_hold(&s, g, 8, NOW);
		assert(!s.held && rtc_le(g, 8) == NOW);
		regs(f, NOW + 1000000);
		memcpy(back, f, 48);
		rtc_hold(&s, f, 48, NOW);
		assert(!s.held && !memcmp(f, back, 48));
	}

	puts("rtc: ok");
	return 0;
}
