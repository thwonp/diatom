/* SPDX-License-Identifier: MIT */
/* Cross-version state loading (src/save.c, STATE_COMPAT): against a fake core
 * that records what it was handed. Covers the header decision (same version,
 * refused mismatch, allowlisted mismatch), the size window, rollback after a
 * refused load, the toast line, and the `.loading` marker's whole life - set
 * during the attempt, gone after it, and acted on at the next start when the
 * attempt never returned (a forked child dies inside unserialize). */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "diatom.h"
#include "cheevos.h"
#include "lz4.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("  FAIL: "); printf(__VA_ARGS__); \
	printf("\n        at %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- what save.c links against ------------------------------------------- */
static char g_proto[256];
static int  g_resets, g_cheevo_resets;
void diatom_port_log(diatom_log_level l, const char *m) { (void)l; (void)m; }
void diatom_disk_close(diatom_core *c) { (void)c; }
void diatom_cheevos_runtime_reset(void) { g_cheevo_resets++; }
void diatom_proto_send(const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt); vsnprintf(g_proto, sizeof g_proto, fmt, ap); va_end(ap);
}

/* A state its header rules out: not a word, but on Android it is kept, and that is said. */
#if defined(PLATFORM_ANDROID)
#define RULED_OUT_SAID !strncmp(g_proto, "NOTICE\tcode=state_kept\t", 23)
#else
#define RULED_OUT_SAID !g_proto[0]
#endif

/* ---- the fake core -------------------------------------------------------- */
#define SZ 1000
static const char *g_name = "PokeDaisy", *g_ver = "1.7.0-beta-desktop";
static uint8_t g_mem[9000000];       /* the "machine" (first SZ bytes unless g_size says more) */
static uint8_t g_last[9000000];     /* what unserialize was last handed */
static size_t  g_last_n, g_want = SZ;
static size_t  g_size = SZ;
static bool    g_accept = true, g_corrupt_on_refuse;
static bool    g_crash_inside;     /* _exit() from inside unserialize */
static bool    g_marker_seen;      /* the marker existed during unserialize */
static bool    g_serialize_fails;
static int     g_bios = -1;         /* >= 0: takes only states whose first byte has this bit 0 (a DS core and its BIOS) */
static char    g_marker_path[1200];
static int     g_unserializes;

static void c_info(struct retro_system_info *i)
{
	memset(i, 0, sizeof *i);
	i->library_name = g_name; i->library_version = g_ver;
}
static void   c_reset(void) { g_resets++; memset(g_mem, 0, SZ); }
static size_t c_size(void) { return g_size; }
static bool   c_ser(void *d, size_t n) { if (g_serialize_fails || n < g_size) return false; memcpy(d, g_mem, g_size); return true; }
static bool   c_unser(const void *d, size_t n)
{
	g_unserializes++;
	if (n <= sizeof g_last) { memcpy(g_last, d, n); g_last_n = n; }
	if (g_marker_path[0]) g_marker_seen = access(g_marker_path, F_OK) == 0;
	if (g_crash_inside) _exit(42);
	if (!g_accept && g_unserializes % 2 == 1) {          /* the attempt, not the rollback */
		if (g_corrupt_on_refuse) memset(g_mem, 0xEE, SZ);  /* a partial write */
		return false;
	}
	if (g_bios >= 0 && (((const uint8_t *)d)[0] & 1) != g_bios) return false;
	if (n != g_want) return false;
	memcpy(g_mem, d, n < sizeof g_mem ? n : sizeof g_mem);
	return true;
}
static bool c_unser_never(const void *d, size_t n) { (void)d; (void)n; g_unserializes++; return false; }
static diatom_core g_core;

/* ---- helpers -------------------------------------------------------------- */
struct hdr { char magic[8]; uint32_t version, payload; char name[64], ver[32]; };

static char g_dir[256], g_state[300], g_unload[320];

static void put_state(const char *name, const char *ver, uint32_t payload, uint8_t fill)
{
	struct hdr h; uint8_t *p = malloc(payload ? payload : 1);
	FILE *f = fopen(g_state, "wb");
	memset(&h, 0, sizeof h);
	memcpy(h.magic, "DIATOMST", 8); h.version = 1; h.payload = payload;   /* raw */
	snprintf(h.name, sizeof h.name, "%s", name); snprintf(h.ver, sizeof h.ver, "%s", ver);
	memset(p, fill, payload);
	fwrite(&h, sizeof h, 1, f); fwrite(p, 1, payload, f); fclose(f); free(p);
}

/* Format 2: the payload as one LZ4 block to the end of the file. */
static void put_state_lz4(const char *name, const char *ver, uint32_t payload, uint8_t fill)
{
	struct hdr h; uint8_t *p = malloc(payload), *z = malloc(LZ4_compressBound(payload));
	int zn; FILE *f = fopen(g_state, "wb");
	memset(&h, 0, sizeof h);
	memcpy(h.magic, "DIATOMST", 8); h.version = 2; h.payload = payload;
	snprintf(h.name, sizeof h.name, "%s", name); snprintf(h.ver, sizeof h.ver, "%s", ver);
	memset(p, fill, payload);
	zn = LZ4_compress_default((char *)p, (char *)z, payload, LZ4_compressBound(payload));
	fwrite(&h, sizeof h, 1, f); fwrite(z, 1, zn, f); fclose(f); free(p); free(z);
}

static void fresh(void)
{
	memset(g_mem, 0x11, SZ);
	g_name = "PokeDaisy"; g_ver = "1.7.0-beta-desktop";
	g_size = SZ; g_want = SZ; g_accept = true; g_corrupt_on_refuse = false; g_crash_inside = false;
	g_serialize_fails = false; g_marker_seen = false; g_unserializes = 0; g_resets = 0;
	g_cheevo_resets = 0; g_proto[0] = 0; g_bios = -1;
	unlink(g_state); unlink(g_unload);
	snprintf(g_marker_path, sizeof g_marker_path, "%s.loading", g_state);
	unlink(g_marker_path);
}
static bool mem_is(uint8_t v) { for (int i = 0; i < SZ; i++) if (g_mem[i] != v) return false; return true; }
static bool exists(const char *p) { return access(p, F_OK) == 0; }

/* ---- a state the core refused is kept (plorpos-0spp.53) --------------------
 * A "BIOS" of 0 or 1 and states whose bytes carry it. A picture is a one-byte
 * file holding its state's fill, so each check sees the picture followed. */
static char g_bmp[300], g_kept[330], g_kbmp[330];

static void put_byte(const char *p, int v) { FILE *f = fopen(p, "wb"); fputc(v, f); fclose(f); }
static int  get_byte(const char *p) { FILE *f = fopen(p, "rb"); int v = f ? fgetc(f) : -1; if (f) fclose(f); return v; }
static int  files_in_dir(void)
{
	char cmd[400]; int n = -1; FILE *f;
	snprintf(cmd, sizeof cmd, "ls -A %s | wc -l", g_dir);
	if ((f = popen(cmd, "r"))) { if (fscanf(f, "%d", &n) != 1) n = -1; pclose(f); }
	return n;
}
/* The game from RUN to EXIT: loaded or not, played on to `fill`, saved, and the launcher's picture after it. */
static bool session(int bios, uint8_t fill, bool lazy)
{
	bool r;
	g_bios = bios; g_proto[0] = 0;
	memset(g_mem, 0x10 | bios, SZ);
	diatom_save_init(&g_core, g_dir, "g.nds");
	r = diatom_state_load(&g_core, g_state);
	if (fill) {
		memset(g_mem, fill, SZ);
		if (lazy) diatom_state_save_lazy(&g_core, g_state); else diatom_state_save(&g_core, g_state);
		put_byte(g_bmp, fill);
		diatom_state_wait();
	}
	return r;
}

static void test_kept(void)
{
	int i;

	snprintf(g_bmp, sizeof g_bmp, "%s/g.auto.bmp", g_dir);
	snprintf(g_kept, sizeof g_kept, "%s.kept", g_state);
	snprintf(g_kbmp, sizeof g_kbmp, "%s.kept", g_bmp);

	for (i = 0; i < 2; i++) {                 /* both ways round, plain and lazy exit */
		int A = i, B = !i;
		uint8_t a1 = 0x20 | A, a2 = 0x40 | A, b1 = 0x30 | B, b2 = 0x50 | B;

		fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
		CHECK(!session(A, a1, i) && !g_proto[0], "first play: nothing to load, nothing said");
		CHECK(!session(B, b1, i) && !strncmp(g_proto, "NOTICE\tcode=state_kept\t", 23), "BIOS changed: refused, said");
		CHECK(exists(g_kept) && get_byte(g_kbmp) == a1 && get_byte(g_bmp) == b1, "the exit save kept the old state and its picture");
		CHECK(session(B, 0, i) && mem_is(b1) && !g_proto[0] && exists(g_kept), "same BIOS again: the new state, the kept one stays");
		CHECK(session(A, 0, i) && mem_is(a1) && !g_proto[0], "BIOS changed back: the old state loads, nothing said");
		CHECK(get_byte(g_bmp) == a1 && get_byte(g_kbmp) == b1, "...and the pictures changed places with the states");
		CHECK(session(A, a2, i) && session(B, 0, i) && mem_is(b1) && get_byte(g_bmp) == b1, "and the other one after the next change");
		CHECK(session(B, b2, i) && session(A, 0, i) && mem_is(a2) && get_byte(g_bmp) == a2, "each BIOS goes on from its own state");
		CHECK(files_in_dir() == 4, "one kept state and its picture, no more (%d files)", files_in_dir());
	}

	/* a crash between the refusal and the exit: the slot is as it was */
	fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
	session(0, 0x20, false); session(1, 0, false);
	CHECK(exists(g_state) && get_byte(g_bmp) == 0x20 && !exists(g_kept), "refused and never saved over: nothing moved");
	CHECK(session(0, 0, false) && mem_is(0x20), "...and it loads with its BIOS back");
	/* a refusal is forgotten with its game: an ordinary save is an ordinary save */
	CHECK(session(0, 0x22, false) && !exists(g_kept), "no kept file without a refusal");

	/* power lost between the move and the write: only the kept one is there */
	session(1, 0x31, false); unlink(g_state);
	CHECK(session(0, 0, false) && mem_is(0x22) && exists(g_state) && !exists(g_kept) && get_byte(g_bmp) == 0x22,
	      "no state, only a kept one that fits: it takes the slot back");

	/* neither fits (other BIOS files again): the newer refused one is the one kept */
	fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
	session(0, 0x20, false); session(1, 0x21, false);
	g_name = "PokeDaisy"; g_accept = true;
	diatom_save_init(&g_core, g_dir, "g.nds"); g_bios = 2; g_proto[0] = 0;
	CHECK(!diatom_state_load(&g_core, g_state) && g_proto[0], "neither fits: refused, said once");
	memset(g_mem, 0x12, SZ);
	CHECK(diatom_state_save(&g_core, g_state) && exists(g_kept), "saved, the refused one kept");
	CHECK(session(1, 0, false) && mem_is(0x21), "the newer refused state is the kept one");

	/* the save fails (the directory has gone read-only): the slot is as it was, still guarded */
	if (geteuid() != 0) {
		fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
		session(0, 0x20, false); session(1, 0, false);
		{ char t[330]; snprintf(t, sizeof t, "%s.tmp", g_state); mkdir(t, 0755);
		  memset(g_mem, 0x21, SZ);
		  CHECK(!diatom_state_save(&g_core, g_state) && exists(g_state) && get_byte(g_bmp) == 0x20 && !exists(g_kept), "a failed save puts the old state back");
		  rmdir(t); }
		CHECK(diatom_state_save(&g_core, g_state) && exists(g_kept), "...and the next one keeps it");
	}

	/* a damaged state is not worth keeping, nor one whose header rules it out */
	fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
	put_byte(g_state, 1); session(0, 0x20, false);
	CHECK(!exists(g_kept), "a damaged state is not kept");
#if defined(PLATFORM_ANDROID)
	{
		const char *name = g_name;

		/* native PICO-8's is, and said, but never in place of one kept already (pdroid-0v3.10) */
		g_name = "PICO-8 (native)";
		put_state(g_name, g_ver, SZ, 0x22);
		if (truncate(g_state, 400)) {}
		CHECK(!session(-1, 0x23, false) && RULED_OUT_SAID && exists(g_kept), "native PICO-8: a damaged one is kept, and said");
		unlink(g_kept); unlink(g_kbmp);
		put_state(g_name, g_ver, SZ, 0x24);
		CHECK(rename(g_state, g_kept) == 0, "native PICO-8: a good one kept");
		put_state(g_name, g_ver, SZ, 0x22);
		if (truncate(g_state, 400)) {}
		CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x24), "native PICO-8: the kept one loads in place of a damaged one");
		g_name = name;
	}
#endif
#if !defined(PLATFORM_ANDROID)
	fresh(); put_state("OtherCore", "1", SZ, 0x20); session(0, 0x20, false);
	CHECK(!exists(g_kept), "another core's state is not kept");
#endif
	unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
}

static _Atomic int g_fsync_errno;    /* what fsync fails with; 0: it works */
static _Atomic int g_fsync_times;    /* and how often; 0: always */
static int fsync_fails(void)
{
	int e = g_fsync_errno;

	if (e && g_fsync_times && !--g_fsync_times) g_fsync_errno = 0;
	if (e) errno = e;
	return e;
}

#if defined(PLATFORM_ANDROID)
/* ---- the lock the launcher asks, and a crash while a file is written (pdroid-e3k.61) ---- */
static _Atomic bool g_slow;          /* a write does not end while this is set */
static _Atomic int  g_syncs, g_syncs_noted;

/* What the launcher reads: ' ' free, '-' held, 'w' held and a file is being written; *pid whose. */
static char lock_note(int *pid)
{
	char p[300], b[16] = "";
	int  fd;

	snprintf(p, sizeof p, "%s/saving", getenv("TMPDIR"));
	if ((fd = open(p, O_RDWR)) < 0) return ' ';
	if (flock(fd, LOCK_EX | LOCK_NB) == 0) { close(fd); return ' '; }
	if (pread(fd, b, sizeof b - 1, 0) < 11) b[10] = '?';
	close(fd);
	if (pid) *pid = atoi(b);
	return b[10];
}
int fsync(int fd)
{
	while (g_slow) usleep(1000);
	g_syncs++;
	g_syncs_noted += lock_note(NULL) == 'w';
	if (fsync_fails()) return -1;
	return (int)syscall(SYS_fsync, fd);
}
/* The save's rename and sync: with the slot empty, the launcher must not think nothing is written. */
static bool g_watch;
static int  g_uncovered;
void sync(void)
{
	if (g_watch && access(g_state, F_OK) != 0 && lock_note(NULL) != 'w') g_uncovered++;
	syscall(SYS_sync);
}
static void *unslow(void *ms) { usleep((useconds_t)(intptr_t)ms * 1000); g_slow = false; return NULL; }
static void *saves(void *path) { diatom_state_save(&g_core, path); return NULL; }

static void test_saving(void)
{
	int pid = 0, i, st;
	pthread_t t;
	pid_t c;

	fresh();
	diatom_state_save(&g_core, g_state);
	for (i = 0; i < 20; i++) {       /* from the return on, whether the thread has run or not */
		g_slow = true;
		diatom_state_save_lazy(&g_core, g_state);
		CHECK(lock_note(&pid) == 'w' && pid == (int)getpid(), "saving: the lazy save returns, and it is held, noted and ours");
		g_slow = false;
		diatom_state_wait();
	}
	CHECK(g_syncs > 20 && g_syncs_noted == g_syncs, "saving: noted in %d of %d writes", g_syncs_noted, g_syncs);
	CHECK(lock_note(NULL) == ' ', "saving: free afterwards");
	diatom_saving_hold();
	CHECK(lock_note(NULL) == '-', "saving: held over the EXIT, nothing being written");
	diatom_saving_release();
	CHECK(lock_note(NULL) == ' ', "saving: and let go");

	/* the process dies as :game does, after the wait: the write that was on its way is on the card, */
	fresh(); memset(g_mem, 0x31, SZ); diatom_state_save(&g_core, g_state);
	if ((c = fork()) == 0) {
		memset(g_mem, 0x32, SZ);
		g_slow = true;
		diatom_state_save_lazy(&g_core, g_state);
		pthread_create(&t, NULL, unslow, (void *)(intptr_t)300);
		diatom_save_crash_wait();
		kill(getpid(), SIGKILL);
	}
	waitpid(c, &st, 0);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x32), "crash: the state being written is whole");
	/* and one that only begins then never touches the good one */
	if ((c = fork()) == 0) {
		memset(g_mem, 0x33, SZ);
		diatom_save_crash_wait();
		pthread_create(&t, NULL, saves, g_state);
		usleep(200 * 1000);
		kill(getpid(), SIGKILL);
	}
	waitpid(c, &st, 0);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x32), "crash: no new write over the good one");
}

/* ---- another core's state is kept, and comes back with its core (pdroid-e3k.32) ---- */
static void test_foreign(void)
{
	int lazy;

	for (lazy = 0; lazy < 2; lazy++) {
		fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
		put_state("OtherCore", "1", SZ, 0x20); put_byte(g_bmp, 0x20);
		g_watch = true; g_uncovered = 0;
		CHECK(!session(-1, 0x21, lazy) && !strncmp(g_proto, "NOTICE\tcode=state_kept\t", 23), "foreign: not loaded, and said");
		g_watch = false;
		CHECK(!g_uncovered, "foreign: noted as a write while the slot is empty");
		CHECK(exists(g_kept) && get_byte(g_kbmp) == 0x20, "foreign: the exit save kept it, with its picture");
		CHECK(session(-1, 0, lazy) && mem_is(0x21) && exists(g_kept), "foreign: this core's own state from then on");
		{ const char *was = g_name; g_name = "OtherCore"; const char *v = g_ver; g_ver = "1";
		  CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x20), "foreign: its own core again: it is back");
		  g_name = was; g_ver = v; }
		CHECK(exists(g_kept), "foreign: and the other one is the kept one now");
	}
	fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
	put_state("OtherCore", "1", SZ, 0x20);
	if (truncate(g_state, 400)) {}
	CHECK(!session(-1, 0x21, false) && !exists(g_kept), "foreign: a damaged one is not kept");

	/* no room for the new state: the other core's is back in its slot */
	for (lazy = 0; lazy < 2; lazy++) {
		struct rlimit was, small;

		fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
		put_state("OtherCore", "1", SZ, 0x20); put_byte(g_bmp, 0x20);
		CHECK(!session(-1, 0, lazy), "full: not loaded");
		signal(SIGXFSZ, SIG_IGN);
		getrlimit(RLIMIT_FSIZE, &was); small = was; small.rlim_cur = 100;
		setrlimit(RLIMIT_FSIZE, &small);
		if (lazy) { diatom_state_save_lazy(&g_core, g_state); diatom_state_wait(); }
		else CHECK(!diatom_state_save(&g_core, g_state), "full: the save says so");
		setrlimit(RLIMIT_FSIZE, &was);
		CHECK(exists(g_state) && !exists(g_kept) && get_byte(g_bmp) == 0x20 && !exists(g_kbmp), "full: the old state and its picture are back");
		{ const char *n = g_name, *v = g_ver; g_name = "OtherCore"; g_ver = "1";
		  CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x20), "full: ...and whole");
		  g_name = n; g_ver = v; }
	}
	unlink(g_bmp); unlink(g_kept); unlink(g_kbmp);
}
#else
/* The lock the launcher asks while a state is on its way (TortOS plorpos-0spp.60). */
static bool lock_held(void)
{
	int fd = open("/tmp/diatom.saving", O_RDWR), r = fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0;

	if (fd >= 0) close(fd);
	return r;
}
static _Atomic int  g_syncs, g_syncs_held;
static _Atomic bool g_slow;   /* a write does not end while this is set */
int fsync(int fd)
{
	while (g_slow) usleep(1000);
	g_syncs++;
	g_syncs_held += lock_held();
	if (fsync_fails()) return -1;
	return (int)syscall(SYS_fsync, fd);
}
#endif

/* ---- a whole state of another version and another size is kept too -----------
 * "Saturn 1" writes SZ bytes, "Saturn 2" SZ + 40; neither takes the other's. */
static void saturn(int v)
{
	g_name = "Saturn"; g_ver = v == 1 ? "1" : v == 2 ? "2" : "3";
	g_size = g_want = SZ + 40 * (v - 1);
}
static bool play(int v, uint8_t fill, bool lazy) { saturn(v); return session(-1, fill, lazy); }
static bool said(const char *code) { char b[80]; snprintf(b, sizeof b, "NOTICE\tcode=%s\t", code); return !strncmp(g_proto, b, strlen(b)); }
static void clean(void) { fresh(); unlink(g_bmp); unlink(g_kept); unlink(g_kbmp); }

static void test_kept_size(void)
{
	int lazy, i;

	for (lazy = 0; lazy < 2; lazy++) {
		clean();
		CHECK(!play(1, 0x21, lazy) && !g_proto[0], "size: first play");
		CHECK(!play(2, 0x31, lazy) && g_unserializes == 0 && said("state_kept"), "size: the new core is not asked, the player is told it is kept");
		CHECK(exists(g_kept) && get_byte(g_kbmp) == 0x21 && get_byte(g_bmp) == 0x31, "size: ...and it is, with its picture");
		CHECK(play(2, 0x32, lazy) && !g_proto[0] && get_byte(g_kbmp) == 0x21, "size: the new core goes on from its own, nothing said");
		CHECK(play(1, 0, lazy) && mem_is(0x21) && !g_proto[0] && get_byte(g_bmp) == 0x21 && get_byte(g_kbmp) == 0x32,
		      "size: the old core back: its state swaps back in, picture too");
		CHECK(play(2, 0, lazy) && mem_is(0x32), "size: and the new one's again");
		CHECK(files_in_dir() == 4, "size: one kept state and its picture (%d files)", files_in_dir());
	}

	/* never saved over: untouched; no exit state of the new core either */
	clean(); play(1, 0x21, false); play(2, 0, false);
	CHECK(exists(g_state) && !exists(g_kept) && get_byte(g_bmp) == 0x21, "size: nothing moves before a save");

	/* two that do not fit: the newer one, from the slot, is the one kept */
	clean(); play(1, 0x21, false); play(2, 0x31, false);
	CHECK(!play(3, 0x41, false) && said("state_kept"), "size: a third size");
	CHECK(play(2, 0, false) && mem_is(0x31), "size: the newer of the two was kept");

	/* the kept one fits and only its BIOS is wrong; the slot's does not fit: the kept one stays, and nobody is told otherwise */
	clean(); saturn(1); session(0, 0x20, false); session(1, 0x21, false);   /* kept: BIOS 0 */
	put_state("Saturn", "0", SZ - 40, 0x55); g_unserializes = 0; g_proto[0] = 0;
	CHECK(!session(1, 0x23, false) && said("state_compat_failed"), "size: a worse one does not take the kept one's place: said as not loaded, not as kept");
	CHECK(session(0, 0, false) && mem_is(0x20), "...and the kept one still comes back");

	/* the other way round: refused by the core beats one that does not fit */
	clean(); saturn(1); session(0, 0x20, false);
	put_state("Saturn", "0", SZ - 40, 0x55); rename(g_state, g_kept); saturn(1); session(0, 0x20, false);
	CHECK(!session(1, 0x21, false) && said("state_kept") && session(0, 0, false) && mem_is(0x20), "size: a refused one replaces a kept one that does not fit");

	/* not whole: empty, cut, a length that is not its header's; both formats */
	for (i = 0; i < 5; i++) {
		static const char *const W[] = { "empty", "cut", "too long", "no payload", "cut LZ4" };
		struct stat st;

		clean(); saturn(2);
		if (i == 4) put_state_lz4("Saturn", "1", SZ, 0x21);
		else put_state("Saturn", "1", i == 3 ? 0 : SZ, 0x21);
		stat(g_state, &st);
		if (i == 0 && truncate(g_state, 0)) {}
		if ((i == 1 || i == 4) && truncate(g_state, st.st_size - 1)) {}
		if (i == 2 && truncate(g_state, st.st_size + 1)) {}
		CHECK(!session(-1, 0x31, false) && !said("state_kept") && !exists(g_kept), "size: %s: not kept, not said to be", W[i]);
	}
	/* Yabanjin is asked: it reads an older, smaller state, or refuses it */
	for (i = 0; i < 2; i++) {
		bool ok;

		clean(); saturn(2); g_name = "Yabanjin"; put_state("Yabanjin", "1", SZ, 0x21);
		if (!i) g_want = SZ;
		ok = session(-1, 0x31, false);
		CHECK(g_unserializes && ok == !i && said("state_kept") == i && exists(g_kept) == i, "Yabanjin: %s", i ? "refused: kept" : "loaded");
	}
	/* an LZ4 one that is whole is kept */
	clean(); saturn(2); put_state_lz4("Saturn", "1", SZ, 0x21);
	CHECK(!session(-1, 0x31, false) && said("state_kept") && exists(g_kept), "size: a whole LZ4 state is kept");
	/* a damaged one never takes a good kept one's place */
	put_byte(g_state, 1);
	CHECK(!session(-1, 0x32, false) && !g_proto[0] && play(1, 0, false) && mem_is(0x21), "size: a damaged slot leaves the kept one alone");
	clean();
}

/* ---- a save newer than the resume point (plorpos-lxzb.17) -------------------
 * A core with 64 bytes of battery memory, in its state too: byte 0 of both. */
static uint8_t g_batt[64];
static size_t  g_batt_n;
static void  *b_data(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM && g_batt_n ? g_batt : NULL; }
static size_t b_size(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? g_batt_n : 0; }
static char   g_srm[300], g_slot[300], g_sbmp[300];

static void put_srm(int v) { uint8_t b[64]; FILE *f = fopen(g_srm, "wb"); memset(b, v, 64); fwrite(b, 64, 1, f); fclose(f); }

/* RUN to EXIT, in run_session_inner's order. fill 0: ends without an exit state. */
static bool batt(const char *slot, uint8_t save, uint8_t fill, bool lazy)
{
	bool r;
	g_proto[0] = 0;
	memset(g_mem, 0, SZ); memset(g_batt, 0, 64);
	diatom_save_init(&g_core, g_dir, "g.nds");
	r = diatom_state_resume(&g_core, g_state, slot);
	if (save) memset(g_batt, save, 64);
	diatom_save_shutdown();
	if (fill) {
		memset(g_mem, fill, SZ);
		if (lazy) diatom_state_save_lazy(&g_core, g_state); else diatom_state_save(&g_core, g_state);
		diatom_state_wait();
		put_byte(g_bmp, fill);
	}
	return r;
}

static void test_newer(void)
{
	int lazy;
	void  *(*gd)(unsigned) = g_core.get_memory_data;
	size_t (*gs)(unsigned) = g_core.get_memory_size;
#define NEW() do { clean(); unlink(g_srm); unlink(g_slot); unlink(g_sbmp); g_batt_n = 64; } while (0)

	snprintf(g_srm, sizeof g_srm, "%s/g.srm", g_dir);
	snprintf(g_slot, sizeof g_slot, "%s/g.2.state", g_dir);
	snprintf(g_sbmp, sizeof g_sbmp, "%s/g.2.bmp", g_dir);
	g_core.get_memory_data = b_data; g_core.get_memory_size = b_size;

	for (lazy = 0; lazy < 2; lazy++) {
		NEW();
		CHECK(!batt(g_slot, 1, 0x21, lazy) && !g_proto[0] && get_byte(g_srm) == 1, "newer: first play");
		CHECK(batt(g_slot, 0, 0x22, lazy) && !g_proto[0], "newer: the same save: resumed");
		CHECK(batt(g_slot, 2, 0x23, lazy) && batt(g_slot, 0, 0, lazy) && mem_is(0x23), "newer: saved, then quit: resumed");
		put_srm(9);
		CHECK(!batt(g_slot, 0, 0, lazy) && said("save_newer") && g_batt[0] == 9, "newer: another device's save: started from it");
		CHECK(!exists(g_state) && exists(g_slot) && get_byte(g_sbmp) == 0x23 && !exists(g_bmp), "newer: the old point and its picture are in the slot");
		CHECK(!batt(g_slot, 0, 0x31, lazy) && !g_proto[0] && batt(g_slot, 0, 0, lazy) && mem_is(0x31), "newer: played on: resumed again, nothing said");
		diatom_save_init(&g_core, g_dir, "g.nds");
		CHECK(diatom_state_load(&g_core, g_slot) && mem_is(0x23), "newer: the slot loads when the player picks it");
		diatom_save_shutdown();
	}

	/* every slot full: untouched until the next save, then .kept */
	NEW(); batt("", 1, 0x21, false); put_srm(9);
	CHECK(!batt("", 0, 0, false) && said("save_newer_kept") && exists(g_state) && !exists(g_kept), "newer: no slot: left where it is");
	CHECK(!batt("", 0, 0x31, false) && exists(g_kept) && get_byte(g_kbmp) == 0x21, "newer: ...and kept at the next save");
	unlink(g_state);
	CHECK(!batt("", 0, 0, false) && exists(g_kept), "newer: a kept one older than the save is not resumed either");

	/* a slot that is not free after all is never written over */
	NEW(); batt("", 1, 0x21, false); put_srm(9); put_byte(g_slot, 7);
	CHECK(!batt(g_slot, 0, 0, false) && said("save_newer_kept") && get_byte(g_slot) == 7, "newer: a taken slot is left alone");

	/* a state made in the game, with a save not yet on the card: they agree */
	NEW(); diatom_save_init(&g_core, g_dir, "g.nds"); memset(g_batt, 5, 64); memset(g_mem, 0x41, SZ);
	CHECK(diatom_state_save(&g_core, g_state) && get_byte(g_srm) == 5, "newer: a state puts the save on the card with it");
	diatom_save_shutdown();
	CHECK(batt(g_slot, 0, 0, false) && mem_is(0x41), "newer: ...so a crash after it resumes");
	/* the same, but saved in the game after it, then power lost */
	CHECK(batt(g_slot, 6, 0, false) && !batt(g_slot, 0, 0, false) && said("save_newer"), "newer: saved after the state, no exit state: from the save");

	/* the first .srm, after a state without one; and one that is gone */
	NEW(); batt(g_slot, 0, 0x21, false);
	CHECK(!exists(g_srm) && batt(g_slot, 0, 0, false), "newer: a game never saved: resumed");
	put_srm(9);
	CHECK(!batt(g_slot, 0, 0, false) && said("save_newer"), "newer: its first save from elsewhere: from the save");
	NEW(); batt(g_slot, 1, 0x21, false); unlink(g_srm);
	CHECK(batt(g_slot, 0, 0, false) && mem_is(0x21), "newer: the save is gone: resumed");

	/* states from before this, and games with no battery */
	NEW(); put_srm(9); put_state(g_name, g_ver, SZ, 0x21);
	CHECK(batt(g_slot, 0, 0, false) && mem_is(0x21) && !g_proto[0], "newer: a state with no hash: resumed as before");
	NEW(); g_batt_n = 0; batt(g_slot, 0, 0x21, false); put_srm(9);
	CHECK(batt(g_slot, 0, 0, false) && mem_is(0x21), "newer: not our .srm: resumed");

#if defined(PLATFORM_ANDROID)
	/* core A to B, saved in the game, and back to A: neither state is lost (pdroid-e3k.32) */
	for (lazy = 0; lazy < 2; lazy++) {
		NEW();
		g_name = "CoreA"; g_ver = "1"; batt(g_slot, 1, 0x21, lazy);
		g_name = "CoreB";
		CHECK(!batt(g_slot, 2, 0x41, lazy) && said("state_kept") && get_byte(g_kbmp) == 0x21, "swap: A's is kept while B plays and saves");
		g_name = "CoreA";
		CHECK(!batt(g_slot, 0, 0x23, lazy) && said("state_kept"), "swap: back on A, from the save");
		CHECK(exists(g_slot) && get_byte(g_sbmp) == 0x21 && exists(g_kept) && get_byte(g_kbmp) == 0x41 && get_byte(g_bmp) == 0x23,
		      "swap: A's old one in the free slot, B's kept, each with its picture");
		diatom_save_init(&g_core, g_dir, "g.nds");
		CHECK(diatom_state_load(&g_core, g_slot) && mem_is(0x21), "swap: A's old one loads");
		diatom_save_shutdown();
		CHECK(batt(g_slot, 0, 0, lazy) && mem_is(0x23), "swap: A goes on from its new one");
		g_name = "CoreB";
		CHECK(batt(g_slot, 0, 0, lazy) && mem_is(0x41), "swap: and B from its own");
	}
	/* a kept one of a third core is not moved to a slot this core could not load it from */
	NEW(); g_name = "CoreA"; g_ver = "1"; batt(g_slot, 1, 0x21, false);
	g_name = "CoreB"; batt(g_slot, 2, 0x41, false);
	g_name = "CoreC";
	CHECK(!batt(g_slot, 0, 0x51, false) && !exists(g_slot) && get_byte(g_kbmp) == 0x41, "swap: a third core: the newer one is the kept one");
#endif

	/* the card says no only at fsync: the old files stay, and nothing beside them (pdroid-40n.17) */
	{
		char stmp[330], btmp[330];
		snprintf(stmp, sizeof stmp, "%s.tmp", g_state); snprintf(btmp, sizeof btmp, "%s.tmp", g_srm);
		for (lazy = 0; lazy < 2; lazy++) {
			NEW(); batt(g_slot, 1, 0x21, lazy);
			g_fsync_errno = lazy ? EIO : ENOSPC;
			batt(g_slot, 2, 0x22, lazy);
			g_fsync_errno = lazy ? EIO : EDQUOT;
			memset(g_mem, 0x23, SZ);
			CHECK(!diatom_state_save(&g_core, g_state), "fsync: the save says so");
			g_fsync_errno = 0;
			CHECK(get_byte(g_srm) == 1 && !exists(btmp) && !exists(stmp), "fsync: the old .srm, no .tmp left");
			CHECK(batt(g_slot, 0, 0, lazy) && mem_is(0x21), "fsync: the old state, whole, and it fits the .srm");
		}
		{
			static const int none[] = { EINVAL, ENOSYS, EOPNOTSUPP };   /* a filesystem without one */
			for (int i = 0; i < 3; i++) {
				g_fsync_errno = none[i];
				CHECK(batt(g_slot, 3 + i, 0x24 + i, i & 1), "fsync: none there");
				g_fsync_errno = 0;
				CHECK(get_byte(g_srm) == 3 + i && batt(g_slot, 0, 0, i & 1) && mem_is(0x24 + i), "fsync: ...saved all the same");
			}
		}

		/* the writer's one failed: the next save has it, though the game changed nothing since */
		NEW(); batt(g_slot, 1, 0x21, false);
		diatom_save_init(&g_core, g_dir, "g.nds"); memset(g_batt, 2, 64);
		g_fsync_times = 1; g_fsync_errno = EIO;
		diatom_save_now();
		CHECK(get_byte(g_srm) == 1 && !g_fsync_errno, "fsync: refused once");
		diatom_save_shutdown();
		CHECK(get_byte(g_srm) == 2, "fsync: tried again at the exit");
	}

#if defined(PLATFORM_ANDROID)
	/* a save behind a running game (pdroid-40n.23) */
	{
		void *pic; pid_t c; int st;
#define PIC(v) (pic = malloc(1), *(uint8_t *)pic = (v), pic)
		NEW(); batt(g_slot, 1, 0x21, false);
		diatom_save_init(&g_core, g_dir, "g.nds");
		memset(g_batt, 2, 64); memset(g_mem, 0x22, SZ);
		g_slow = true;
		CHECK(diatom_state_save_behind(&g_core, g_state, PIC(0x22), 1, g_bmp), "behind: taken");
		CHECK(lock_note(NULL) == 'w' && diatom_save_writing(), "behind: noted from the return on");
		CHECK(get_byte(g_srm) == 1 && get_byte(g_bmp) == 0x21, "behind: nothing waited for, the old files still there");
		memset(g_batt, 3, 64); memset(g_mem, 0x33, SZ);       /* the game plays on */
		g_slow = false;
		diatom_state_wait();
		CHECK(lock_note(NULL) == ' ' && !diatom_save_writing(), "behind: let go");
		CHECK(get_byte(g_srm) == 2 && get_byte(g_bmp) == 0x22, "behind: the save and the picture of that moment");
		if ((c = fork()) == 0) _exit(batt(g_slot, 0, 0, false) && mem_is(0x22) && g_batt[0] == 2 ? 0 : 1);
		waitpid(c, &st, 0);
		CHECK(WIFEXITED(st) && !WEXITSTATUS(st), "behind: killed then: the state and the save agree, resumed");
		diatom_save_shutdown();

		/* the card refuses: the old ones stay, picture too */
		NEW(); batt(g_slot, 1, 0x21, false);
		diatom_save_init(&g_core, g_dir, "g.nds"); memset(g_mem, 0x22, SZ);
		g_fsync_errno = EIO;
		diatom_state_save_behind(&g_core, g_state, PIC(0x22), 1, g_bmp);
		diatom_state_wait();
		g_fsync_errno = 0;
		CHECK(get_byte(g_bmp) == 0x21, "behind: refused by the card: the old picture");
		diatom_save_shutdown();
		CHECK(batt(g_slot, 0, 0, false) && mem_is(0x21), "behind: ...and the old state");

		/* it refuses the save alone: the state belongs to the old save, and is resumed */
		NEW(); batt(g_slot, 1, 0x21, false);
		diatom_save_init(&g_core, g_dir, "g.nds"); memset(g_mem, 0x22, SZ); memset(g_batt, 2, 64);
		g_fsync_times = 1; g_fsync_errno = EIO;
		diatom_state_save_behind(&g_core, g_state, PIC(0x22), 1, g_bmp);
		diatom_state_wait();
		if ((c = fork()) == 0) _exit(get_byte(g_srm) == 1 && batt(g_slot, 0, 0, false) && mem_is(0x22) ? 0 : 1);
		waitpid(c, &st, 0);
		CHECK(WIFEXITED(st) && !WEXITSTATUS(st), "behind: the save refused, the state not: resumed");
		diatom_save_shutdown();

		/* a core without states, a game without a resume state: the save goes all the same */
		NEW(); diatom_save_init(&g_core, g_dir, "g.nds"); memset(g_batt, 4, 64); g_size = 0;
		CHECK(!diatom_state_save_behind(&g_core, g_state, NULL, 0, NULL), "behind: no states");
		g_size = SZ; usleep(300 * 1000);
		CHECK(get_byte(g_srm) == 4 && !exists(g_state), "behind: ...but the save");
		memset(g_batt, 5, 64);
		CHECK(!diatom_state_save_behind(&g_core, NULL, NULL, 0, NULL), "behind: no path");
		usleep(300 * 1000);
		CHECK(get_byte(g_srm) == 5, "behind: ...but the save");
		diatom_save_shutdown();

		/* another core's state in the slot is kept, as at an exit */
		NEW(); put_state("OtherCore", "1", SZ, 0x20); put_byte(g_bmp, 0x20);
		diatom_save_init(&g_core, g_dir, "g.nds");
		diatom_state_load(&g_core, g_state);
		memset(g_mem, 0x22, SZ);
		g_watch = true; g_uncovered = 0;
		diatom_state_save_behind(&g_core, g_state, PIC(0x22), 1, g_bmp);
		diatom_state_wait();
		g_watch = false;
		CHECK(!g_uncovered && exists(g_kept) && get_byte(g_kbmp) == 0x20 && get_byte(g_bmp) == 0x22, "behind: another core's state kept with its picture");
		diatom_save_shutdown();
		CHECK(batt(g_slot, 0, 0, false) && mem_is(0x22), "behind: and the new one loads");
		g_serialize_fails = true;
		CHECK(!diatom_state_save_behind(&g_core, g_state, PIC(1), 1, g_bmp) && get_byte(g_bmp) == 0x22, "behind: a core that cannot: nothing touched");
		g_serialize_fails = false;
	}
#endif

	NEW(); unlink(g_srm); g_batt_n = 0;
	g_core.get_memory_data = gd; g_core.get_memory_size = gs;
}

int main(void)
{
	snprintf(g_dir, sizeof g_dir, "/tmp/diatom-statecompat-%d", (int)getpid());
	mkdir(g_dir, 0755);
#if defined(PLATFORM_ANDROID)
	{ static char t[300]; snprintf(t, sizeof t, "%s-run", g_dir); mkdir(t, 0755); setenv("TMPDIR", t, 1); }   /* where the lock is */
#endif
	snprintf(g_state, sizeof g_state, "%s/g.auto.state", g_dir);
	snprintf(g_unload, sizeof g_unload, "%s.unloadable", g_state);
	g_core.get_system_info = c_info; g_core.reset = c_reset;
	g_core.serialize_size = c_size; g_core.serialize = c_ser; g_core.unserialize = c_unser;

	/* 1. same core, same version: loaded as always, no marker, no snapshot. */
	fresh(); put_state("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x22);
	CHECK(diatom_state_load(&g_core, g_state), "same version loads");
	CHECK(mem_is(0x22) && g_unserializes == 1 && !g_marker_seen && g_cheevo_resets == 1, "plain load: one unserialize, no marker");

	/* 2. what is still refused, and the core never sees it, no notice (as today). */
	fresh(); put_state("OtherCore", "0.3", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state), "another core's name: refused");
	CHECK(g_unserializes == 0 && mem_is(0x11) && RULED_OUT_SAID, "refused: core untouched, no notice");
	fresh(); g_name = "arqGBA"; g_ver = "2.4"; put_state("armGBA", "1.6", SZ, 0x22); g_name = "PokeDaisy";
	g_name = "armGBA"; g_ver = "1.6"; put_state("arqGBA", "2.4", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0, "alias is one way: arqGBA state in armGBA refused");
	fresh(); g_name = "PPSSPP"; g_ver = "1.20"; put_state("PPSSPP", "1.19", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && RULED_OUT_SAID, "opted-out core (PPSSPP): refused as today");
	fresh(); g_name = "PPSSPP"; g_ver = "v2.0.2"; put_state("PPSSPP", "v2.0.1", SZ, 0x22);
	CHECK(diatom_state_load(&g_core, g_state) && g_unserializes == 1 && !g_proto[0], "PPSSPP 2.0.1 in 2.0.2: loaded as its own");
	fresh(); g_name = "PPSSPP"; g_ver = "v2.0.2"; put_state("PPSSPP", "v2.0", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && RULED_OUT_SAID, "and 2.0 still refused");
	fresh(); put_state("PokeDaisy", "0.4-one-screen", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && RULED_OUT_SAID && !exists(g_marker_path),
	      "PokeDaisy DS 2.0.1 state (0.4-one-screen): denied, refused as today");
	/* PokeDaisy DS 2.0.1 -> 1.7.0-beta-desktop: converted by checking (pdds201_ok), no byte changed. */
	fresh(); g_name = "PokeDaisy DS"; g_ver = "1.7.0-beta-desktop"; put_state("PokeDaisy DS", "0.4-one-screen", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && !exists(g_marker_path) && g_proto[0],
	      "\"PokeDaisy DS\" 0.4-one-screen with a payload that is not a DS state: not tried, notice");
	{
		const uint32_t E = 6000, P = 7500;    /* engine bytes, padded payload; the core says 7000 */
		uint8_t *st = calloc(1, P + 16), *orig = calloc(1, P + 16);
		uint32_t n, fmt = 4, len; struct hdr h; FILE *f; int variant;
		for (variant = 0; variant < 8; variant++) {
			memset(st, 0, P);
			n = E; memcpy(st, &n, 4); memcpy(st + 4, "DSST", 4); memcpy(st + 8, &fmt, 4);
			memcpy(st + 12, "HEAD", 4); len = 100; memcpy(st + 16, &len, 4);
			memset(st + 20, 0x5A, 100);
			memcpy(st + 120, "MEM ", 4); len = E - 116 - 8 - 4 + 0; len = E - (120 - 4) - 8; memcpy(st + 124, &len, 4);
			memset(st + 128, 0xA5, len);
			if (variant == 1) memcpy(st + 8, (uint32_t[]){3}, 4);          /* other format */
			if (variant == 2) memcpy(st + 4, "DSSX", 4);                   /* not DSperate */
			if (variant == 3) st[4 + E + 5] = 1;                           /* padding not zero */
			if (variant == 4) { len = E; memcpy(st + 124, &len, 4); }      /* chunk runs past n */
			if (variant == 5) { n = P; memcpy(st, &n, 4); }                /* n past the payload */
			if (variant == 6) memcpy(st + 12, "CART", 4);                  /* HEAD not first */
			if (variant == 7) { len = 10; memcpy(st + 124, &len, 4); }     /* chunks stop short of n */
			memcpy(orig, st, P);
			fresh(); g_name = "PokeDaisy DS"; g_ver = "1.7.0-beta-desktop"; g_size = 7000; g_want = P;
			memset(&h, 0, sizeof h); memcpy(h.magic, "DIATOMST", 8); h.version = 1; h.payload = P;
			snprintf(h.name, sizeof h.name, "PokeDaisy DS"); snprintf(h.ver, sizeof h.ver, "0.4-one-screen");
			f = fopen(g_state, "wb"); fwrite(&h, sizeof h, 1, f); fwrite(st, 1, P, f); fclose(f);
			if (variant == 0) {
				CHECK(diatom_state_load(&g_core, g_state) && g_unserializes == 1 && g_marker_seen &&
				      g_last_n == P && !memcmp(g_last, orig, P) && !g_proto[0] && !exists(g_marker_path),
				      "2.0.1 DS state: tried under the marker, payload handed over byte for byte");
				g_core.unserialize = c_unser;
			} else {
				CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && !exists(g_marker_path) &&
				      !strncmp(g_proto, "NOTICE\tcode=state_compat_failed", 31) && exists(g_state),
				      "2.0.1 DS state, bad shape (variant %d): not tried, notice, file kept", variant);
			}
		}
		/* the core refuses a well-shaped one: rolled back like any other attempt */
		fresh(); g_name = "PokeDaisy DS"; g_ver = "1.7.0-beta-desktop"; g_size = P; g_want = P;
		g_accept = false; g_corrupt_on_refuse = true;
		memset(st, 0, P); n = E; memcpy(st, &n, 4); memcpy(st + 4, "DSST", 4); memcpy(st + 8, &fmt, 4); memcpy(st + 12, "HEAD", 4);
		len = E - 16; memcpy(st + 16, &len, 4);
		memset(&h, 0, sizeof h); memcpy(h.magic, "DIATOMST", 8); h.version = 1; h.payload = P;
		snprintf(h.name, sizeof h.name, "PokeDaisy DS"); snprintf(h.ver, sizeof h.ver, "0.4-one-screen");
		f = fopen(g_state, "wb"); fwrite(&h, sizeof h, 1, f); fwrite(st, 1, P, f); fclose(f);
		CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 2 && g_proto[0] && !exists(g_marker_path) && g_resets == 0,
		      "2.0.1 DS state refused by the core: rolled back, notice");
		/* a different target version stays denied */
		fresh(); g_name = "PokeDaisy DS"; g_ver = "1.8.0"; g_size = 7000; g_want = P;
		f = fopen(g_state, "wb"); fwrite(&h, sizeof h, 1, f); fwrite(st, 1, P, f); fclose(f);
		CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && RULED_OUT_SAID,
		      "2.0.1 DS state in another DS version: still denied");
		free(st); free(orig);
	}
	/* Real states made by the 2.0.1 core (not stored in the repo: they carry a player's save):
	 * PDDS_REAL_STATES="a.state:b.state" tests them against a core that says 8030190 bytes (the RC core's
	 * size for HeartGold) and accepts what it is handed. */
	if (getenv("PDDS_REAL_STATES")) {
		char *list = strdup(getenv("PDDS_REAL_STATES")), *sv, *one;
		for (one = strtok_r(list, ":", &sv); one; one = strtok_r(NULL, ":", &sv)) {
			FILE *src = fopen(one, "rb"); uint8_t *all; long sz; struct hdr hh;
			if (!src) { CHECK(0, "cannot open %s", one); continue; }
			fseek(src, 0, SEEK_END); sz = ftell(src); rewind(src);
			all = malloc(sz); if (fread(all, 1, sz, src) != (size_t)sz) {} fclose(src);
			memcpy(&hh, all, sizeof hh);
			fresh(); g_name = "PokeDaisy DS"; g_ver = "1.7.0-beta-desktop"; g_size = 8030190; g_want = hh.payload;
			src = fopen(g_state, "wb"); fwrite(all, 1, sz, src); fclose(src); free(all);
			CHECK(diatom_state_load(&g_core, g_state) && g_unserializes == 1 && g_marker_seen && !g_proto[0],
			      "real 2.0.1 state %s (payload %u, %s): tried and handed to the core", one, hh.payload, hh.ver);
			printf("  real state %s: %s\n", one, g_unserializes == 1 ? "loaded by the mock core" : "NOT loaded");
		}
		free(list);
	}
	fresh(); put_state("PokeDaisy", "0.3", SZ, 0x23);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x23), "PokeDaisy GBA/GBC 0.3: allowed");
	fresh(); g_name = "DSperate"; g_ver = "4.6.0-lr.1"; put_state("DSperate", "3.3.0-lr.1", SZ, 0x24);
	CHECK(diatom_state_load(&g_core, g_state) && g_unserializes == 1 && g_marker_seen && mem_is(0x24),
	      "DSperate 3.3.0 -> 4.6 (variable size, window): tried and loaded");
	fresh(); g_name = "DSperate"; g_ver = "4.6.0-lr.1"; g_accept = false; g_corrupt_on_refuse = true;
	put_state("DSperate", "3.3.0-lr.1", SZ, 0x25);
	CHECK(!diatom_state_load(&g_core, g_state) && mem_is(0x11) && g_proto[0], "DSperate refusal: rolled back, notice");
	fresh(); g_name = "PICO-8 (native)"; g_ver = "0.2"; g_want = SZ - 64; put_state(g_name, "0.1", SZ - 64, 0x26);
	CHECK(diatom_state_load(&g_core, g_state) && g_unserializes == 1, "native PICO-8, a state of another size: the core is asked");
	fresh(); put_state("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x22); g_name = "PokeDaisy";
	CHECK(diatom_state_load(&g_core, g_state) && !g_marker_seen, "same version still the plain path");

	/* 3. another version of the same core is tried: marker present during, gone after. */
	fresh(); put_state("PokeDaisy", "0.3", SZ, 0x33);
	CHECK(diatom_state_load(&g_core, g_state), "0.3 state loads in 1.7.0-beta-desktop");
	CHECK(mem_is(0x33) && g_unserializes == 1, "state is in the machine");
	CHECK(g_marker_seen, "marker existed while the core was loading");
	CHECK(!exists(g_marker_path), "marker removed after success");
	CHECK(!g_proto[0] && g_cheevo_resets == 1, "no notice on success, achievements reset as for any load");

	/* 4. the core refuses (leaving a partial write): rolled back, notice sent, marker gone, game goes on. */
	fresh(); g_accept = false; g_corrupt_on_refuse = true; put_state("PokeDaisy", "0.3", SZ, 0x44);
	CHECK(!diatom_state_load(&g_core, g_state), "refusal propagates");
	CHECK(mem_is(0x11), "machine rolled back to the running game (partial write undone)");
	CHECK(g_unserializes == 2 && g_resets == 0, "one attempt + one rollback, no reset");
	CHECK(!exists(g_marker_path), "marker removed after a clean failure");
	CHECK(!strncmp(g_proto, "NOTICE\tcode=state_kept\tpath=", 28), "toast line sent: %s", g_proto);
	CHECK(exists(g_state) && g_cheevo_resets == 0, "state file kept; no achievement reset on failure");

	/* 5. size gate: exact for a core not listed as variable-size, a window for one that is. */
	fresh(); g_name = "Plain"; put_state("Plain", "1", SZ - 1, 0x55);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0, "unlisted core, one byte off: not tried");
	CHECK(g_proto[0] && !exists(g_marker_path), "...the player is told, no marker");
	fresh(); g_name = "Plain"; put_state("Plain", "1", SZ, 0x55);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x55), "unlisted core, equal size: tried and loaded");
	fresh(); put_state("PokeDaisy", "0.3", SZ / 3, 0x55);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0, "variable-size core: far too small, not tried");
	fresh(); put_state("PokeDaisy", "0.3", SZ * 3, 0x55);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0, "too large: not tried");
	fresh(); put_state("PokeDaisy", "0.3", SZ - 100, 0x55);
	{ bool r = diatom_state_load(&g_core, g_state); CHECK(!r && g_unserializes == 2 && mem_is(0x11), "inside the window it is tried (core says no: size), then rolled back"); }

	/* 5b. armGBA -> arqGBA: another name, tried with the window (1.6: 788796, 2.4: 788824). */
	fresh(); g_name = "arqGBA"; g_ver = "2.4"; put_state("armGBA", "1.6", SZ - 28, 0x5A);
	g_accept = true;
	{ bool r = diatom_state_load(&g_core, g_state); CHECK(!r && g_unserializes == 2, "armGBA state in arqGBA is tried (this fake says no on size)"); }
	fresh(); g_name = "arqGBA"; g_ver = "2.4"; put_state("armGBA", "1.6", SZ, 0x5B);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x5B) && g_marker_seen, "armGBA state, accepted by the core: loads under the marker");

	/* 6. cannot snapshot: not tried at all. */
	fresh(); g_serialize_fails = true; put_state("PokeDaisy", "0.3", SZ, 0x66);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && mem_is(0x11), "no snapshot, no attempt");
	CHECK(!exists(g_marker_path), "...and no marker");

	/* 7. a crash inside the core leaves the marker; the next start sets the state aside. */
	fresh(); put_state("PokeDaisy", "0.3", SZ, 0x77);
	{
		pid_t pid = fork();
		if (pid == 0) { g_crash_inside = true; diatom_state_load(&g_core, g_state); _exit(0); }
		int st; waitpid(pid, &st, 0);
		CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 42, "child died inside unserialize");
	}
	CHECK(exists(g_marker_path), "marker survived the crash");
	g_unserializes = 0; g_proto[0] = 0;
	CHECK(!diatom_state_load(&g_core, g_state), "next start: not loaded");
	CHECK(g_unserializes == 0, "core never sees it again");
	CHECK(!exists(g_state) && exists(g_unload) && !exists(g_marker_path), "state set aside as .unloadable, marker cleared");
	CHECK(g_proto[0], "toast line sent");
	g_proto[0] = 0;
	CHECK(!diatom_state_load(&g_core, g_state) && !g_proto[0], "afterwards: absent state, nothing to say (as today)");

	/* 7b. the LZ4 container goes through the same gate. */
	fresh(); put_state_lz4("PokeDaisy", "0.3", SZ, 0x7A);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x7A) && g_marker_seen && !exists(g_marker_path), "format 2 (LZ4) state across versions");
	fresh(); put_state_lz4("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x7B);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x7B) && !g_marker_seen, "format 2 same version: plain path");

	/* 7c. stale marker cleanup: a leftover marker must not outlive a good state. */
	fresh(); put_state("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x31);
	{ FILE *m = fopen(g_marker_path, "wb"); fclose(m); }
	CHECK(diatom_state_load(&g_core, g_state) && !exists(g_marker_path), "same-version load clears a stale marker");
	fresh(); put_state("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x32); g_accept = false;
	{ FILE *m = fopen(g_marker_path, "wb"); fclose(m); }
	CHECK(!diatom_state_load(&g_core, g_state) && !exists(g_marker_path), "same-version load refused by the core clears it too");
	fresh(); { FILE *m = fopen(g_marker_path, "wb"); fclose(m); }
	CHECK(diatom_state_save(&g_core, g_state) && !exists(g_marker_path), "saving a state clears a stale marker");
	put_state("PokeDaisy", "0.3", SZ, 0x33);   /* then a version bump: the saved state is good, not set aside */
	CHECK(diatom_state_load(&g_core, g_state) && !exists(g_unload), "no .unloadable after the cleanup");

	/* 7d. armGBA 1.6 -> arqGBA 2.4: the cycle fold (only there, once, only on a 1.6-shaped state). */
	{
		enum { N16 = 788796 };
		static uint8_t st[N16];
		uint32_t magic = 0x3A53424Au, gs = 788712, mc = 1000;
		uint64_t gc = 5000000000ull, base = 0;
		int32_t  cyc = 2, nxt = 77, z;
		uint32_t mc2; uint64_t gc2; int32_t cyc2, nxt2;
		struct hdr h; FILE *f;

		memset(st, 0xAB, sizeof st);
		memcpy(st, &magic, 4); memcpy(st + 4, &gs, 4); memcpy(st + 8, &base, 8);
		memcpy(st + 136, &cyc, 4); memcpy(st + 140, &nxt, 4);
		memcpy(st + 10312, &mc, 4); memcpy(st + 10320, &gc, 8);
		memset(&h, 0, sizeof h);
		memcpy(h.magic, "DIATOMST", 8); h.version = 1; h.payload = N16;
		snprintf(h.name, sizeof h.name, "armGBA"); snprintf(h.ver, sizeof h.ver, "1.6");
		#define PUT16() do { f = fopen(g_state, "wb"); fwrite(&h, sizeof h, 1, f); fwrite(st, 1, N16, f); fclose(f); } while (0)
		#define GET16() do { memcpy(&cyc2, g_last + 136, 4); memcpy(&nxt2, g_last + 140, 4); \
		                     memcpy(&mc2, g_last + 10312, 4); memcpy(&gc2, g_last + 10320, 8); } while (0)

		fresh(); g_name = "arqGBA"; g_ver = "2.4"; g_size = 788824; g_want = N16; PUT16();
		CHECK(diatom_state_load(&g_core, g_state) && g_last_n == N16, "1.6 state taken by arqGBA");
		GET16();
		CHECK(cyc2 == 0 && nxt2 == 75 && mc2 == 1002 && gc2 == 5000000002ull, "cycles folded once: cyc %d next %d master %u global %llu", cyc2, nxt2, mc2, (unsigned long long)gc2);
		CHECK(g_last[100] == 0xAB && g_last[N16 - 1] == 0xAB, "rest untouched (spot check)");

		/* nextEvent INT32_MAX stays; cycles 0 untouched */
		nxt = INT32_MAX; memcpy(st + 140, &nxt, 4); PUT16();
		g_unserializes = 0; unlink(g_marker_path);
		CHECK(diatom_state_load(&g_core, g_state), "again");
		GET16(); CHECK(nxt2 == INT32_MAX && cyc2 == 0 && mc2 == 1002, "INT32_MAX nextEvent kept");
		cyc = 0; memcpy(st + 136, &cyc, 4); memcpy(st + 10312, &mc, 4); PUT16();
		CHECK(diatom_state_load(&g_core, g_state), "cycles 0 loads");
		GET16(); CHECK(cyc2 == 0 && mc2 == 1000, "cycles 0: nothing changed");

		/* not applied: same-core load, other source version, wrong size, wrong magic, wild cycles */
		cyc = 2; memcpy(st + 136, &cyc, 4); nxt = 77; memcpy(st + 140, &nxt, 4);
		fresh(); g_name = "armGBA"; g_ver = "1.6"; g_size = 788824; g_want = N16; PUT16();
		CHECK(diatom_state_load(&g_core, g_state), "same core same version: plain");
		GET16(); CHECK(cyc2 == 2 && mc2 == 1000 && nxt2 == 77, "same-core load: NOT transformed");
		#define ARQ() do { fresh(); g_name = "arqGBA"; g_ver = "2.4"; g_size = 788824; g_want = N16; g_last_n = 0; \
		                   memset(g_last, 0, 256); memset(g_last + 10300, 0, 40); } while (0)
		snprintf(h.ver, sizeof h.ver, "1.5"); ARQ(); PUT16();
		diatom_state_load(&g_core, g_state); GET16();
		CHECK(g_last_n == N16 && cyc2 == 2 && mc2 == 1000, "armGBA 1.5 state: tried but NOT transformed");
		snprintf(h.ver, sizeof h.ver, "1.6");
		magic = 0; memcpy(st, &magic, 4); ARQ(); PUT16(); magic = 0x3A53424Au; memcpy(st, &magic, 4);
		diatom_state_load(&g_core, g_state); GET16();
		CHECK(g_last_n == N16 && cyc2 == 2 && mc2 == 1000, "wrong magic: tried, untouched");
		cyc = 0x7FFFFFF; memcpy(st + 136, &cyc, 4); ARQ(); PUT16(); cyc = 2; memcpy(st + 136, &cyc, 4);
		diatom_state_load(&g_core, g_state); GET16();
		CHECK(g_last_n == N16 && cyc2 == 0x7FFFFFF && mc2 == 1000, "wild cycle count: untouched, the core decides");
		h.payload = N16 - 1000; ARQ(); g_want = N16 - 1000; PUT16(); h.payload = N16;
		diatom_state_load(&g_core, g_state); GET16();
		CHECK(g_last_n == N16 - 1000 && cyc2 == 2 && mc2 == 1000, "other payload size: untouched");
		(void)z;
	}

	/* 8. a state saved by the new core afterwards is an ordinary state. */
	fresh(); put_state("PokeDaisy", "1.7.0-beta-desktop", SZ, 0x88);
	CHECK(diatom_state_load(&g_core, g_state) && mem_is(0x88), "round trip");

#if !defined(PLATFORM_ANDROID)   /* there: test_saving */
	/* 8a. the lock is held while a state is written, on the thread too, and free after it. */
	fresh(); g_syncs = g_syncs_held = 0;
	diatom_state_save(&g_core, g_state);
	for (int i = 0; i < 20; i++) {   /* from the return on, whether the thread has run or not */
		g_slow = true;
		diatom_state_save_lazy(&g_core, g_state);
		CHECK(lock_held(), "saving lock held as the lazy save returns");
		g_slow = false;
		diatom_state_wait();
	}
	CHECK(g_syncs >= 2 && g_syncs_held == g_syncs, "saving lock held in %d of %d writes", g_syncs_held, g_syncs);
	CHECK(!lock_held(), "and free afterwards");
#endif

	/* 8b. a refused state is kept beside the next save, and comes back. */
	test_kept();
	test_kept_size();
	test_newer();
#if defined(PLATFORM_ANDROID)
	test_foreign();
	test_saving();
#endif

	/* 9. rollback refused too: the game is reset rather than left broken. */
	fresh(); put_state("PokeDaisy", "0.3", SZ, 0x99); g_accept = false; g_size = SZ;
	g_core.unserialize = c_unser_never;
	CHECK(!diatom_state_load(&g_core, g_state) && g_resets == 1, "rollback refused: core reset, no crash");
	CHECK(!exists(g_marker_path), "marker still cleared");
	g_core.unserialize = c_unser;

	{ char cmd[600]; snprintf(cmd, sizeof cmd, "rm -rf %s %s-run", g_dir, g_dir); if (system(cmd)) {} }
	if (failures) { printf("statecompat: %d FAILED\n", failures); return 1; }
	printf("statecompat: ok\n");
	return 0;
}
