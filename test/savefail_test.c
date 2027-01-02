/* SPDX-License-Identifier: MIT */
/* What must never cost a player the save on the card (src/save.c, TortOS plorpos-b94k.60):
 * an fsync or a close that fails, and a core that loads part of a state and then refuses it. */
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "diatom.h"

static int failures;
#define CHECK(cond, what) do { if (!(cond)) { printf("  FAIL: %s\n        at %s:%d: %s\n", \
	what, __FILE__, __LINE__, #cond); failures++; } } while (0)

/* What save.c wants from the rest of Diatom. */
void diatom_port_log(diatom_log_level l, const char *m) { (void)l; (void)m; }
void diatom_disk_close(diatom_core *c) { (void)c; }
void diatom_cheevos_runtime_reset(void) {}
void diatom_proto_send(const char *fmt, ...) { (void)fmt; }

/* The card. In front of libc's; g_syncs counts the writes tried. A close fails only
 * straight after an fsync, so only for a file being written. */
static atomic_bool g_bad_sync, g_bad_close, g_full;
static atomic_int  g_syncs, g_synced_fd = -1;

/* A full card takes the first bytes of a file, and then no more. */
ssize_t write(int fd, const void *b, size_t n)
{
	if (g_full) {
		if (lseek(fd, 0, SEEK_CUR) >= 20) { errno = ENOSPC; return -1; }
		if (n > 20) n = 20;
	}
	return syscall(SYS_write, fd, b, n);
}

int fsync(int fd)
{
	g_syncs++;
	if (g_bad_sync) { errno = EIO; return -1; }
	g_synced_fd = fd;
	return 0;
}

int close(int fd)
{
	int r = (int)syscall(SYS_close, fd);

	if (g_bad_close && g_synced_fd == fd) { g_synced_fd = -1; errno = EIO; return -1; }
	return r;
}

/* The core: 64 bytes of battery, a clock, and a state that holds both. */
static struct { uint8_t batt[64], clock[8], ram[100]; } g_m;
static bool g_refuse, g_refuse_all;
static int  g_loads;
static const char *g_ver = "1";

static void  *c_data(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? g_m.batt : id == RETRO_MEMORY_RTC ? g_m.clock : NULL; }
static size_t c_msize(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? sizeof g_m.batt : id == RETRO_MEMORY_RTC ? sizeof g_m.clock : 0; }
static void   c_info(struct retro_system_info *i) { memset(i, 0, sizeof *i); i->library_name = "Fake"; i->library_version = g_ver; }
static size_t c_size(void) { return sizeof g_m; }
static bool   c_ser(void *d, size_t n) { memcpy(d, &g_m, n); return true; }
static bool   c_unser(const void *d, size_t n)
{
	g_loads++;
	if (g_refuse || g_refuse_all) {
		g_refuse = false;
		memset(g_m.batt, 0xEE, sizeof g_m.batt);
		memset(g_m.clock, 0x0E, sizeof g_m.clock);
		memset(g_m.ram, 0xEE, sizeof g_m.ram);
		return false;
	}
	memcpy(&g_m, d, n);
	return true;
}
static void   c_pad(unsigned port, unsigned dev) { (void)port; (void)dev; }
static diatom_core g_core = {
	.set_controller_port_device = c_pad,
	.get_memory_data = c_data, .get_memory_size = c_msize, .get_system_info = c_info,
	.serialize_size = c_size, .serialize = c_ser, .unserialize = c_unser,
};

static char g_dir[200], g_srm[230], g_rtc[230], g_state[230], g_kept[240];

static int  get(const char *p) { FILE *f = fopen(p, "rb"); int v = f ? fgetc(f) : -1; if (f) fclose(f); return v; }
static bool tmp_left(const char *p) { char t[250]; snprintf(t, sizeof t, "%s.tmp", p); return access(t, F_OK) == 0; }
static void ticks(void) { for (int i = 0; i < 1000; i++) diatom_save_tick(); }
/* The clock's base is a little-endian time: 1970, never one that is ahead. */
static void game(int batt, int clock)
{
	memset(g_m.batt, batt, sizeof g_m.batt);
	memset(g_m.clock, 0, sizeof g_m.clock);
	g_m.clock[0] = (uint8_t)clock;
}

/* A game whose battery (1) and clock (2) are on the card. */
static void start(void)
{
	unlink(g_srm); unlink(g_rtc); unlink(g_state); unlink(g_kept);
	g_bad_sync = g_bad_close = false; g_refuse = g_refuse_all = false; g_ver = "1";
	game(0, 0);
	diatom_save_init(&g_core, g_dir, "g.gbc");
	game(1, 2);
	CHECK(diatom_save_now() && get(g_srm) == 1 && get(g_rtc) == 2, "a good card: saved");
}

static void test_card(atomic_bool *bad)
{
	int n;

	/* the battery, through the writer thread */
	start(); *bad = true;
	game(3, 2);
	CHECK(!diatom_save_now(), "battery: a failed write is not a save");
	CHECK(get(g_srm) == 1 && !tmp_left(g_srm), "battery: the old save stays, no .tmp");
	n = g_syncs; ticks();
	CHECK(g_syncs == n, "battery: the frames after it do not hammer the card");
	CHECK(!diatom_save_now() && g_syncs == n + 1, "battery: unchanged since, and still unsaved");
	*bad = false;
	CHECK(diatom_save_now() && get(g_srm) == 3, "battery: written once the card takes it");
	n = g_syncs;
	CHECK(diatom_save_now() && g_syncs == n, "battery: and then it is saved");

	/* a pause's write that failed, found by the exit */
	*bad = true; game(4, 2); n = g_syncs;
	diatom_save_kick();
	while (g_syncs == n) usleep(1000);
	diatom_save_now();
	*bad = false;
	diatom_save_shutdown();
	CHECK(get(g_srm) == 4, "battery: the exit writes what the pause could not");

	/* the clock, written on the frame thread */
	start(); *bad = true;
	game(1, 5); n = g_syncs; ticks();
	CHECK(g_syncs == n + 1, "clock: tried once, not every frame");
	CHECK(get(g_rtc) == 2 && !tmp_left(g_rtc), "clock: the old one stays, no .tmp");
	CHECK(!diatom_save_now(), "clock: a failed write is not a save");
	*bad = false;
	diatom_save_shutdown();
	CHECK(get(g_rtc) == 5, "clock: written at the exit");

	/* a state */
	start();
	CHECK(diatom_state_save(&g_core, g_state), "state: saved");
	*bad = true; game(1, 2); memset(g_m.ram, 9, sizeof g_m.ram);
	CHECK(!diatom_state_save(&g_core, g_state) && !tmp_left(g_state), "state: a failed write is not a save");
	*bad = false; memset(g_m.ram, 7, sizeof g_m.ram);
	CHECK(diatom_state_load(&g_core, g_state) && g_m.ram[0] == 0, "state: the old one stays");
	diatom_save_shutdown();
}

static bool intact(void) { return g_m.batt[0] == 6 && g_m.batt[63] == 6 && g_m.clock[0] == 7 && g_m.clock[7] == 0; }

static void test_refused(void)
{
	start();
	CHECK(diatom_state_save(&g_core, g_state), "refused: a state to load");
	game(6, 7);                       /* played on, not yet on the card */
	g_refuse = true; g_loads = 0;
	CHECK(!diatom_state_load(&g_core, g_state) && g_loads == 1, "refused: said so, asked once");
	CHECK(intact(), "refused: battery and clock as before, unsaved play included");
	ticks();
	CHECK(diatom_save_now() && get(g_srm) == 6 && get(g_rtc) == 7, "refused: the game's own save reaches the card");

	/* the kept one is tried next, and refused as well */
	CHECK(diatom_state_save(&g_core, g_kept), "refused: a kept one");
	g_refuse_all = true; g_loads = 0;
	CHECK(!diatom_state_load(&g_core, g_state) && g_loads == 2 && intact(), "refused: both, still as before");

	/* another version's, whose rollback is refused too */
	g_ver = "2"; unlink(g_kept); g_loads = 0;
	CHECK(!diatom_state_load(&g_core, g_state) && g_loads == 2 && intact(), "refused: the rollback too, still as before");
	g_ver = "1"; g_refuse_all = false;

	/* in a running game the whole machine goes back (TortOS plorpos-o9lo) */
	game(6, 7); memset(g_m.ram, 5, sizeof g_m.ram); g_refuse = true; g_loads = 0;
	CHECK(!diatom_state_load_live(&g_core, g_state) && g_loads == 2 && intact() && g_m.ram[0] == 5 && g_m.ram[99] == 5,
	      "refused in play: the game is as it was");
	CHECK(diatom_state_load_live(&g_core, g_state) && g_m.batt[0] == 1 && g_m.ram[0] != 5, "taken in play");

	CHECK(diatom_state_load(&g_core, g_state) && g_m.batt[0] == 1 && g_m.clock[0] == 2, "taken: the state's own battery and clock");
	game(6, 7);
	diatom_save_shutdown();
	CHECK(get(g_srm) == 6 && get(g_rtc) == 7, "refused: nothing of it at the exit");
}

/* A clock dated ahead, and a card that takes the copy of it but not the game's new one (TortOS plorpos-o9lo). */
static void test_ahead(void)
{
	const uint64_t later = (uint64_t)time(NULL) + 86400;
	char block[240], ahead[280];
	uint8_t b[8] = { 0 };
	FILE *f;

	start();
	diatom_save_shutdown();
	snprintf(block, sizeof block, "%s.tmp", g_rtc);
	snprintf(ahead, sizeof ahead, "%s.ahead.%llu", g_rtc, (unsigned long long)later);
	CHECK((f = fopen(g_rtc, "wb")) && fwrite(&later, 1, 8, f) == 8 && !fclose(f), "ahead: a clock file");
	diatom_save_init(&g_core, g_dir, "g.gbc");
	diatom_save_rtc_hold();
	memset(g_m.clock, 0, sizeof g_m.clock); g_m.clock[0] = 9;    /* the game sets its clock */
	diatom_save_rtc_release();
	mkdir(block, 0700);
	CHECK(!diatom_save_now(), "ahead: the new clock does not reach the card");
	CHECK((f = fopen(g_rtc, "rb")) && fread(b, 1, 8, f) == 8 && !fclose(f) && !memcmp(b, &later, 8), "ahead: the old one is still there");
	rmdir(block);
	diatom_save_shutdown();
	CHECK(get(g_rtc) == 9 && access(ahead, F_OK) == 0, "ahead: written at the exit, the old one kept");
}

/* The sum in a state's header (TortOS plorpos-287p), at 59-62, with a 1 before it. */
#define SUMMED 58
#define HEAD   112
static size_t g_len;
static uint8_t g_file[4096];

static void state_read(void) { FILE *f = fopen(g_state, "rb"); g_len = f ? fread(g_file, 1, sizeof g_file, f) : 0; if (f) fclose(f); }
static void state_put(void) { FILE *f = fopen(g_state, "wb"); if (f) { fwrite(g_file, 1, g_len, f); fclose(f); } }
static bool load(void) { g_loads = 0; return diatom_state_load(&g_core, g_state); }

static void sum_put(void)
{
	uint64_t x = 0xcbf29ce484222325ull;

	g_file[SUMMED] = 1;
	memset(g_file + SUMMED + 1, 0, 4);
	for (size_t i = 0; i < g_len; i++) x = (x ^ g_file[i]) * 0x100000001b3ull;
	x ^= x >> 32;
	for (int i = 0; i < 4; i++) g_file[SUMMED + 1 + i] = (uint8_t)(x >> 8 * i);
}

static void test_damaged(void)
{
	uint8_t good[sizeof g_file], sum[4];
	int     taken = 0, was = 0;
	size_t  i, n;

	start();
	for (i = 0; i < sizeof g_m.ram; i++) g_m.ram[i] = (uint8_t)(i * i);     /* so that LZ4 leaves some of it as it is */
	CHECK(diatom_state_save(&g_core, g_state), "damaged: a state");
	state_read();
	n = g_len;
	memcpy(good, g_file, n);
	memcpy(sum, g_file + SUMMED + 1, 4);
	sum_put();
	CHECK(n > HEAD && good[SUMMED] == 1 && !memcmp(sum, g_file + SUMMED + 1, 4), "damaged: the sum is in the header");
	CHECK(!strcmp((char *)good + 16, "Fake") && !strcmp((char *)good + 80, "1"), "damaged: and an older Diatom reads that header as it did");
	CHECK(load(), "damaged: not this one");

	for (i = 0; i < n; i++) {
		if (i == SUMMED) continue;                  /* without its mark it is an old state: whole, and it loads */
		for (int bit = 0; bit < 8; bit++) {
			memcpy(g_file, good, n);
			g_file[i] ^= (uint8_t)(1 << bit);
			state_put();
			taken += load() || g_loads;
		}
		unlink(g_kept);
	}
	CHECK(taken == 0, "damaged: one bit wrong anywhere, and the core never sees it");

	/* states from before the sum */
	memcpy(g_file, good, n);
	memset(g_file + SUMMED, 0, 5);
	state_put();
	CHECK(load(), "old: loads as ever");
	for (i = HEAD; i < n; i++) {
		g_file[i] ^= 1; state_put(); was += load(); g_file[i] ^= 1;
	}
	CHECK(was > 0, "old: and damage in one can go unseen, so the test above means something");

	/* raw, as written when there is no memory for LZ4 */
	memcpy(g_file, good, HEAD);
	g_file[8] = 1;
	memcpy(g_file + HEAD, &g_m, sizeof g_m);
	g_len = HEAD + sizeof g_m;
	sum_put(); state_put();
	CHECK(load(), "raw: loads");
	g_file[HEAD + 70] ^= 1; state_put();
	CHECK(!load() && !g_loads, "raw: a damaged one does not");

	/* a good kept one, and a damaged one in the slot: the kept one comes back, and nothing damaged takes its place */
	memcpy(g_file, good, n); g_len = n; state_put();
	rename(g_state, g_kept);
	g_file[n - 1] ^= 1; state_put();
	g_refuse_all = true;
	CHECK(!load() && g_loads == 1, "kept: only the whole one is tried");
	g_refuse_all = false;
	CHECK(diatom_state_save(&g_core, g_state), "kept: the next save");
	{ FILE *f = fopen(g_kept, "rb"); g_len = f ? fread(g_file, 1, sizeof g_file, f) : 0; if (f) fclose(f); }
	CHECK(g_len == n && !memcmp(g_file, good, n), "kept: still the good one");
	diatom_save_shutdown();
}

/* What the launcher finds to tell the player (TortOS plorpos-0spp.67). */
static bool told(const char *want)
{
	char l[700] = "", all[700] = "";
	FILE *f = fopen(NOTSAVED_FILE, "r");

	if (f) { if (!fgets(l, sizeof l, f)) l[0] = 0; fclose(f); }
	unlink(NOTSAVED_FILE);
	if (*want) snprintf(all, sizeof all, "%s %s\n", want, want[1] == 't' ? g_state : g_srm);
	return !strcmp(l, all);
}

static void test_told(void)
{
	start();
	unlink(NOTSAVED_FILE);
	CHECK(diatom_state_save(&g_core, g_state) && told(""), "told: nothing when it is saved");
	state_read();
	memcpy(g_file + 2048, g_file, g_len);

	g_full = true;
	CHECK(!diatom_state_save(&g_core, g_state) && told("state full"), "told: a state, the card full");
	g_m.ram[0]++;
	CHECK(diatom_state_save_lazy(&g_core, g_state), "told: an exit's, written behind");
	diatom_state_wait();
	CHECK(told("state full") && !tmp_left(g_state), "told: that one too");
	g_full = false; state_read();
	CHECK(!memcmp(g_file + 2048, g_file, g_len), "told: the older state is still there, whole");

	g_bad_sync = true;
	CHECK(!diatom_state_save(&g_core, g_state) && told("state error"), "told: a card that fails");
	g_bad_sync = false;

	g_full = true; game(7, 2);
	CHECK(!diatom_save_now() && told("save full"), "told: the game's own save");
	game(8, 2);
	CHECK(!diatom_save_now() && told(""), "told: once, not at every try");
	g_full = false;
	CHECK(diatom_save_now() && get(g_srm) == 8 && told(""), "told: written when there is room");
	g_full = true; game(9, 2);
	CHECK(!diatom_save_now() && told("save full"), "told: and again the next time");
	diatom_save_shutdown();
	CHECK(told("save full") && get(g_srm) == 8, "told: and when the game ends without it");

	g_full = false; start(); game(1, 2);
	CHECK(diatom_save_now(), "told: again, saved");
	g_full = true; game(2, 2);
	CHECK(!diatom_state_save(&g_core, g_state), "told: a state and the save before it");
	{
		char l[700] = "", m[700] = "";
		FILE *f = fopen(NOTSAVED_FILE, "r");

		CHECK(f && fgets(l, sizeof l, f) && fgets(m, sizeof m, f) && !strncmp(l, "save ", 5) && !strncmp(m, "state ", 6),
		      "told: both are said");
		if (f) fclose(f);
		unlink(NOTSAVED_FILE);
	}
	diatom_save_shutdown();
	g_full = false;
}

/* The whole of it, and it stays. */
static bool lines(const char *want)
{
	char all[2000];
	FILE *f = fopen(NOTSAVED_FILE, "r");
	size_t n = f ? fread(all, 1, sizeof all - 1, f) : 0;

	all[n] = '\0';
	if (f) fclose(f);
	return !strcmp(all, want) && (f != NULL) == (*want != '\0');   /* an empty one is a notice too, to the launcher */
}

/* Written after all, before the launcher has read that it was not (pdroid-ru5.9): only that file's line goes. */
static void test_untold(void)
{
	char other[260], want[1400];

	snprintf(other, sizeof other, "%s/g.state2.state", g_dir);
	start();
	unlink(NOTSAVED_FILE);
	g_bad_sync = true; game(2, 3);
	CHECK(!diatom_state_save(&g_core, g_state) && !diatom_state_save(&g_core, other), "untold: the save, its clock and two states fail");
	snprintf(want, sizeof want, "save error %s\nsave error %s\nstate error %s\nstate error %s\n", g_rtc, g_srm, g_state, other);
	CHECK(lines(want), "untold: all four are said");
	g_bad_sync = false;
	CHECK(diatom_save_now() && get(g_srm) == 2, "untold: the save and the clock get there");
	snprintf(want, sizeof want, "state error %s\nstate error %s\n", g_state, other);
	CHECK(lines(want), "untold: the states are still said");
	g_bad_sync = true;
	CHECK(!diatom_state_save(&g_core, g_state), "untold: one of them fails again");
	g_bad_sync = false;
	CHECK(diatom_state_save_lazy(&g_core, g_state), "untold: and is then written behind");
	diatom_state_wait();
	snprintf(want, sizeof want, "state error %s\n", other);
	CHECK(lines(want), "untold: both its lines are gone, the other state's is not");
	CHECK(diatom_state_save(&g_core, other) && lines(""), "untold: the last one: no file");

	g_bad_sync = true; game(4, 3);
	CHECK(!diatom_save_now(), "untold: a save that fails");
	g_bad_sync = false;
	diatom_save_shutdown();
	CHECK(get(g_srm) == 4 && lines(""), "untold: and is written at the exit");
	unlink(other);
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");

	snprintf(g_dir, sizeof g_dir, "%s/diatom-savefail.XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(g_dir)) { perror(g_dir); return 1; }
	snprintf(g_srm, sizeof g_srm, "%s/g.srm", g_dir);
	snprintf(g_rtc, sizeof g_rtc, "%s/g.rtc", g_dir);
	snprintf(g_state, sizeof g_state, "%s/g.state", g_dir);
	snprintf(g_kept, sizeof g_kept, "%s.kept", g_state);

	test_card(&g_bad_sync);
	test_card(&g_bad_close);
	test_refused();
	test_ahead();
	test_damaged();
	test_told();
	test_untold();
	unlink(NOTSAVED_FILE);

	{ char cmd[240]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); if (system(cmd)) {} }
	if (failures) { printf("savefail: %d FAILED\n", failures); return 1; }
	printf("savefail: ok\n");
	return 0;
}
