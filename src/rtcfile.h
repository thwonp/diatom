/* SPDX-License-Identifier: MIT */
/* A Game Boy clock's <name>.rtc is in the layout of the core that wrote it, and a game's core can be
 * changed. Gambatte's is the time the clock counts from, a time_t (8 bytes; 4 from a 32-bit build).
 * mGBA's, which arqGB (PokeDaisy) writes too, is 48 bytes (44 with a 32-bit time): the registers
 * S M H DL DH as of now, the same five as of the time saved, then that time. Passed on unconverted,
 * mGBA's file gives Gambatte a base time far in the future, which it counts down from for hours on a
 * white screen (TortOS plorpos-dntd).
 *
 * Gambatte's own file does the same on a console whose clock is earlier than the time in it (a flat
 * battery): it takes time(NULL) - base unsigned (TortOS plorpos-lxzb.35). Such a base is true, and
 * will be right again when the console's clock is. So it is never changed on the card or in a state:
 * only for the length of each core_run() a stand-in is put in its place. */
#ifndef DIATOM_RTCFILE_H
#define DIATOM_RTCFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint64_t rtc_le(const uint8_t *p, int n)
{
	uint64_t v = 0;

	while (n--) v = v << 8 | p[n];
	return v;
}

static inline void rtc_put_le(uint8_t *p, int n, uint64_t v)
{
	for (int i = 0; i < n; i++, v >>= 8) p[i] = (uint8_t)v;
}

/* A base in `n` bytes as Gambatte's 8. A 4-byte time_t is signed: before 1970 (a clock set on an
 * undated console) its top bit is set. */
static inline uint64_t rtc_base(const uint8_t *p, int n)
{
	return n == 4 ? (uint64_t)(int32_t)rtc_le(p, 4) : rtc_le(p, n);
}

/* Is this Gambatte's clock with a base after `now`? By what the core would have to count off: a base
 * before 1970 is a huge number unsigned, but now - base comes out right, and it is left alone. */
static inline bool rtc_ahead(const uint8_t *clock, size_t n, int64_t now)
{
	return (n == 4 || n == 8) && (uint64_t)now - rtc_base(clock, (int)n) > 1ull << 40;
}

struct rtc_standin {
	uint64_t real, base; /* what was in the core's clock, and what is there while it runs */
	bool     held;
};

/* Before the core runs. The stand-in is the console's time when first needed, the clock starting at
 * zero; it stays put, as a halted clock counts from it too, unless the console's clock goes back. */
static inline void rtc_hold(struct rtc_standin *s, uint8_t *clock, size_t n, int64_t now)
{
	s->held = rtc_ahead(clock, n, now);
	if (!s->held) return;
	s->real = rtc_le(clock, (int)n);
	if (!s->base || s->base > (uint64_t)now) s->base = (uint64_t)now;
	rtc_put_le(clock, (int)n, s->base);
}

/* After it. A clock the game has set meanwhile is the player's and stays. */
static inline void rtc_release(struct rtc_standin *s, uint8_t *clock, size_t n)
{
	if (s->held && rtc_le(clock, (int)n) == s->base) rtc_put_le(clock, (int)n, s->real);
	s->held = false;
}

/* `in`, a .rtc file, as the `want` bytes the core keeps its clock in. False when `in` is not a clock
 * this can give that core, and `out` is then left alone. */
static inline bool rtc_convert(const uint8_t *in, size_t n, uint8_t *out, size_t want, int64_t now)
{
	const bool in_base = n == 4 || n == 8,       in_regs = n == 44 || n == 48;
	const bool to_base = want == 4 || want == 8, to_regs = want == 44 || want == 48;

	if (n == want) {
		memcpy(out, in, n);
		return true;
	}
	if (in_base && to_base) {
		rtc_put_le(out, (int)want, rtc_base(in, (int)n));
		return true;
	}
	if (in_regs && to_regs) {
		memset(out, 0, want);
		memcpy(out, in, n < want ? n : want);
		return true;
	}
	if (in_regs && to_base) {
		const uint64_t saved = rtc_le(in + 40, (int)n - 40);
		const int64_t  value = (int64_t)(rtc_le(in + 20, 4) & 0x3f)
		                     + (int64_t)(rtc_le(in + 24, 4) & 0x3f) * 60
		                     + (int64_t)(rtc_le(in + 28, 4) & 0x1f) * 3600
		                     + (int64_t)((rtc_le(in + 32, 4) & 0xff) | (rtc_le(in + 36, 4) & 1) << 8) * 86400;
		/* On a console whose date is behind the one the file was saved on this base is after
		 * `now`, and rtc_hold() sees to it. */
		const int64_t  from = saved ? (int64_t)saved : now;

		if (saved >> 40) return false; /* not a time: the 0xFF a core leaves in a clock it never wrote */
		rtc_put_le(out, (int)want, (uint64_t)(from - value));
		return true;
	}
	if (in_base && to_regs) {
		const int64_t base = (int64_t)rtc_base(in, (int)n);
		int64_t       t    = now > base ? now - base : 0;
		uint32_t      r[5];
		unsigned      carry = 0;

		/* As Gambatte counts an overflow of the days. */
		if (t > 511 * 86400) {
			t = (t - 1) % (511 * 86400) + 1;
			carry = 0x80;
		}
		r[0] = (uint32_t)(t % 60);
		r[1] = (uint32_t)(t / 60 % 60);
		r[2] = (uint32_t)(t / 3600 % 24);
		r[3] = (uint32_t)(t / 86400 & 0xff);
		r[4] = (uint32_t)(t / 86400 >> 8 & 1) | carry;
		for (int i = 0; i < 5; i++) {
			rtc_put_le(out + i * 4, 4, r[i]);
			rtc_put_le(out + 20 + i * 4, 4, r[i]);
		}
		rtc_put_le(out + 40, (int)want - 40, (uint64_t)now);
		return true;
	}
	return false;
}

#endif
