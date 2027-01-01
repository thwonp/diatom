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
static atomic_bool g_bad_sync, g_bad_close;
static atomic_int  g_syncs, g_synced_fd = -1;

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
static diatom_core g_core = {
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

	{ char cmd[240]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); if (system(cmd)) {} }
	if (failures) { printf("savefail: %d FAILED\n", failures); return 1; }
	printf("savefail: ok\n");
	return 0;
}
