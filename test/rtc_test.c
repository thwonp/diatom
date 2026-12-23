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
	/* Saved in this console's future: never a base after now, Gambatte's white screen. */
	regs(f, NOW + 1000000);
	assert(base_of(f, 48) == NOW - VALUE);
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

	puts("rtc: ok");
	return 0;
}
