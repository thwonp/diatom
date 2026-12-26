/* SPDX-License-Identifier: MIT */
/* The .rtc conversions and the stand-in for a clock dated ahead (src/rtcfile.h and save.c,
 * TortOS plorpos-dntd and lxzb.35). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "diatom.h"
#include "rtcfile.h"

/* What save.c wants from the rest of Diatom. */
static int g_errors;
void diatom_port_log(diatom_log_level l, const char *m) { (void)m; g_errors += l == DIATOM_LOG_ERROR; }
void diatom_disk_close(diatom_core *c) { (void)c; }
void diatom_cheevos_runtime_reset(void) {}
void diatom_proto_send(const char *fmt, ...) { (void)fmt; }

static uint8_t back48[48];
static uint8_t g_clock[RTC_ARQ]; /* the core's RETRO_MEMORY_RTC */
static size_t  g_clock_n;
static void  *c_data(unsigned id) { return id == RETRO_MEMORY_RTC ? g_clock : NULL; }
static size_t c_size(unsigned id) { return id == RETRO_MEMORY_RTC ? g_clock_n : 0; }

static void put(const char *path, uint64_t v)
{
	uint8_t b[8];
	FILE   *f = fopen(path, "wb");

	rtc_put_le(b, 8, v);
	assert(f && fwrite(b, 1, 8, f) == 8 && !fclose(f));
}

static uint64_t get(const char *path)
{
	uint8_t b[8];
	FILE   *f = fopen(path, "rb");

	assert(f && fread(b, 1, 8, f) == 8 && !fclose(f));
	return rtc_le(b, 8);
}

/* save.c over a fake core: what reaches the card. */
static void card(void)
{
	const char *tmp = getenv("TMPDIR");
	char        dir[256], rtc[300], kept[340];
	diatom_core c = {.get_memory_data = c_data, .get_memory_size = c_size};
	const uint64_t later = (uint64_t)time(NULL) + 86400, set = 1000;

	snprintf(dir, sizeof dir, "%s/diatom-rtc.XXXXXX", tmp ? tmp : "/tmp");
	assert(mkdtemp(dir));
	snprintf(rtc, sizeof rtc, "%s/g.rtc", dir);
	snprintf(kept, sizeof kept, "%s.ahead.%llu", rtc, (unsigned long long)later);
	put(rtc, later);

	/* Gambatte: stood in for while it runs, the file untouched. */
	g_clock_n = 8;
	assert(diatom_save_init(&c, dir, "g.gbc"));
	diatom_save_rtc_hold();
	assert(rtc_le(g_clock, 8) <= (uint64_t)time(NULL));
	diatom_save_now(); /* a flush while it runs never writes the stand-in */
	diatom_save_rtc_release();
	diatom_save_tick();
	diatom_save_shutdown();
	assert(get(rtc) == later && access(kept, F_OK) != 0);

	/* mGBA's core on the same file: nothing written. */
	g_clock_n = 48;
	assert(diatom_save_init(&c, dir, "g.gbc"));
	rtc_put_le(g_clock, 4, 30);
	diatom_save_tick();
	diatom_save_shutdown();
	assert(get(rtc) == later);

	/* The game sets its clock: written, and the one that was ahead is kept. */
	g_clock_n = 8;
	assert(diatom_save_init(&c, dir, "g.gbc"));
	diatom_save_rtc_hold();
	rtc_put_le(g_clock, 8, set);
	diatom_save_rtc_release();
	diatom_save_tick();
	diatom_save_shutdown();
	assert(get(rtc) == set && get(kept) == later);

	unlink(rtc);
	unlink(kept);
	rmdir(dir);
}

/* What arqGBA leaves in its 80 bytes after a frame: a clock reading `shown` seconds at `now`. */
static void arq_frame(int64_t now, int64_t shown, uint8_t flags)
{
	uint8_t base[8];

	rtc_put_le(base, 8, (uint64_t)(now - shown));
	memset(g_clock, 0, sizeof g_clock);
	memcpy(g_clock, base, 8);
	memcpy(g_clock + 8, "aGBm", 4);
	rtc_put_le(g_clock + 12, 8, (uint64_t)now);
	assert(rtc_convert(base, 8, back48, 48, now));
	memcpy(g_clock + 20, back48 + 20, 28);
	g_clock[36] |= flags;
	rtc_put_le(g_clock + 48, 4, 12345);
}

static size_t slurp(const char *path, uint8_t *b, size_t n)
{
	FILE *f = fopen(path, "rb");

	if (!f) return 0;
	n = fread(b, 1, n, f);
	fclose(f);
	return n;
}

/* A card that takes no writes: one try, not one in every frame; asked to write now, it tries again. */
static void refused(size_t size)
{
	const char *tmp = getenv("TMPDIR");
	char        dir[256], rtc[300], block[320];
	diatom_core c = {.get_memory_data = c_data, .get_memory_size = c_size};

	snprintf(dir, sizeof dir, "%s/diatom-rtc.XXXXXX", tmp ? tmp : "/tmp");
	assert(mkdtemp(dir));
	snprintf(rtc, sizeof rtc, "%s/g.rtc", dir);
	snprintf(block, sizeof block, "%s.tmp", rtc);
	put(rtc, 1000);
	g_clock_n = size;
	assert(diatom_save_init(&c, dir, "g.gbc"));
	assert(!mkdir(block, 0700));      /* in the temporary file's place: root is refused as well */
	if (size == RTC_ARQ) arq_frame(time(NULL), 5, 0);
	else rtc_put_le(g_clock, 8, 2000);
	g_errors = 0;
	for (int i = 0; i < 600; i++) diatom_save_tick();
	assert(g_errors == 1);
	diatom_save_now();
	assert(g_errors == 2 && get(rtc) == 1000);
	assert(!rmdir(block));
	diatom_save_now();
	assert(slurp(rtc, (uint8_t *)block, 100) == (size == RTC_ARQ ? RTC_CARD : 8) && (size == RTC_ARQ || get(rtc) == 2000));
	diatom_save_shutdown();
	unlink(rtc);
	rmdir(dir);
}

/* save.c over arqGBA's clock: 48 bytes reach the card, and only when the clock itself moved. */
static void arq(void)
{
	const char *tmp = getenv("TMPDIR");
	char        dir[256], rtc[300], kept[340], state[300], skept[320];
	uint8_t     a[100], b[100], g[8];
	diatom_core c = {.get_memory_data = c_data, .get_memory_size = c_size};
	const int64_t now = (int64_t)time(NULL), shown = 5 * 86400 + 3600;

	snprintf(dir, sizeof dir, "%s/diatom-rtc.XXXXXX", tmp ? tmp : "/tmp");
	assert(mkdtemp(dir));
	snprintf(rtc, sizeof rtc, "%s/g.rtc", dir);
	snprintf(kept, sizeof kept, "%s.kept", rtc);
	snprintf(state, sizeof state, "%s/g.state", dir);
	snprintf(skept, sizeof skept, "%s.kept", state);
	g_clock_n = RTC_ARQ;
	put(state, 0);

	/* Gambatte's file is read, and left alone while the clock only runs on. */
	put(rtc, (uint64_t)(now - shown));
	memset(g_clock, 0, sizeof g_clock);
	assert(diatom_save_init(&c, dir, "g.gbc") && diatom_save_rtc_wants_frame(state));
	assert(!memcmp(g_clock + 8, "aGBm", 4) && g_clock[32] == 5 && g_clock[28] == 1);
	diatom_save_tick();
	arq_frame(now + 5000, shown + 5000, 0);
	diatom_save_tick();
	diatom_save_shutdown();
	assert(get(rtc) == (uint64_t)(now - shown) && slurp(rtc, a, sizeof a) == 8);

	/* The console is a day ahead, and put right while the game runs: the core goes on from what it
	 * shows. The file was true and stays, whoever asks for a write; every step counts, and the clock
	 * running on after it. Then the game sets it, in the same frame as another step: that is written. */
	{
		int64_t t = now + 86400, v = shown + 86400;

		assert(diatom_save_init(&c, dir, "g.gbc"));
		arq_frame(t, v, 0);
		diatom_save_tick();
		for (int i = 0; i < 3; i++) {
			t -= 28800;
			arq_frame(t, v, 0);
			diatom_save_tick();
			t += 600, v += 600;
			arq_frame(t, v, 0);
			diatom_save_tick();
			diatom_save_now();
		}
		assert(get(rtc) == (uint64_t)(now - shown) && slurp(rtc, a, sizeof a) == 8);
		arq_frame(5, v, 0); /* as far as 1970, and back */
		diatom_save_tick();
		diatom_save_now();
		assert(get(rtc) == (uint64_t)(now - shown) && slurp(rtc, a, sizeof a) == 8);
		arq_frame(now, v + now - 5, 0);
		diatom_save_tick();
		arq_frame(now - 3600, 7200, 0);
		diatom_save_tick();
		assert(slurp(rtc, a, sizeof a) == RTC_CARD && rtc_convert(a, RTC_CARD, g, 8, now));
		assert((int64_t)rtc_le(g, 8) == now - 3600 - 7200);
		arq_frame(now - 3000, 7800, 0); /* and counted from there on */
		diatom_save_tick();
		diatom_save_shutdown();
		assert(slurp(rtc, b, sizeof b) == RTC_CARD && !memcmp(a, b, RTC_CARD));
		put(rtc, (uint64_t)(now - shown));
	}

	/* With no state to load no frame is needed; a kept one alone is loaded too. */
	assert(diatom_save_init(&c, dir, "g.gbc") && diatom_save_rtc_wants_frame(state));
	assert(!rename(state, skept) && diatom_save_rtc_wants_frame(state));
	assert(!unlink(skept) && !diatom_save_rtc_wants_frame(state));
	diatom_save_shutdown();
	put(state, 0);

	/* The game sets it: mGBA's layout on the card, the same clock for Gambatte. */
	assert(diatom_save_init(&c, dir, "g.gbc"));
	arq_frame(now, 86400, 0);
	diatom_save_tick();
	assert(slurp(rtc, a, sizeof a) == RTC_CARD && rtc_convert(a, RTC_CARD, g, 8, now));
	assert((int64_t)rtc_le(g, 8) == now - 86400);
	arq_frame(now + 60, 86460, 0); /* a minute on: no write */
	diatom_save_tick();
	assert(slurp(rtc, b, sizeof b) == RTC_CARD && !memcmp(a, b, RTC_CARD));
	arq_frame(now + 60, 86460, 0x40); /* halted: a write, then none while it stands */
	diatom_save_tick();
	assert(slurp(rtc, a, sizeof a) == RTC_CARD && a[36] == 0x40);
	arq_frame(now + 900, 86460, 0x40);
	diatom_save_tick();
	diatom_save_shutdown();
	assert(slurp(rtc, b, sizeof b) == RTC_CARD && !memcmp(a, b, RTC_CARD));

	/* And it comes back halted, showing the same. */
	memset(g_clock, 0, sizeof g_clock);
	assert(diatom_save_init(&c, dir, "g.gbc"));
	assert(g_clock[36] == 0x40 && !memcmp(g_clock + 20, a + 20, 20));
	diatom_save_shutdown();

	/* arqGBA's own 80 bytes, from another frontend. */
	arq_frame(now, shown, 0);
	{
		FILE *f = fopen(rtc, "wb");
		assert(f && fwrite(g_clock, 1, RTC_ARQ, f) == RTC_ARQ && !fclose(f));
	}
	memset(g_clock, 0, sizeof g_clock);
	assert(diatom_save_init(&c, dir, "g.gbc") && g_clock[32] == 5);
	diatom_save_shutdown();
	assert(access(kept, F_OK) != 0);

	/* Ahead of this console's clock: whatever the core does with it, the file stays. */
	put(rtc, (uint64_t)(now + 86400));
	assert(diatom_save_init(&c, dir, "g.gbc") && !diatom_save_rtc_wants_frame(state));
	arq_frame(now, 10, 0);
	diatom_save_tick();
	diatom_save_shutdown();
	assert(get(rtc) == (uint64_t)(now + 86400));

	/* No file yet: none until a flush, then one. */
	unlink(rtc);
	memset(g_clock, 0, sizeof g_clock);
	assert(diatom_save_init(&c, dir, "g.gbc") && !diatom_save_rtc_wants_frame(state));
	diatom_save_now(); /* before the first frame the core has no clock to give */
	assert(access(rtc, F_OK) != 0);
	arq_frame(now, 10, 0);
	diatom_save_tick();
	assert(access(rtc, F_OK) != 0);
	diatom_save_shutdown();
	assert(slurp(rtc, a, sizeof a) == RTC_CARD);

	unlink(rtc);
	unlink(state);
	rmdir(dir);
}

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

	/* A base before 1970 (set on an undated console) is not ahead: the core counts from it
	 * rightly, then and on the right date. 8 bytes, 4 bytes, and mGBA's file from that console. */
	{
		struct rtc_standin s = {0};

		rtc_put_le(g, 8, (uint64_t)-46800ll);
		assert(!rtc_ahead(g, 8, 300) && !rtc_ahead(g, 8, NOW));
		rtc_hold(&s, g, 8, NOW);
		assert(!s.held && (int64_t)rtc_le(g, 8) == -46800);
		assert(rtc_convert(g, 4, back, 8, NOW) && (int64_t)rtc_le(back, 8) == -46800);
		assert(!rtc_ahead(g, 4, NOW));
		assert(rtc_convert(g, 4, out, 48, NOW));
		assert(rtc_le(out + 32, 4) == (uint64_t)((NOW + 46800 - 1) % (511 * 86400) + 1) / 86400 % 256);

		regs(f, 300); /* saved minutes after 1970, the clock reading five days */
		assert(base_of(f, 48) == 300 - VALUE);
		rtc_put_le(g, 8, (uint64_t)base_of(f, 48));
		assert(!rtc_ahead(g, 8, 600) && !rtc_ahead(g, 8, NOW));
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

	card();
	arq();
	refused(8);
	refused(RTC_ARQ);

	puts("rtc: ok");
	return 0;
}
