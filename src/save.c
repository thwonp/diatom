/* SPDX-License-Identifier: MIT */
/* Persistence - ADR-0016.
 *
 * Host-side entirely. The port deals in pixels, samples, buttons and time, and
 * a file is none of those.
 *
 * Two different things live here and they are not variants of each other:
 *
 *   SRAM is the cartridge battery - the GAME's own save. Automatic and not
 *   optional, because losing it is a defect rather than a missing feature.
 *
 *   A save state is a whole-emulator snapshot the game knows nothing about. A
 *   frontend convenience, so it is opt-in and takes an explicit path.
 *
 * Everything here writes through write_atomic. Measured on the Brick's card:
 * an 8 KB write costs about 8 ms and a 528 KB write about 68 ms, against a
 * 16.6 ms frame budget of which present already takes 8.4 ms. So a save write
 * can NEVER happen on the frame thread; that is what the writer thread is for.
 */
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <fcntl.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cheevos.h"
#include "diatom.h"
#include "lz4.h"
#include "replace.h"
#include "rtcfile.h"

/* What a hard power cut or a crash can cost, at most. Was 1 s, which games
 * that use battery RAM as work RAM (Final Fantasy, Kirby's Adventure) turned
 * into a synced write every second for as long as they ran - and each sync
 * rewrites exFAT's dirty flag in the boot sector (plorpos-gkd.88). The moments
 * a player stops are covered without the timer: PAUSE (menu and sleep) writes
 * through diatom_save_now, and SIGTERM arrives about 810 ms before death
 * (measured), ~95x what an 8 KB flush needs. */
#define WRITE_INTERVAL_US 60000000

#define STATE_MAGIC   "DIATOMST"
/* 2: the payload is one LZ4 block running to the end of the file, `payload`
 * still the core's own size. 1, raw, is still read. Written compressed because
 * the Brick's card is sync-mounted vfat and a full 40 MB exit state cost
 * 41-54 s there, a new file's bytes going out at ~1 MB/s (the KILL is at 30 s,
 * so the state was lost). The same states are 5% (PSP) and 16% (Dreamcast) of
 * that under LZ4, which is ~90 ms on the A53 (plorpos-0spp.22). */
#define STATE_VERSION     2u
#define STATE_VERSION_RAW 1u

/* Written ahead of the payload so a state from a core that has since changed
 * is refused with a message rather than fed to it. Fixed-width and packed by
 * construction: 8 + 4 + 4 + 64 + 32, no padding on any target. */
struct state_header {
	char     magic[8];
	uint32_t version;
	uint32_t payload;
	char     core_name[34];
	/* The save memory in the state, hashed as the .srm it will be; zeros when
	 * not known. The name's too: an older Diatom passes it by. */
	uint8_t  srm_own[8];
	/* 1: sum is state_sum() of the file (TortOS plorpos-287p). The end of the
	 * name too, so a Diatom from before it reads the state and passes it by. */
	uint8_t  summed;
	uint8_t  sum[4];
	/* 1: made with a DualShock in the port (ADR-0050). The name's last byte,
	 * zero in every older state: the plain pad. */
	uint8_t  dualshock;
	/* What the game's .srm held when the state was made (A SAVE NEWER THAN
	 * THE RESUME POINT). The end of what was a 64-byte name, zeros in every
	 * older state, so older and newer Diatoms read each other's files. */
	char     srm_tag[4];
	uint32_t srm_there;
	uint8_t  srm_hash[8];
	char     core_version[32];
};
_Static_assert(sizeof(struct state_header) == 112, "the header on the card");
_Static_assert(offsetof(struct state_header, summed) == 58 && offsetof(struct state_header, dualshock) == 63, "and what older ones read in it");

static char        g_sram_path[1024];  /* "" when the .srm is not ours; stays after the shutdown, for the exit state */
static uint8_t    *g_sram;        /* the core's buffer; the core owns it */
static uint8_t    *g_shadow;      /* what we last handed to the writer */
static uint8_t    *g_staging;     /* the writer's private copy */
static size_t      g_sram_size;
static bool        g_srm_keep;    /* the .srm as it is goes to <name>.srm.kept before the first write over it */

/* RETRO_MEMORY_RTC (Gambatte's: the time the cartridge's clock counts from, 8 bytes): kept beside the
 * save as <name>.rtc, read at load and written when it changes - synchronously, it is a few bytes and
 * changes only when the game sets its clock. Without it a Game Boy clock restarted from zero at every
 * launch, which Pokemon Gold, Silver and Crystal take for a reset clock (plorpos-f1p.77).
 * mGBA's and arqGB's is 48 bytes; a file in the other layout is converted as it is read (rtcfile.h).
 * arqGBA's is 80 in memory, 48 on the card, and the shadow is then what the card has. Its HuC3 clock (280,
 * Robopon) is not kept: the core puts it back with every state, so writing it would set the card's back too. */
static uint8_t    *g_rtc;
static size_t      g_rtc_size;
static char        g_rtc_path[1024];
static uint8_t     g_rtc_shadow[64];
static bool        g_rtc_dirty;     /* no file yet: the first flush creates it */
static bool        g_rtc_read;      /* the core has yet to take its clock from the file (arqGBA) */
static int64_t     g_rtc_seen;      /* arqGBA's saved time at the last tick */
static int64_t     g_rtc_back;      /* how far that went back since the shadow: rtc_moved() */
static uint64_t    g_rtc_retry;     /* a write failed: none from the frame loop before this */
static struct rtc_standin g_standin;
static uint64_t    g_last_write;

static pthread_t       g_writer;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  g_done = PTHREAD_COND_INITIALIZER;
static bool            g_pending, g_busy, g_stop, g_running;
static atomic_bool     g_failed;   /* the last write did not reach the card: g_shadow is not what is there */

static uint64_t now_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000ull + t.tv_nsec / 1000;
}

static void logf_(diatom_log_level lvl, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	diatom_port_log(lvl, buf);
}

/* The states this game's core refused (A STATE THE CORE REFUSED IS KEPT). */
#define REFUSED_MAX 8                    /* the launcher's Auto and six slots, and one */
static char g_refused[REFUSED_MAX][1088];

#if defined(PLATFORM_ANDROID)
/* SAVING, to the end of its block: a save is on its way out, and the launcher
 * waits for this lock before it ends the process. Shared, so holds overlap.
 * In the file: this process, and "w" while a file is being written. That the
 * launcher never cuts off; a core that does not hand over its state, it does. */
static pthread_mutex_t g_note_mx = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int     g_writes;
static _Atomic bool    g_crashed;

/* fd: any hold. */
static void saving_note(int fd, int add)
{
	char b[16];
	int  n;

	pthread_mutex_lock(&g_note_mx);
	g_writes += add;
	if (add > 0 && g_crashed) {   /* nothing new goes over a good save by then */
		g_writes -= add;
		pthread_mutex_unlock(&g_note_mx);
		for (;;) pause();
	}
	n = snprintf(b, sizeof b, "%-10d%c\n", (int)getpid(), g_writes ? 'w' : '-');
	if (fd >= 0 && pwrite(fd, b, (size_t)n, 0) != n)
		logf_(DIATOM_LOG_WARN, "save: the launcher's note: %s", strerror(errno));
	pthread_mutex_unlock(&g_note_mx);
}

static int saving_on(void)
{
	char p[1024];
	int  fd;

	snprintf(p, sizeof p, "%s/saving", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
	fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd >= 0) {
		flock(fd, LOCK_SH);
		saving_note(fd, 0);
	}
	return fd;
}
#else
/* SAVING, to the end of its block: a save is on its way to the card. After a
 * game on the GPU the socket is closed while its state is still being written
 * (main.c), so the launcher asks this lock before it starts another (TortOS
 * plorpos-0spp.60, pdroid-e3k.59). Shared, so holds overlap; the kernel frees
 * it if the process dies. */
#define SAVING_LOCK "/tmp/diatom.saving"
static int saving_on(void)
{
	int fd = open(SAVING_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);

	if (fd >= 0) flock(fd, LOCK_SH);
	return fd;
}
#endif
static void saving_off(int *fd) { if (*fd >= 0) close(*fd); *fd = -1; }
#define SAVING __attribute__((cleanup(saving_off))) int saving = saving_on()

/* Held past the EXIT too, until main.c knows whether this process stays. */
static int g_saving = -1;

void diatom_saving_hold(void) { if (g_saving < 0) g_saving = saving_on(); }
void diatom_saving_release(void) { saving_off(&g_saving); }

/* What did not reach the card, for the launcher to tell the player: "state" or "save", "full" or "error", its path
 * (ADR-0016, TortOS plorpos-0spp.67). A file and not a line on the socket: an exit's state fails after the EXIT, and
 * after a game on the GPU the socket is closed by then. The launcher takes it away once it is said. */
#if !defined(NOTSAVED_FILE) && !defined(PLATFORM_ANDROID)   /* there: in TMPDIR, an app has no /tmp */
#define NOTSAVED_FILE "/tmp/diatom.notsaved"
#endif
static atomic_bool g_card_full;    /* the last write that failed: for want of room */
static atomic_bool g_save_told[2]; /* the .srm, the .rtc: each said once, until it is written again */

static pthread_mutex_t g_told_mx = PTHREAD_MUTEX_INITIALIZER;

static void notsaved_file(char *p, size_t n, const char *end)
{
#if defined(PLATFORM_ANDROID)
	snprintf(p, n, "%s/diatom.notsaved%s", getenv("TMPDIR") ? getenv("TMPDIR") : ".", end);
#else
	snprintf(p, n, "%s%s", NOTSAVED_FILE, end);
#endif
}

static void notsaved(const char *what, const char *path)
{
	char  p[1024];
	FILE *f;

	notsaved_file(p, sizeof p, "");
	pthread_mutex_lock(&g_told_mx);
	if ((f = fopen(p, "ae"))) {   /* a line more: an exit can lose the save and the state */
		fprintf(f, "%s %s %s\n", what, g_card_full ? "full" : "error", path);
		fclose(f);
	}
	pthread_mutex_unlock(&g_told_mx);
}

/* The file at path is on the card after all: its lines go, the others' stay (pdroid-ru5.9). Away first, as the
 * launcher reads it, so that a line is said by one of the two, never twice. Nothing left: no file, for to the
 * launcher an empty one is a failure too. */
static void notsaved_undo(const char *path)
{
	char   p[1024], mine[1024], l[1200];
	size_t len = strlen(path);
	FILE  *f, *out = NULL;
	int    at;

	notsaved_file(p, sizeof p, "");
	notsaved_file(mine, sizeof mine, ".mine");
	pthread_mutex_lock(&g_told_mx);
	if (rename(p, mine) == 0 && (f = fopen(mine, "re"))) {
		while (fgets(l, sizeof l, f)) {
			at = 0;
			sscanf(l, "%*s %*s %n", &at);
			if (at && !strncmp(l + at, path, len) && !strcmp(l + at + len, "\n")) continue;
			if (out || (out = fopen(p, "ae"))) fputs(l, out);
		}
		if (out) fclose(out);
		fclose(f);
		unlink(mine);
	}
	pthread_mutex_unlock(&g_told_mx);
}

static void save_told(bool ok, bool rtc)
{
	const char *path = rtc ? g_rtc_path : g_sram_path;

	if (ok) { g_save_told[rtc] = false; notsaved_undo(path); }
	else if (!atomic_exchange(&g_save_told[rtc], true)) notsaved("save", path);
}

/* All of it: a card that fills up half way takes the first part without an error. */
static bool write_all(int fd, const uint8_t *b, size_t n)
{
	ssize_t w;

	for (; n; b += w, n -= (size_t)w)
		if ((w = write(fd, b, n)) <= 0) {
			if (w < 0 && errno == EINTR) { w = 0; continue; }
			if (!w) errno = ENOSPC;
			return false;
		}
	return true;
}

#if defined(PLATFORM_ANDROID)
/* A crash, on its way out: the files other threads are writing first, and no
 * new ones. Only async-signal-safe calls. */
void diatom_save_crash_wait(void)
{
	const struct timespec t = { 0, 10 * 1000 * 1000 };
	int i;

	g_crashed = true;
	for (i = 0; g_writes > 0 && i < 6000; i++) nanosleep(&t, NULL);
}
#endif

/* write, fsync, rename, sync (replace.h has the last two). The rename is what makes it atomic: a power cut
 * can lose the new save but can never corrupt the old one. fsync measured free
 * on this filesystem, so there is no argument for skipping it. The sync is for
 * the rename: without it the new directory entry reaches the card only with
 * writeback, up to 30 s later, and a hard power-off inside that window brings
 * back the previous save. Measured on the Brick Pro: a state saved 2 s before
 * an unsynced power cut survived. It likely also narrows the window in which
 * a reset mid-writeback can leave exFAT's bitmap and directory disagreeing,
 * the suspected cause of cross-linked files (TortOS-pq0). About 25 ms on the
 * card, on the writer thread for SRAM, so never in a frame.
 *
 * An fsync or a close that fails is a write that failed: the card may hold any
 * part of the new file, so it must not take the good one's place. */
static bool write_file(const char *path, const void *data, size_t n)
{
	char tmp[1088];
	int  fd, e;
	uint64_t t0 = now_us(), t1, t2;

	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		g_card_full = errno == ENOSPC;
		logf_(DIATOM_LOG_ERROR, "save: open %s: %s", tmp, strerror(errno));
		return false;
	}
	if (!write_all(fd, data, n)) {
		g_card_full = errno == ENOSPC;
		logf_(DIATOM_LOG_ERROR, "save: write %s: %s", tmp, strerror(errno));
		close(fd);
		unlink(tmp);
		return false;
	}
	t1 = now_us();
	/* A card can say only here that the bytes did not arrive. The others are a
	 * filesystem that has no fsync, a network share's among them. */
	while ((e = fsync(fd)) != 0 && errno == EINTR) ;
	e = e != 0 && errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP ? errno : 0;
	if (close(fd) != 0 && errno != EINTR && !e) e = errno;
	if (e) {
		g_card_full = e == ENOSPC;
		logf_(DIATOM_LOG_ERROR, "save: sync %s: %s", tmp, strerror(e));
		unlink(tmp);
		return false;
	}
	t2 = now_us();
	if (replace_file_sync(tmp, path) != 0) {
		g_card_full = errno == ENOSPC;
		logf_(DIATOM_LOG_ERROR, "save: rename %s: %s", path, strerror(errno));
		unlink(tmp);
		return false;
	}
#if defined(PLATFORM_ANDROID)
	/* Shared storage gives the new file the replaced one's time, seen once the
	 * app has ended (pdroid-40n.24). After the sync, which may be what does it. */
	utimensat(AT_FDCWD, path, NULL, 0);
#endif
	if (n >= 1u << 18)   /* a big state, where the time goes */
		logf_(DIATOM_LOG_INFO, "save: %zu kB: write %u ms, fsync %u, rename and sync %u", n >> 10,
		      (unsigned)((t1 - t0) / 1000), (unsigned)((t2 - t1) / 1000), (unsigned)((now_us() - t2) / 1000));
	return true;
}

static bool write_atomic(const char *path, const void *data, size_t n)
{
	SAVING;
#if defined(PLATFORM_ANDROID)
	bool ok;

	saving_note(saving, 1);
	ok = write_file(path, data, n);
	saving_note(saving, -1);
	return ok;
#else
	return write_file(path, data, n);
#endif
}

/* Once: a kept one already there is the older original, and stays. */
static void srm_keep(void)
{
	char     kept[1040];
	uint8_t *b = NULL;
	long     n = 0;
	FILE    *f;

	snprintf(kept, sizeof kept, "%s.kept", g_sram_path);
	if (access(kept, F_OK) == 0 || !(f = fopen(g_sram_path, "rb"))) return;
	if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
	rewind(f);
	if (n > 0 && (b = malloc((size_t)n)) && fread(b, 1, (size_t)n, f) == (size_t)n &&
	    write_atomic(kept, b, (size_t)n))
		logf_(DIATOM_LOG_INFO, "save: the %ld bytes that were there are kept as %s", n, kept);
	else
		logf_(DIATOM_LOG_WARN, "save: could not keep a copy of %s", g_sram_path);
	free(b);
	fclose(f);
}

/* The writer's, and after it has ended the shutdown's: never both at once. */
static bool srm_write(const void *data)
{
	SAVING;   /* the kept copy and the save are one */
	bool ok;

	if (g_srm_keep) srm_keep();
	ok = write_atomic(g_sram_path, data, g_sram_size);
	save_told(ok, false);
	if (ok) g_srm_keep = false;
	return ok;
}

/* Something the card does not have. Every way to write asks this, so a write
 * that failed is tried again by the next of them, the tick's a minute later. */
static bool srm_unsaved(void)
{
	return g_failed || memcmp(g_sram, g_shadow, g_sram_size);
}

static void *writer(void *arg)
{
	bool ok;

	pthread_mutex_lock(&g_mx);
	for (;;) {
		while (!g_pending && !g_stop)
			pthread_cond_wait(&g_cv, &g_mx);
		if (g_stop && !g_pending) break;
		g_pending = false;
		g_busy = true;
		pthread_mutex_unlock(&g_mx);

		ok = srm_write(g_staging);

		pthread_mutex_lock(&g_mx);
		g_busy = false;
		g_failed = !ok;
		pthread_cond_broadcast(&g_done);
	}
	pthread_mutex_unlock(&g_mx);
	return arg;
}

/* Basename with the extension stripped. Used only for the standalone
 * defaults; a launcher passes explicit paths and never reaches this. */
static void stem(const char *path, char *out, size_t n)
{
	const char *base = strrchr(path, '/');
	const char *dot;

	base = base ? base + 1 : path;
	dot  = strrchr(base, '.');
	snprintf(out, n, "%.*s", dot ? (int)(dot - base) : (int)strlen(base), base);
}

/* The file into the core's clock. A converted one stays as it is on the card until the game changes
 * its clock. One that is no clock for this core is renamed to <name>.rtc.kept, never passed on and
 * never written over; if it cannot be, nothing is written this session. */
static void rtc_load(void)
{
	const int64_t now = (int64_t)time(NULL);
	const bool    arq = g_rtc_size == RTC_ARQ;
	bool    ahead = false;
	uint8_t in[RTC_ARQ + 1];
	char    kept[1040];
	size_t  n;
	FILE   *f = fopen(g_rtc_path, "rb");

	if (f) {
		n = fread(in, 1, sizeof in, f);
		fclose(f);
		if (n && (arq ? rtc_to_arq(in, n, g_rtc, now, &ahead)
		              : rtc_convert(in, n, g_rtc, g_rtc_size, now))) {
			g_rtc_dirty = false;
			if (n != g_rtc_size)
				logf_(DIATOM_LOG_INFO, "save: converted %s, %zu bytes, to %zu",
				      g_rtc_path, n, g_rtc_size);
			/* mGBA's layout holds no time to come: from a base ahead of this console's
			 * clock it starts at zero, and writing that would lose the clock. */
			if (ahead || (g_rtc_size > 8 && rtc_ahead(in, n, now))) {
				logf_(DIATOM_LOG_WARN, "save: %s is ahead of this console's clock; not written",
				      g_rtc_path);
				g_rtc_size = 0;
				return;
			}
			g_rtc_read = arq;
		} else if (n) {
			snprintf(kept, sizeof kept, "%s.kept", g_rtc_path);
			logf_(DIATOM_LOG_WARN, "save: %s is not a clock for this core; kept as %s", g_rtc_path, kept);
			if (replace_file_sync(g_rtc_path, kept) != 0) {
				g_rtc_size = 0;
				return;
			}
		}
	}
	if (arq) {
		if (g_rtc_read && rtc_from_arq(g_rtc, g_rtc_shadow)) g_rtc_seen = now;
	} else {
		memcpy(g_rtc_shadow, g_rtc, g_rtc_size);
	}
}

/* AN MBC2 SAVE IN THE OTHER CORES' LAYOUT (TortOS plorpos-8ans). The cartridge's own memory is 512
 * half bytes. mGBA and PokeDaisy keep them two to a byte, 256 bytes, the even address in the low half;
 * Gambatte (8192 bytes, the rest unused) and arqGBA (512) one to a byte, its high half unused. Read as
 * it is, the other kind is a damaged save to the game, which then writes over the good one. */
#define MBC2_PACKED 256
#define MBC2_NIBBLES 512

static bool mbc2_plain(size_t n) { return n == MBC2_NIBBLES || n == 8192; }

/* By the cartridge header: a Game Boy's logo, type 5 or 6. */
static bool mbc2_cart(const diatom_core *c)
{
	const uint8_t *rom = c->content;

	return rom && c->content_len >= 0x150 && !memcmp(rom + 0x104, "\xCE\xED\x66\x66", 4) &&
	       (rom[0x147] == 5 || rom[0x147] == 6);
}

/* `f`, `n` bytes long, into the core's save memory. False, and nothing done, unless it is such a file. */
static bool mbc2_load(const diatom_core *c, FILE *f, long n)
{
	uint8_t in[MBC2_NIBBLES];
	size_t  i;

	if (n <= 0 || !mbc2_cart(c)) return false;
	if (g_sram_size == MBC2_PACKED && mbc2_plain((size_t)n)) {
		if (fread(in, 1, MBC2_NIBBLES, f) != MBC2_NIBBLES) return false;
		for (i = 0; i < MBC2_PACKED; i++)
			g_sram[i] = (uint8_t)((in[2 * i] & 0x0F) | in[2 * i + 1] << 4);
		return true;
	}
	if (n == MBC2_PACKED && mbc2_plain(g_sram_size)) {
		if (fread(in, 1, MBC2_PACKED, f) != MBC2_PACKED) return false;
		for (i = 0; i < MBC2_NIBBLES; i++)
			g_sram[i] = 0xF0 | (in[i / 2] >> (i & 1) * 4 & 0x0F);
		return true;
	}
	return false;
}

bool diatom_save_init(diatom_core *c, const char *save_dir, const char *rom_path)
{
	char  name[512];
	FILE *f;

	/* A new game: what the last one's core refused is over. A write still
	 * going may put its state back, so it goes first. */
	diatom_state_wait();
	memset(g_refused, 0, sizeof g_refused);
	g_sram_path[0] = '\0';

	if (!c->get_memory_data || !c->get_memory_size || !rom_path) return true;

	g_sram_size = c->get_memory_size(RETRO_MEMORY_SAVE_RAM);
	g_sram      = c->get_memory_data(RETRO_MEMORY_SAVE_RAM);
	stem(rom_path, name, sizeof name);
	g_rtc_size = c->get_memory_size(RETRO_MEMORY_RTC);
	g_rtc      = g_rtc_size ? c->get_memory_data(RETRO_MEMORY_RTC) : NULL;
	memset(&g_standin, 0, sizeof g_standin);
	if (!g_rtc || (g_rtc_size > sizeof g_rtc_shadow && g_rtc_size != RTC_ARQ)) g_rtc_size = 0;
	g_rtc_read = false;
	g_rtc_seen = g_rtc_back = 0;
	g_rtc_retry = 0;
	if (g_rtc_size) {
		snprintf(g_rtc_path, sizeof g_rtc_path, "%s/%s.rtc", save_dir ? save_dir : ".", name);
		g_rtc_dirty = true;
		rtc_load();
	}

	/* Measured: SRAM size is per GAME, not per system. Probotector reports 0,
	 * Final Fantasy on the same core reports 8 KB. A game with no battery must
	 * produce no file at all rather than an empty one. */
	if (!g_sram_size || !g_sram) {
		logf_(DIATOM_LOG_INFO, "save: no battery in this game");
		return true;
	}

	snprintf(g_sram_path, sizeof g_sram_path, "%s/%s.srm",
	         save_dir ? save_dir : ".", name);

	g_srm_keep = false;
	g_save_told[0] = g_save_told[1] = false;
	f = fopen(g_sram_path, "rb");
	if (f) {
		size_t got = 0;
		long   n;
		bool   mbc2;

		fseek(f, 0, SEEK_END);
		n = ftell(f);
		rewind(f);
		mbc2 = mbc2_load(c, f, n);
		if (!mbc2) {
			rewind(f);
			got = fread(g_sram, 1, g_sram_size, f);
		}
		/* Of a longer file this core would write only the start, and another core may
		 * use the rest (a header that gives 2 KB, a game that uses 8). */
		g_srm_keep = mbc2 || (n > 0 && (size_t)n > g_sram_size);
		if (mbc2)
			logf_(DIATOM_LOG_INFO, "save: MBC2, converted %s, %ld bytes, to %zu",
			      g_sram_path, n, g_sram_size);
		else if ((size_t)n != g_sram_size)
			/* A core that changed its layout between versions. Load what fits
			 * and say so: a partial load usually still yields a working save,
			 * whereas refusing guarantees the player loses it. */
			logf_(DIATOM_LOG_WARN,
			      "save: %s is %ld bytes, core wants %zu; loaded %zu",
			      g_sram_path, n, g_sram_size, got);
		else
			logf_(DIATOM_LOG_INFO, "save: loaded %zu bytes from %s",
			      got, g_sram_path);
		fclose(f);
	}

	g_shadow  = malloc(g_sram_size);
	g_staging = malloc(g_sram_size);
	if (!g_shadow || !g_staging) {
		free(g_shadow); free(g_staging);
		g_shadow = g_staging = NULL;
		g_sram_size = 0;
		return false;
	}
	memcpy(g_shadow, g_sram, g_sram_size);
	g_last_write = now_us();

	/* The last game's shutdown left g_stop set, and maybe g_pending. Kept,
	 * the new writer quit on arrival and every later save waited on a thread
	 * that was gone - or wrote this game's uninitialized staging buffer once,
	 * when an orphaned g_pending let it past the check (plorpos-gkd.75). */
	g_stop = g_pending = g_busy = false;
	g_failed = false;
	if (pthread_create(&g_writer, NULL, writer, NULL) == 0)
		g_running = true;
	else
		logf_(DIATOM_LOG_WARN, "save: no writer thread; flushing on exit only");
	return true;
}

/* Around every core_run(): rtcfile.h. */
void diatom_save_rtc_hold(void)
{
	const bool said = g_standin.base != 0;

	if (!g_rtc_size) return;
	rtc_hold(&g_standin, g_rtc, g_rtc_size, (int64_t)time(NULL));
	if (g_standin.held && !said)
		logf_(DIATOM_LOG_WARN, "save: this console's clock is behind the game's; %s left as it is",
		      g_rtc_path);
}

void diatom_save_rtc_release(void)
{
	if (g_rtc_size) rtc_release(&g_standin, g_rtc, g_rtc_size);
}

/* arqGBA reads its clock file at its first frame, and a state loaded before that puts the state's
 * clock in its place, stopped since the state was made: every resumed game's clock would lose the
 * time the console was off. After a frame it keeps the clock it has. So: does it need that frame,
 * with this state, or the kept one that state_load() takes in its place, about to be loaded? */
bool diatom_save_rtc_wants_frame(const char *state)
{
	char kept[1100];

	if (!g_rtc_size || !g_rtc_read) return false;
	return access(state, F_OK) == 0 ||
	       (snprintf(kept, sizeof kept, "%s.kept", state) < (int)sizeof kept && access(kept, F_OK) == 0);
}

/* A file whose base is ahead of the console's clock is still a good one: it is copied to
 * <name>.rtc.ahead.<base> before a clock the game has set is written. Copied, so that it is still the .rtc
 * if that write fails (TortOS plorpos-o9lo). False if it could not be. */
static bool rtc_keep_ahead(void)
{
	uint8_t in[9];
	char    kept[1064];
	size_t  n;
	FILE   *f = fopen(g_rtc_path, "rb");

	if (!f) return true;
	n = fread(in, 1, sizeof in, f);
	fclose(f);
	if (!rtc_ahead(in, n, (int64_t)time(NULL))) return true;
	snprintf(kept, sizeof kept, "%s.ahead.%llu", g_rtc_path, (unsigned long long)rtc_le(in, (int)n));
	if (access(kept, F_OK) == 0) return true;    /* by a try before this one */
	logf_(DIATOM_LOG_WARN, "save: keeping the clock that was ahead as %s", kept);
	return write_atomic(kept, in, n);
}

/* The clock's base time, when it differs from what is on the card (or there is no file yet).
 * False when it had to be written and was not. */
static bool rtc_flush(void)
{
	uint8_t card[RTC_CARD];

	if (!g_rtc_size) return true;
	if (g_rtc_size == RTC_ARQ) {
		if (!rtc_from_arq(g_rtc, card) || (!g_rtc_dirty && !rtc_moved(card, g_rtc_shadow, g_rtc_back))) return true;
		if (!write_atomic(g_rtc_path, card, sizeof card)) {
			save_told(false, true);
			g_rtc_retry = now_us() + WRITE_INTERVAL_US;
			return false;
		}
		save_told(true, true);
		memcpy(g_rtc_shadow, card, sizeof card);
		g_rtc_back = 0;
		g_rtc_dirty = false;
		g_rtc_retry = 0;
		return true;
	}
	if (g_standin.held && rtc_le(g_rtc, (int)g_rtc_size) == g_standin.base) return true; /* never the stand-in */
	if (!g_rtc_dirty && !memcmp(g_rtc, g_rtc_shadow, g_rtc_size)) return true;
	if (!rtc_keep_ahead() || !write_atomic(g_rtc_path, g_rtc, g_rtc_size)) {
		save_told(false, true);
		g_rtc_retry = now_us() + WRITE_INTERVAL_US;
		return false;
	}
	save_told(true, true);
	memcpy(g_rtc_shadow, g_rtc, g_rtc_size);
	g_rtc_dirty = false;
	g_rtc_retry = 0;
	return true;
}

/* The console's clock put right while a game runs, by the network or by hand. From the core's own
 * saved time, not time(NULL): it is what the core went by in the frame just run. */
static void rtc_note_back(void)
{
	uint8_t card[RTC_CARD];
	int64_t t;

	if (g_rtc_size != RTC_ARQ || !rtc_from_arq(g_rtc, card)) return;
	t = (int64_t)rtc_le(card + 40, 8);
	if (g_rtc_seen && t < g_rtc_seen) {
		g_rtc_back += g_rtc_seen - t;
		logf_(DIATOM_LOG_INFO, "save: this console's clock went back %lld s; the game's clock file stays",
		      (long long)(g_rtc_seen - t));
	}
	g_rtc_seen = t;
}

bool diatom_save_tick(void)
{
	rtc_note_back();
	if (g_rtc_size && !g_rtc_dirty && now_us() >= g_rtc_retry &&
	    (g_rtc_size == RTC_ARQ || memcmp(g_rtc, g_rtc_shadow, g_rtc_size))) rtc_flush();
	if (!g_sram_size || !g_running) return false;
	/* memcmp of at most 128 KB, tens of microseconds. Cheap enough to do every
	 * frame, and most frames find nothing: only games that actually save touch
	 * this. NES carts are the exception - they use battery RAM as work RAM and
	 * change it constantly, which is what the interval is really bounding. */
	if (!srm_unsaved()) return false;
	if (now_us() - g_last_write < WRITE_INTERVAL_US) return false;

	pthread_mutex_lock(&g_mx);
	/* Still writing the last one, which it reads from g_staging unlocked.
	 * Try again next frame rather than tear it. */
	if (g_busy) { pthread_mutex_unlock(&g_mx); return false; }
	memcpy(g_staging, g_sram, g_sram_size);
	memcpy(g_shadow,  g_sram, g_sram_size);
	g_pending = true;
	pthread_cond_signal(&g_cv);
	pthread_mutex_unlock(&g_mx);
	g_last_write = now_us();
	return true;
}

/* Now rather than at the next interval, and returns once it is on the card.
 * Through the writer, never beside it: a second writer would share its .tmp,
 * and a write it had queued could land after this newer one. False when it is
 * not on the card; it still counts as unsaved then. */
bool diatom_save_now(void)
{
	bool ok;

	if (!g_running) return diatom_save_flush();
	ok = rtc_flush();

	pthread_mutex_lock(&g_mx);
	/* The writer reads g_staging outside the lock while it is busy. */
	while (g_busy)
		pthread_cond_wait(&g_done, &g_mx);
	if (srm_unsaved()) {
		memcpy(g_staging, g_sram, g_sram_size);
		memcpy(g_shadow,  g_sram, g_sram_size);
		g_pending = true;
		pthread_cond_signal(&g_cv);
	}
	while (g_pending || g_busy)
		pthread_cond_wait(&g_done, &g_mx);
	ok = !g_failed && ok;
	pthread_mutex_unlock(&g_mx);
	g_last_write = now_us();
	return ok;
}

/* The pause's version: the write is started and nobody waits for it. A busy
 * writer is already putting the last one on the card; whatever is still dirty
 * after it is what FLUSH finds, before a sleep, and the shutdown flush finds,
 * before an exit. Nothing here makes the 60 s interval any longer. */
void diatom_save_kick(void)
{
	if (!g_sram_size || !g_running) return;
	pthread_mutex_lock(&g_mx);
	if (!g_busy && !g_pending && srm_unsaved()) {
		memcpy(g_staging, g_sram, g_sram_size);
		memcpy(g_shadow,  g_sram, g_sram_size);
		g_pending = true;
		pthread_cond_signal(&g_cv);
		g_last_write = now_us();
	}
	pthread_mutex_unlock(&g_mx);
}

bool diatom_save_flush(void)
{
	bool ok = rtc_flush();

	if (!g_sram_size || !srm_unsaved()) return ok;

	/* Synchronous on purpose. This runs on the exit and signal paths, where a
	 * stall costs nothing and a missed write costs the player's progress. */
	g_failed = !srm_write(g_sram);
	if (g_failed) return false;
	memcpy(g_shadow, g_sram, g_sram_size);
	logf_(DIATOM_LOG_INFO, "save: flushed %zu bytes to %s",
	      g_sram_size, g_sram_path);
	return ok;
}

void diatom_save_shutdown(void)
{
	if (g_running) {
		pthread_mutex_lock(&g_mx);
		g_stop = true;
		pthread_cond_signal(&g_cv);
		pthread_mutex_unlock(&g_mx);
		pthread_join(g_writer, NULL);
		g_running = false;
	}
	g_save_told[0] = g_save_told[1] = false;   /* said again if it is lost for good */
	diatom_save_flush();
	free(g_shadow); free(g_staging);
	g_shadow = g_staging = NULL;
	g_sram_size = 0;
	g_rtc_size = 0;
}

/* A `<state>.loading` marker (see STATES ACROSS A CORE UPDATE) left by a crashed
 * attempt must not outlive the state it was about: a good state saved over it,
 * or loaded cleanly by a same-version core, would otherwise be set aside by a
 * later version bump. One unlink, no stat; almost always ENOENT. */
static void marker_clear(const char *path)
{
	char m[1100];

	if (snprintf(m, sizeof m, "%s.loading", path) < (int)sizeof m) unlink(m);
}

/* ============================================================================
 * A STATE THE CORE REFUSED IS KEPT (TortOS plorpos-0spp.53).
 * ============================================================================
 *
 * The case it is for: a DS state made without BIOS dumps cannot be resumed once
 * the dumps are on the card, and the reverse. The core says so and the game
 * starts from the beginning - and the exit autosave then wrote over the one
 * state that adding or removing three files would have brought back.
 *
 * So a state the core itself said no to is remembered for the session, and the
 * first save over it moves it to `<state>.kept` instead (its picture,
 * <name>.bmp, to <name>.bmp.kept). A load the core refuses, or that finds no
 * state, tries the kept one; if that loads the two change places, so each BIOS
 * setup finds its own state again however often the files come and go. One kept
 * file per state, never more: a newer refused one replaces it.
 *
 * Moved at the save and not at the refusal, so a crash in between leaves the
 * slot as it was and the launcher's list never loses a slot.
 *
 * The same for a whole state of another version whose size this core does not
 * take: the core is never asked, but the state is the player's, and a build
 * that takes it finds it again. With a kept one already there, the state in
 * the slot (the newer) replaces it, unless the kept one is of a size this core
 * takes and the slot's is not. Not kept: a damaged file, and one its header
 * rules out (another core's, STATE_DENY, CORE_NEVER). On Android those are kept
 * as well: a core that is swapped there does not cost the player his state. */
static int refused_find(const char *path)
{
	int i;

	for (i = 0; i < REFUSED_MAX; i++)
		if (!strcmp(g_refused[i], path)) return i;
	return -1;
}

static void refused_set(const char *path, bool on)
{
	int i = refused_find(path);

	if (!on) { if (i >= 0) g_refused[i][0] = '\0'; return; }
	if (i < 0 && (i = refused_find("")) >= 0)
		snprintf(g_refused[i], sizeof g_refused[i], "%s", path);
}

/* The picture the launcher keeps beside a state: <name>.state, <name>.bmp. */
static bool state_bmp(const char *path, char *out, size_t n)
{
	size_t len = strlen(path);

	if (len < 6 || strcmp(path + len - 6, ".state") != 0) return false;
	return snprintf(out, n, "%.*s.bmp", (int)(len - 6), path) < (int)n;
}

/* path -> path.kept, or back. A picture that is not there must not leave the
 * other state's behind in its place. */
static bool kept_move(const char *path, bool aside)
{
	char k[1100], b[1100], bk[1110];

	if (snprintf(k, sizeof k, "%s.kept", path) >= (int)sizeof k) return false;
	if (replace_file_sync(aside ? path : k, aside ? k : path) != 0) return false;
	if (state_bmp(path, b, sizeof b)) {
		snprintf(bk, sizeof bk, "%s.kept", b);
		if (replace_file_sync(aside ? b : bk, aside ? bk : b) != 0) unlink(aside ? bk : b);
	}
	return true;
}

/* Before a save: true when a refused state was moved out of its way. */
static bool kept_aside(const char *path)
{
	if (refused_find(path) < 0 || !kept_move(path, true)) return false;
	refused_set(path, false);
	logf_(DIATOM_LOG_INFO, "state: the refused %s is kept as .kept", path);
	return true;
}

/* That save failed: the slot is as it was. */
static void kept_undo(const char *path)
{
	if (kept_move(path, false)) refused_set(path, true);
}

/* The kept state is the one that loaded: it takes the slot back, and what was
 * there (if anything) is the kept one now. */
static void kept_swap(const char *path)
{
	SAVING;   /* between its renames the slot is empty */
	char t[1100], b[1100] = "", bt[1110] = "", to[1110];
	bool had;

	if (snprintf(t, sizeof t, "%s.swap", path) >= (int)sizeof t) return;
	had = rename(path, t) == 0;
	if (!had && access(path, F_OK) == 0) return;    /* never over a state still there */
	if (had && state_bmp(path, b, sizeof b)) {
		snprintf(bt, sizeof bt, "%s.swap", b);
		if (rename(b, bt) != 0) unlink(bt);
	}
	kept_move(path, false);
	if (!had) return;
	snprintf(to, sizeof to, "%s.kept", path);
	replace_file_sync(t, to);
	if (b[0]) {
		snprintf(to, sizeof to, "%s.kept", b);
		replace_file_sync(bt, to);
	}
}

/* ============================================================================
 * A SAVE NEWER THAN THE RESUME POINT (TortOS plorpos-lxzb.17).
 * ============================================================================
 *
 * A state brings its own copy of the save memory. Resumed over a .srm that
 * changed after it was made - synced from another device, copied in, or saved
 * in the game before a power loss - it takes the player back, and the next
 * in-game save writes over the newer one.
 *
 * So a state carries a hash of the .srm as it was on the card, and a resume
 * whose .srm is a different one is not done: the game starts from the save.
 * The state moves to the free slot the launcher named (RUN older=), or with
 * none it is kept like a refused one. By content and not by time: a device's
 * clock can be wrong. Only a resume asks; a slot the player picks just loads.
 *
 * The card may refuse the .srm, take the state, and take the .srm later: at the
 * exit, say (pdroid-ru5.10). So the state has the hash of its own save memory
 * too, and a .srm that is exactly that is no newer one.
 *
 * Not checked: a state from before this, and a .srm that is gone. A core that
 * writes its own files: CUT OFF IN PLAY, below. */
#define SRM_TAG "SRM1"

/* FNV-1a, 64 bits. */
#define FNV_START 0xcbf29ce484222325ull
static uint64_t fnv(uint64_t h, const uint8_t *b, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
	return h;
}

/* A state as it lies on the card, its header (but for the sum) and the `n` bytes after it. A core may take a damaged
 * state and go on in a broken game, or refuse it, and then it was kept like a whole one (TortOS plorpos-287p). */
static void state_sum(struct state_header h, const uint8_t *b, size_t n, uint8_t out[4])
{
	uint64_t x;
	uint32_t v;

	memset(h.sum, 0, sizeof h.sum);
	x = fnv(fnv(FNV_START, (const uint8_t *)&h, sizeof h), b, n);
	v = (uint32_t)(x ^ x >> 32);
	memcpy(out, &v, 4);
}

/* Of the file on the card. False when there is none. */
static bool srm_hash(uint8_t out[8])
{
	uint8_t  b[16384];
	uint64_t h = FNV_START;
	size_t   n;
	FILE    *f = fopen(g_sram_path, "rb");
	bool     ok;

	if (!f) return false;
	while ((n = fread(b, 1, sizeof b, f)) > 0) h = fnv(h, b, n);
	ok = !ferror(f);
	fclose(f);
	memcpy(out, &h, 8);
	return ok;
}

static void srm_mark(struct state_header *h)
{
	if (!g_sram_path[0]) return;
	memcpy(h->srm_tag, SRM_TAG, 4);
	h->srm_there = srm_hash(h->srm_hash);
}

static bool srm_newer(const char *path)
{
	struct state_header h;
	uint8_t now[8];
	FILE   *f;
	bool    ok;

	if (!g_sram_path[0] || !(f = fopen(path, "rb"))) return false;
	ok = fread(&h, 1, sizeof h, f) == sizeof h;
	fclose(f);
	if (!ok || memcmp(h.magic, STATE_MAGIC, sizeof h.magic) != 0 ||
	    memcmp(h.srm_tag, SRM_TAG, 4) != 0 || !srm_hash(now)) return false;
	if (memcmp(h.srm_own, (uint8_t[8]){ 0 }, 8) != 0 && !memcmp(now, h.srm_own, 8)) return false;
	return !h.srm_there || memcmp(now, h.srm_hash, 8) != 0;
}

/* ============================================================================
 * CUT OFF IN PLAY (TortOS plorpos-qzit).
 * ============================================================================
 *
 * The same loss where the core writes the save files itself (a Dreamcast's
 * memory card, a PSP's SAVEDATA): saved in the game, then a crash or an empty
 * battery, and the older Auto state came back over the newer save.
 *
 * So while a game runs, `<auto state>.playing` holds a print of its save
 * folder as it was when the Auto state last was the newest there is. A start
 * that finds the file was cut off; if the folder is another one by then, the
 * save is newer and the state is not resumed (diatom_state_resume). One there
 * already stays as it is until the next Auto state, however many starts are
 * cut off or do not resume.
 *
 * An Auto state on the card renews it, or, with the game stopped, removes it:
 * the state and the saves agree, and what another game or device then changes
 * in the folder is no sign of anything. It is back before the game runs on.
 *
 * Dates are only ever compared for a change, in steps of 2 s: what FAT keeps,
 * so a file reads the same after a reboot. */
static char g_play[1100], g_play_dir[1024];   /* the file ("" = no check), the save folder */
static bool g_play_newer;                     /* found at the start: the folder changed */
static bool g_play_held;                      /* the game is stopped: paused, or on its way out */

#if defined(PLATFORM_ANDROID)
/* A file renamed over another keeps, below Android's shared storage, the other's date: seen at once or only when a
 * cache is dropped, a reboot for one. Then a new save looks like the old one, or an old one new. The cores that replace
 * a save so have small ones (an N64 Controller Pak, fake-08's .kept, an ST-V EEPROM): by contents up to this size.
 * What is written in place, a Dreamcast's memory card or a PSP's save, has its right date. */
#define PLAY_READ_MAX 65536

static bool play_read(const char *path, uint64_t *h)
{
	uint8_t b[16384];
	ssize_t n;
	int     fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0) return false;
	while ((n = read(fd, b, sizeof b)) > 0) *h = fnv(*h, b, (size_t)n);
	close(fd);
	return n == 0;
}
#endif

/* Names, sizes and dates, in any order. Not Diatom's own .srm and .rtc, which
 * SRM_TAG and the state answer for, nor what starts with a dot (Syncthing's),
 * nor PPSSPP's PSP/Cheats, where the codes that are on go at a start. */
static bool play_walk(const char *dir, uint64_t seed, int depth, uint64_t *sum)
{
	char path[1600];
	struct dirent *e;
	struct stat st;
	bool ok = true;
	DIR *d = opendir(dir);

	if (!d) return false;
	while (ok && (errno = 0, e = readdir(d))) {
		const char *n = e->d_name;
		uint64_t h = fnv(seed, (const uint8_t *)n, strlen(n) + 1);

		if (n[0] == '.' || strstr(n, ".srm") || strstr(n, ".rtc")) continue;
		ok = snprintf(path, sizeof path, "%s/%s", dir, n) < (int)sizeof path && lstat(path, &st) == 0;
		if (ok && S_ISDIR(st.st_mode) && !strcmp(n, "Cheats")) continue;
		if (ok && S_ISDIR(st.st_mode)) ok = depth < 8 && play_walk(path, h, depth + 1, sum);
		else if (ok) {
			int64_t v[2] = { st.st_size, st.st_mtime / 2 };

#if defined(PLATFORM_ANDROID)
			uint64_t in = h;

			if (S_ISREG(st.st_mode) && st.st_size <= PLAY_READ_MAX && play_read(path, &in)) v[1] = (int64_t)in;
#endif
			*sum += fnv(h, (const uint8_t *)v, sizeof v);
		}
	}
	if (!e && errno) ok = false;
	closedir(d);
	return ok;
}

/* False when the folder cannot be read: then there is no check. */
static bool play_print(uint64_t *v)
{
	*v = 0;
	return play_walk(g_play_dir, FNV_START, 0, v);
}

static void play_write(uint64_t v)
{
	char b[24];

	write_atomic(g_play, b, (size_t)snprintf(b, sizeof b, "%016" PRIx64 "\n", v));
}

#if defined(PLATFORM_ANDROID)
/* A game swiped away in Recents was cut off too, on Android's word a normal end. Before this one's core changes the
 * folder the games share: the others' files that still agree with it have nothing to tell, and would later take this
 * game's saves for theirs. */
static void play_settle(const char *state)
{
	char dir[1100], path[1400];
	const char *own = strrchr(state, '/');
	uint64_t was, now;
	bool have = false, same;
	struct dirent *e;
	FILE *f;
	DIR  *d;

	if (!own || snprintf(dir, sizeof dir, "%.*s", (int)(own - state), state) >= (int)sizeof dir || !(d = opendir(dir))) return;
	own = strrchr(g_play, '/') + 1;
	while ((e = readdir(d))) {
		size_t n = strlen(e->d_name);

		if (n < 8 || strcmp(e->d_name + n - 8, ".playing") || !strcmp(e->d_name, own)) continue;
		if (!have && !play_print(&now)) break;
		have = true;
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		if (!(f = fopen(path, "r"))) continue;
		same = fscanf(f, "%" SCNx64, &was) == 1 && was == now;
		fclose(f);
		if (same) unlink(path);
	}
	closedir(d);
}
#endif

static bool play_auto(const char *path)
{
	size_t n = strlen(path);

	return g_play[0] && !strncmp(g_play, path, n) && !strcmp(g_play + n, ".playing");
}

static bool play_newer(const char *path) { return g_play_newer && play_auto(path); }

/* The state at path is on the card, and nothing has run since it was made. */
static void play_saved(const char *path)
{
	uint64_t v;

	if (!play_auto(path)) return;
	if (g_play_held) unlink(g_play);
	else if (play_print(&v)) play_write(v);
}

/* The state (kept: its .kept) and its picture to a slot that is free; never
 * over one that is not. */
static bool older_move(const char *path, bool kept, const char *slot)
{
	const char *k = kept ? ".kept" : "";
	char f[1100], b[1100], bf[1110], sb[1100];

	if (!slot[0] || access(slot, F_OK) == 0 ||
	    snprintf(f, sizeof f, "%s%s", path, k) >= (int)sizeof f || replace_file_sync(f, slot) != 0) return false;
	if (state_bmp(path, b, sizeof b) && state_bmp(slot, sb, sizeof sb)) {
		snprintf(bf, sizeof bf, "%s%s", b, k);
		if (replace_file_sync(bf, sb) != 0) unlink(sb);
	}
	return true;
}

/* A state's buffers go back to the system, not to the heap: after the first 30 MB state (native PICO-8) glibc has raised
 * its mmap threshold, and 43 MB stayed with the process for as long as the game ran (measured; plorpos-prsg.5). */
static void state_mem_back(void)
{
#ifdef __GLIBC__
	malloc_trim(0);
#endif
}

#if defined(PLATFORM_ANDROID)
/* srm_mark for a game that plays on: the save memory's write has begun and is not
 * waited for, so what is on its way to the card is what counts. */
static void srm_mark_behind(struct state_header *h)
{
	uint64_t v;
	bool     going;

	pthread_mutex_lock(&g_mx);
	going = g_sram_size && (g_pending || g_busy);
	if (going) v = fnv(FNV_START, g_shadow, g_sram_size);
	pthread_mutex_unlock(&g_mx);
	if (!going) { srm_mark(h); return; }
	memcpy(h->srm_tag, SRM_TAG, 4);
	h->srm_there = 1;
	memcpy(h->srm_hash, &v, 8);
}
#endif

/* Header and the core's *payload bytes in one malloc'd buffer; NULL if the core
 * cannot serialise. behind: without waiting for the card. */
static uint8_t *state_raw(diatom_core *c, size_t *payload, bool behind)
{
	struct state_header h;
	struct retro_system_info si;
	uint8_t *buf;
	size_t   n;
	uint64_t t0, own;

	if (!c->serialize_size || !c->serialize) return NULL;

	/* A tray still open from a disc pick would be in the state, and a game
	 * resumed from it would wake to an open lid (plorpos-gkd.47.2). */
	diatom_disk_close(c);

	/* The save memory in the state is the .srm on the card, or the state would
	 * look older than a save it already holds. Nothing to do on an exit. */
	if (!behind) diatom_save_now();

	/* Called immediately before every serialize, never cached. Measured: mGBA
	 * moved 528448 to 462912 within 600 frames of Golden Sun while reporting
	 * quirks 0x0, having never declared CORE_VARIABLE_SIZE. A cached size that
	 * later grows makes saving fail silently. */
	t0 = now_us();
	n = c->serialize_size();
	if (!n) { logf_(DIATOM_LOG_INFO, "state: this core has none"); return NULL; }

	buf = malloc(sizeof h + n);
	if (!buf) return NULL;

	memset(&h, 0, sizeof h);
	memcpy(h.magic, STATE_MAGIC, sizeof h.magic);
	h.version = STATE_VERSION_RAW;
	h.payload = (uint32_t)n;
	c->get_system_info(&si);
	snprintf(h.core_name, sizeof h.core_name, "%s",
	         si.library_name ? si.library_name : "?");
	snprintf(h.core_version, sizeof h.core_version, "%s",
	         si.library_version ? si.library_version : "?");
	h.dualshock = c->controller_type == DIATOM_PAD_DUALSHOCK;
#if defined(PLATFORM_ANDROID)
	if (behind) srm_mark_behind(&h);
	else
#endif
	srm_mark(&h);
	if (g_sram_size) {   /* not after the shutdown: nothing is written then */
		own = fnv(FNV_START, g_sram, g_sram_size);
		memcpy(h.srm_own, &own, 8);
	}
	memcpy(buf, &h, sizeof h);

	if (!c->serialize(buf + sizeof h, n)) {
		logf_(DIATOM_LOG_ERROR, "state: serialize failed");
		free(buf);
		return NULL;
	}
	*payload = n;
	if (n >= 1u << 18) logf_(DIATOM_LOG_INFO, "state: the core took %u ms", (unsigned)((now_us() - t0) / 1000));
	return buf;
}

/* state_raw's n bytes compressed into a second buffer: if that cannot be had, or
 * LZ4 fails, the raw state is still a good state. *total is the file's size. */
static uint8_t *state_pack(uint8_t *buf, size_t n, size_t *total)
{
	uint64_t t0 = now_us();
	struct state_header *h = (struct state_header *)buf;
	int      bound = n <= LZ4_MAX_INPUT_SIZE ? LZ4_compressBound((int)n) : 0;
	uint8_t *z = bound ? malloc(sizeof *h + (size_t)bound) : NULL;
	int      zn = z ? LZ4_compress_default((const char *)buf + sizeof *h,
	                                       (char *)z + sizeof *h, (int)n, bound) : 0;

	if (n >= 1u << 18) logf_(DIATOM_LOG_INFO, "state: LZ4 took %u ms", (unsigned)((now_us() - t0) / 1000));
	*total = sizeof *h + n;
	if (zn <= 0) { free(z); return buf; }
	h->version = STATE_VERSION;
	memcpy(z, h, sizeof *h);
	free(buf);
	*total = sizeof *h + (size_t)zn;
	return z;
}

/* The state to write; NULL if the core cannot serialise. */
static uint8_t *state_build(diatom_core *c, size_t *total, size_t *payload)
{
	uint8_t *buf = state_raw(c, payload, false);

	return buf ? state_pack(buf, *payload, total) : NULL;
}

/* One deferred write at a time. Anything that reads or replaces a state file
 * calls diatom_state_wait first, so a launch straight after a quit loads the
 * state that quit wrote, never the one before it. */
static struct { char path[1088]; uint8_t *buf; size_t total, payload; bool aside; int saving; char play[1100]; } g_lz;
#if defined(PLATFORM_ANDROID)
static bool      g_lz_behind;     /* diatom_state_save_behind's: packed and set aside on the thread too */
static struct { char path[1088]; void *buf; size_t n; } g_lz_pic;   /* and its picture */
static struct { bool on; uint64_t v; } g_lz_print;   /* the save folder as that state knows it, for .playing */
#endif
static pthread_t g_lz_thr;
static bool      g_lz_live;

/* Summed here and not in state_build(): an exit's is on its thread, where nobody waits for it. */
static bool state_write(const char *path, uint8_t *buf, size_t total)
{
	struct state_header h;

	memcpy(&h, buf, sizeof h);
	h.summed = 1;
	state_sum(h, buf + sizeof h, total - sizeof h, h.sum);
	memcpy(buf, &h, sizeof h);
	if (write_file(path, buf, total)) { notsaved_undo(path); return true; }
	notsaved("state", path);
	return false;
}

static void *lazy_write(void *arg)
{
	(void)arg;
#if defined(PLATFORM_ANDROID)
	if (g_lz_behind) {
		/* The save first: a state newer than it is a good one, not the other way round. */
		pthread_mutex_lock(&g_mx);
		while (g_pending || g_busy) pthread_cond_wait(&g_done, &g_mx);
		pthread_mutex_unlock(&g_mx);
		if (g_failed) srm_mark((struct state_header *)g_lz.buf);   /* the old one is still there */
		g_lz.buf = state_pack(g_lz.buf, g_lz.payload, &g_lz.total);
		g_lz.aside = kept_aside(g_lz.path);
	}
#endif
	if (state_write(g_lz.path, g_lz.buf, g_lz.total)) {
		marker_clear(g_lz.path);
		if (g_lz.play[0]) unlink(g_lz.play);
		logf_(DIATOM_LOG_INFO, "state: wrote %zu bytes (%zu on disk) to %s",
		      g_lz.payload, g_lz.total, g_lz.path);
#if defined(PLATFORM_ANDROID)
		/* After the state: cut off in between, the new state is taken for an older one and goes to a slot. The other
		 * way round, the old one would come back over the save. */
		if (g_lz_behind && g_lz_print.on) play_write(g_lz_print.v);
		if (g_lz_behind && g_lz_pic.buf) write_file(g_lz_pic.path, g_lz_pic.buf, g_lz_pic.n);
#endif
	} else if (g_lz.aside)
		kept_undo(g_lz.path);
#if defined(PLATFORM_ANDROID)
	if (g_lz_behind) free(g_lz_pic.buf);
	g_lz_behind = false;
	saving_note(g_lz.saving, -1);
#endif
	free(g_lz.buf);
	g_lz.buf = NULL;
	state_mem_back();
	saving_off(&g_lz.saving);
	return NULL;
}

void diatom_state_wait(void)
{
	if (!g_lz_live) return;
	pthread_join(g_lz_thr, NULL);
	g_lz_live = false;
}

void diatom_play_init(diatom_core *c, const char *save_dir, const char *state)
{
	struct retro_system_info si = { 0 };
	uint64_t was, now;
	FILE *f;
	bool  ok;

	g_play[0] = '\0';
	g_play_newer = g_play_held = false;
	if (!state || !save_dir) return;
	c->get_system_info(&si);
	/* Native PICO-8 refuses a state older than the cart's data by itself, and Splore fills its folder with files. */
	if (si.library_name && !strcmp(si.library_name, "PICO-8 (native)")) return;
	/* Its exit state may still be on its way; another game's is not waited for. */
	if (!strcmp(g_lz.path, state)) diatom_state_wait();
	snprintf(g_play_dir, sizeof g_play_dir, "%s", save_dir);
	if (snprintf(g_play, sizeof g_play, "%s.playing", state) >= (int)sizeof g_play) { g_play[0] = '\0'; return; }
#if defined(PLATFORM_ANDROID)
	play_settle(state);
#endif

	if (!(f = fopen(g_play, "r"))) return;
	ok = fscanf(f, "%" SCNx64, &was) == 1;
	fclose(f);
	if (!ok) unlink(g_play);
	else g_play_newer = play_print(&now) && now != was;
}

void diatom_play_run(bool on)
{
	uint64_t v, t0 = now_us(), t1;

	g_play_held = !on;
	if (!on || !g_play[0] || access(g_play, F_OK) == 0 || !play_print(&v)) return;
	t1 = now_us();
	play_write(v);
	logf_(DIATOM_LOG_INFO, "save: .playing: folder read %u ms, write %u",
	      (unsigned)((t1 - t0) / 1000), (unsigned)((now_us() - t1) / 1000));
}

bool diatom_state_save_lazy(diatom_core *c, const char *path)
{
	SAVING;
	uint8_t *buf;
	size_t   total, payload;

	if (!path) return false;
	diatom_state_wait();
	if (!(buf = state_build(c, &total, &payload))) return false;
	snprintf(g_lz.path, sizeof g_lz.path, "%s", path);
	g_lz.buf = buf; g_lz.total = total; g_lz.payload = payload;
	snprintf(g_lz.play, sizeof g_lz.play, "%s", play_auto(path) ? g_play : "");   /* an exit's: play_saved, on the thread */
	g_lz.saving = saving;            /* the thread's from here: no gap before it runs */
	saving = -1;
#if defined(PLATFORM_ANDROID)
	saving_note(g_lz.saving, 1);
#endif
	g_lz.aside = kept_aside(path);   /* here, not on the thread: the launcher writes the new picture next */
	if (pthread_create(&g_lz_thr, NULL, lazy_write, NULL) == 0) {
		g_lz_live = true;
		return true;
	}
	/* No thread: the same write, in line. */
	lazy_write(NULL);
	return true;
}

#if defined(PLATFORM_ANDROID)
/* For a game that plays on: the frame pays for the core's own copy of itself, a
 * thread for the rest. pic, malloc'd and taken over, is its picture (or NULL).
 * The save memory goes even when there is no path or the core has no states. */
bool diatom_state_save_behind(diatom_core *c, const char *path, void *pic, size_t pic_n, const char *pic_path)
{
	SAVING;
	uint8_t *buf = NULL;
	size_t   payload;

	diatom_state_wait();
	diatom_save_kick();
	/* First: a save the core finishes meanwhile then counts as newer, not as one the state has. */
	g_lz_print.on = path && play_auto(path) && play_print(&g_lz_print.v);
	if (!path || !(buf = state_raw(c, &payload, true))) { free(pic); return false; }
	snprintf(g_lz.path, sizeof g_lz.path, "%s", path);
	snprintf(g_lz_pic.path, sizeof g_lz_pic.path, "%s", pic_path ? pic_path : "");
	g_lz_pic.buf = pic; g_lz_pic.n = pic_n;
	g_lz.buf = buf; g_lz.payload = payload;
	g_lz.aside = false;
	g_lz.play[0] = '\0';      /* the game plays on: .playing is renewed, not removed */
	g_lz_behind = true;
	g_lz.saving = saving;
	saving = -1;
	saving_note(g_lz.saving, 1);
	if (pthread_create(&g_lz_thr, NULL, lazy_write, NULL) == 0) g_lz_live = true;
	else lazy_write(NULL);
	return true;
}

bool diatom_save_writing(void) { return g_writes > 0; }
#endif

bool diatom_state_save(diatom_core *c, const char *path)
{
	SAVING;
	uint8_t *buf;
	size_t   total, payload;
	bool     ok, aside;

	if (!path) return false;
	diatom_state_wait();
	if (!(buf = state_build(c, &total, &payload))) return false;
#if defined(PLATFORM_ANDROID)
	saving_note(saving, 1);   /* from here on, as in the lazy one: never cut off with the slot empty */
#endif
	aside = kept_aside(path);
	ok = state_write(path, buf, total);
	free(buf);
	state_mem_back();
	if (!ok && aside) kept_undo(path);
#if defined(PLATFORM_ANDROID)
	saving_note(saving, -1);
#endif
	if (ok) {
		marker_clear(path);
		play_saved(path);
		logf_(DIATOM_LOG_INFO, "state: wrote %zu bytes (%zu on disk) to %s",
		      payload, total, path);
	}
	return ok;
}

/* ============================================================================
 * DELETE THE MBC2 PAIR THE DAY LIBRETRO SYNCS ITS mGBA FORK.
 * ============================================================================
 *
 * Two builds that write interchangeable states. Particular cores by version,
 * here against Diatom's own scope on purpose; the MBC2 pair temporarily.
 *
 * WHY IT EXISTS. libretro's mGBA segfaults on every MBC2 Game Boy cartridge -
 * a regression in mgba a1b2b23, reported as mgba-emu/mgba#3859 and fixed
 * upstream the same day in 543a1975. That fix is in no downloadable core:
 * libretro builds from its own fork, unsynced since 2026-08-06. TortOS
 * therefore ships a bridge build - libretro's tree at the pinned commit plus
 * upstream's own one-hunk fix - and it reports `0.11.0` rather than
 * `0.11-219-e31759b` only because there is no git in the build container.
 *
 * WHY IT IS SAFE, which is a claim about these two binaries and not a general
 * one. They are the same commit. The patch touches GBMBCSwitchSramBank, which
 * is mapper code; mGBA's state stores sramCurrentBank as an integer and
 * re-derives the pointer on load, so the fix makes loading MORE correct rather
 * than incompatible. Nothing about the serialized layout differs.
 *
 * WHAT IT BUYS. Without it, swapping between the two rejects every save state
 * - gracefully, the game just starts normally - so the day the official core
 * becomes usable again, every player silently loses their resume points.
 * Battery saves are unaffected either way; .srm is raw cartridge RAM with no
 * version in it.
 *
 * WHEN TO REMOVE IT (the MBC2 pair, not the table): as soon as
 * github.com/libretro/mgba carries 543a1975 and TortOS goes back to the fetched
 * core. Then the pair is not merely dead, it is WRONG - it would let a
 * genuinely foreign state through. See TortOS's MGBA-MBC2.md and
 * mk/build-mgba-bridge.sh, which are deleted at the same time. */
static const struct { const char *a, *b; } STATE_TWINS[] = {
	{ "0.11.0", "0.11-219-e31759b" },   /* the MBC2 bridge, and what it patches */
	/* PPSSPP, whose states are never tried unproven (CORE_NEVER): 2.0.1's were loaded and played in 2.0.2 (TortOS
	 * plorpos-0spp.77). The next version needs its own test before it joins. */
	{ "v2.0.1", "v2.0.2" },
};

static bool version_twins(const char *have, const char *want)
{
	size_t i;

	if (strcmp(have, want) == 0) return true;
	for (i = 0; i < sizeof STATE_TWINS / sizeof STATE_TWINS[0]; i++) {
		const char *a = STATE_TWINS[i].a, *b = STATE_TWINS[i].b;

		if ((strcmp(have, a) == 0 && strcmp(want, b) == 0) ||
		    (strcmp(have, b) == 0 && strcmp(want, a) == 0))
			return true;
	}
	return false;
}

/* ============================================================================
 * STATES ACROSS A CORE UPDATE: tried under a safety net.
 * ============================================================================
 *
 * The header check above exists because a core handed a state it did not write
 * has undefined behavior: some cores check and say no (mGBA, armGBA), some
 * leave the machine half-written (DSperate resets itself after a failed load),
 * some say yes and fail later (PPSSPP before its first frame). A version
 * string is the cheapest way to say "the same code wrote this" - and too
 * strict, because most updates leave a core's state layout alone and every
 * player's resume point and slots die with the version bump.
 *
 * So the same core NAME with another version is TRIED (STATE_CORES can forbid
 * it per core), and armGBA's states are tried in arqGBA (STATE_ALIASES, below).
 * Unlike STATE_TWINS (two builds of one commit) nothing here is trusted; the
 * attempt is bracketed:
 *
 *   - a `<state>.loading` marker, created BEFORE anything else is done with
 *     the core. A crash or hang inside the core leaves it behind; the next
 *     start finds it, sets the state aside as `<state>.unloadable` and starts
 *     the game normally instead of dying the same way on every launch (resume
 *     loads the auto state on EVERY launch);
 *   - a size gate: the state's size must equal retro_serialize_size() - the
 *     one thing a layout change nearly always moves - unless the core is
 *     listed as variable-size (mGBA, DSperate and the PokeDaisy cores report
 *     different sizes from one moment to the next), where a half-to-double
 *     window only catches the absurd. The core's own checks do the rest;
 *   - a snapshot of the running game, put back if the core says no, so a
 *     failed (even half-applied) load costs nothing but a notice. No snapshot
 *     (core cannot serialize, > STATE_SNAP_MAX, no memory) means no attempt;
 *   - one log line per attempt, and a NOTICE to the launcher on failure.
 *
 * A state loaded across versions stays on disk as it was; the next save or the
 * exit state is written with the running core's own header, after which the
 * normal path applies. */
#define CORE_NEVER   1u   /* never load another version's state */
#define CORE_VARSIZE 2u   /* its state size varies: window, not equality */

static const struct { const char *name; unsigned flags; } STATE_CORES[] = {
	/* unserialize before the first frame only stores the bytes and says yes;
	 * a bad state is found later, on the emulation thread. Failure cannot be
	 * seen here, so it cannot be rolled back. */
	{ "PPSSPP",    CORE_NEVER },
	{ "mGBA",      CORE_VARSIZE },
	{ "PokeDaisy", CORE_VARSIZE },   /* GBA, GBC (mGBA's state) */
	{ "PokeDaisy DS", CORE_VARSIZE },   /* DSperate's state, padded to its upper bound */
	{ "DSperate",  CORE_VARSIZE },
	/* 0.7.0 reads 0.6.0's sections, and its state grew with them; one it does
	 * not read it refuses, and the game is rolled back. */
	{ "Yabanjin",  CORE_VARSIZE },
	/* PICO-8's own memory, padded to an upper bound that grows with the cart's. Its core refuses what is not from the
	 * same program, shim and device, and leaves the running game alone (TortOS plorpos-prsg.5). */
	{ "PICO-8 (native)", CORE_VARSIZE },
};

/* States known NOT to carry over, by (core name, the version that wrote them):
 * refused exactly as before this change. PokeDaisy DS from plorpOS 2.0.1
 * reports "PokeDaisy DS" / "0.4-one-screen" (DSperate engine 3.3.0). The pair
 * "PokeDaisy DS" 0.4-one-screen -> 1.7.0-beta-desktop is the one exception: it
 * is checked and tried (pdds201_ok, below). PokeDaisy GBA and GBC report "0.3"
 * and stay allowed (same name, so the name alone cannot tell them apart). */
static const struct { const char *name, *old; } STATE_DENY[] = {
	{ "PokeDaisy", "0.4-one-screen" },
	{ "PokeDaisy DS", "0.4-one-screen" },   /* the name the 2.0.1 DS core really reports; but see pdds201_pair */
};

static bool state_denied(const char *name, const char *old)
{
	size_t i;

	for (i = 0; i < sizeof STATE_DENY / sizeof STATE_DENY[0]; i++)
		if (!strcmp(STATE_DENY[i].name, name) && !strcmp(STATE_DENY[i].old, old))
			return true;
	return false;
}

/* The shelf's GBA core was renamed armGBA -> arqGBA with the same lineage;
 * a state names the core that wrote it. old -> new only. Size: the window
 * (v1.6 writes 788796 bytes, v2.4 788824). */
static const struct { const char *from, *to; } STATE_ALIASES[] = {
	{ "armGBA", "arqGBA" },
};

#define STATE_SNAP_MAX (64u << 20)

static bool state_alias(const char *from, const char *to)
{
	size_t i;

	for (i = 0; i < sizeof STATE_ALIASES / sizeof STATE_ALIASES[0]; i++)
		if (!strcmp(STATE_ALIASES[i].from, from) && !strcmp(STATE_ALIASES[i].to, to))
			return true;
	return false;
}

static unsigned core_flags(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof STATE_CORES / sizeof STATE_CORES[0]; i++)
		if (!strcmp(STATE_CORES[i].name, name)) return STATE_CORES[i].flags;
	return 0;
}

/* Whether a state of `payload` bytes may be tried by a core whose own size
 * is `now`. */
static bool state_compat_size_ok(uint32_t payload, size_t now, bool window)
{
	if (!now) return false;
	if (!window) return payload == now;
	return payload >= now / 2 && (uint64_t)payload <= (uint64_t)now * 2;
}

/* The launcher owns the words and the font (as for TOGGLE): it answers with
 * its toast, "State from an older version could not be loaded". A launcher
 * that does not know the line ignores it. Never ERROR: before RUNNING that
 * means the game is dead, and here the game goes on. */
static void compat_notice(const char *path)
{
	diatom_proto_send("NOTICE\tcode=state_compat_failed\tpath=%s", path);
}

/* armGBA 1.6 -> arqGBA 2.4 (plorpos-lxzb): what arqGBA refuses in a 1.6 state.
 *
 * The state is the console's `struct GBA` as it lies in memory behind a 64-byte
 * header (magic 0x3A53424A, sizeof(struct GBA), base 0, event queue), then the
 * libretro layer's trailing fields. 1.6 and 2.4 agree on the struct (size
 * 788712, same offsets; checked by compiling both trees), and 2.4's loader is
 * written to take the shorter trailer (788796 -> 788824: it reads the missing
 * controls/restart/shared fields as zero, 22 bytes of fields + 6 of rounding).
 * What differs is how the CPU's cycle counter is saved. 1.6 stores
 * `cpu.cycles` as it stands, the cycles run since the last event (0, 1, 2 in
 * real states; payload offset 64 + 72 = 136) with time = masterCycles +
 * cycles. 2.4 folds it into the clock first: masterCycles += cycles,
 * globalCycles += cycles, nextEvent -= cycles, cycles = 0, and arqGBA refuses a
 * state where cycles is not 0 (measured on the Zero 28: 10 of 21 states, all
 * with 1 or 2 there, all 11 loaded ones with 0). Doing the same fold on the
 * 1.6 state gives exactly the state 2.4 would have written at that instant,
 * so no time is lost (the first test, only zeroing the byte, was off by the
 * 1-2 cycles). Nothing else is touched: `halted` (offset 348) stays as it was.
 *
 * Applied only to a state that looks exactly like a 1.6 one: written by
 * "armGBA" "1.6", payload 788796, magic and struct size right, base 0. Anything
 * else goes to the core untouched. */
#define A16_PAYLOAD   788796u
#define A16_MAGIC     0x3A53424Au
#define A16_GBA_SIZE  788712u
#define A16_OFF_CYC   136u            /* 64 + offsetof(GBA, cpu.cycles) */
#define A16_OFF_NEXT  140u            /* 64 + offsetof(GBA, cpu.nextEvent) */
#define A16_OFF_MCYC  10312u          /* 64 + offsetof(GBA, timing.masterCycles) */
#define A16_OFF_GCYC  10320u          /* 64 + offsetof(GBA, timing.globalCycles) */

static bool armgba16_fold_cycles(uint8_t *b, uint32_t n)
{
	uint32_t magic, gsize, mcyc;
	uint64_t base, gcyc;
	int32_t  cyc, next;

	if (n != A16_PAYLOAD) return false;
	memcpy(&magic, b, 4); memcpy(&gsize, b + 4, 4); memcpy(&base, b + 8, 8);
	if (magic != A16_MAGIC || gsize != A16_GBA_SIZE || base != 0) return false;
	memcpy(&cyc, b + A16_OFF_CYC, 4);
	if (cyc <= 0 || cyc > 0xFFFF) return false;      /* 0: nothing to do; wild: the core decides */
	memcpy(&next, b + A16_OFF_NEXT, 4);
	memcpy(&mcyc, b + A16_OFF_MCYC, 4);
	memcpy(&gcyc, b + A16_OFF_GCYC, 8);
	mcyc += (uint32_t)cyc;
	gcyc += (uint64_t)cyc;
	if (next != INT32_MAX) next -= cyc;
	cyc = 0;
	memcpy(b + A16_OFF_CYC, &cyc, 4);
	memcpy(b + A16_OFF_NEXT, &next, 4);
	memcpy(b + A16_OFF_MCYC, &mcyc, 4);
	memcpy(b + A16_OFF_GCYC, &gcyc, 8);
	return true;
}

/* PokeDaisy DS 2.0.1 ("PokeDaisy DS" "0.4-one-screen", DSperate 3.3.0) ->
 * PokeDaisy DS 1.7.0-beta-desktop (DSperate 4.6.0) (plorpos-202 day-pdconv).
 *
 * The payload is [u32 n][DSperate state, n bytes][zeros up to the core's
 * padded size]. The PokeDaisy wrapper adds nothing of its own to it (its
 * retro_serialize is DSperate's; the companion, undo and boss states are not
 * in the file) and DSperate's loader reads exactly n. The state is "DSST", a
 * u32 format (4 in 3.3.0 and 4.6.0) and chunks (tag, u32 length, body). 4.6
 * only APPENDS to chunks (SCHD +12: the DsiDsp event; IO +11: sleep, exmemcnt7,
 * RTC irq flag) and a chunk's reader gives a field it has no bytes for its
 * default, so a 3.3.0 state loads as it is: no byte is changed. What a 2.0.1
 * state costs is only the companion's own overlay (it resets on any load).
 * This checks that the payload really is that shape before the core sees it:
 * length fits, "DSST" 4 HEAD first, the chunks add up to n exactly, and
 * everything after n is zero padding. */
static bool pdds201_ok(const uint8_t *b, uint32_t payload)
{
	uint32_t n, fmt, i, len;

	if (payload < 20) return false;
	memcpy(&n, b, 4);
	if (n < 16 || n > payload - 4) return false;
	if (memcmp(b + 4, "DSST", 4) != 0) return false;
	memcpy(&fmt, b + 8, 4);
	if (fmt != 4) return false;
	if (memcmp(b + 12, "HEAD", 4) != 0) return false;
	for (i = 8; i < n; ) {                           /* chunks, relative to b + 4 */
		if (n - i < 8) return false;
		memcpy(&len, b + 4 + i + 4, 4);
		if (len > n - i - 8) return false;
		i += 8 + len;
	}
	if (i != n) return false;
	for (i = 4 + n; i < payload; i++)
		if (b[i]) return false;
	return true;
}

static bool pdds201_pair(const char *oname, const char *over, const char *nname, const char *nver)
{
	return !strcmp(oname, "PokeDaisy DS") && !strcmp(over, "0.4-one-screen") &&
	       !strcmp(nname, "PokeDaisy DS") && !strcmp(nver, "1.7.0-beta-desktop");
}

/* Every state goes to the core through here. A core may load part of one, the
 * battery memory and the clock included, and then refuse it, and the save on
 * the card would follow. So a refusal puts those two back as they were.
 *
 * Only those two, not a snapshot like state_compat_try's: that is the whole
 * machine serialized, tens of MB on N64, PSP and DS, at every resume that
 * works. This is one memcpy, 128 KB at most in nearly every game. The writer
 * thread cannot see the half-loaded memory: it reads g_staging, which only
 * this thread fills, and not from inside the core. */
static bool state_unserialize(diatom_core *c, const void *buf, size_t n)
{
	static const unsigned id[2] = { RETRO_MEMORY_SAVE_RAM, RETRO_MEMORY_RTC };
	const bool has = c->get_memory_data && c->get_memory_size;
	uint8_t *was[2] = { NULL, NULL };
	size_t   len[2] = { 0, 0 };
	bool     ok = true;
	void    *p;
	int      i;

	for (i = 0; has && i < 2; i++) {
		len[i] = c->get_memory_size(id[i]);
		p = len[i] ? c->get_memory_data(id[i]) : NULL;
		if (!p) continue;
		if ((was[i] = malloc(len[i]))) memcpy(was[i], p, len[i]);
		else ok = false;
	}
	if (!ok) logf_(DIATOM_LOG_ERROR, "state: no memory to keep the save in, not tried");
	else if (!(ok = c->unserialize(buf, n)))
		for (i = 0; i < 2; i++)       /* asked again: the core may have moved it */
			if (was[i] && c->get_memory_size(id[i]) == len[i] &&
			    (p = c->get_memory_data(id[i]))) memcpy(p, was[i], len[i]);
	free(was[0]);
	free(was[1]);
	return ok;
}

/* A load in a running game: a core that took part of a state before it refused it would leave the player in a
 * broken machine, so the game goes back to where it was (TortOS plorpos-o9lo). Not for the one at the start: it would
 * cost every launch a snapshot, of a machine that has not run a frame yet. No snapshot to be had: as at the start. */
static bool g_live;

static bool state_live_try(diatom_core *c, const void *buf, size_t n)
{
	size_t   sn = c->serialize_size && c->serialize ? c->serialize_size() : 0;
	uint8_t *snap = sn && sn <= STATE_SNAP_MAX ? malloc(sn) : NULL;
	bool     ok;

	if (snap && !c->serialize(snap, sn)) { free(snap); snap = NULL; }
	ok = state_unserialize(c, buf, n);
	if (!ok && snap)
		logf_(DIATOM_LOG_WARN, state_unserialize(c, snap, sn) ? "state: refused, the game is as it was"
		                                                      : "state: refused, and so was the way back");
	free(snap);
	return ok;
}

/* Snapshot, load, roll back. The marker is already down. */
static bool state_compat_try(diatom_core *c, const uint8_t *buf, uint32_t n,
                             const char **why)
{
	size_t   sn = c->serialize_size();
	uint8_t *snap = sn && sn <= STATE_SNAP_MAX ? malloc(sn) : NULL;
	bool     ok;

	if (!snap || !c->serialize(snap, sn)) {
		free(snap);
		*why = "no snapshot to roll back to, not tried";
		return false;
	}
	ok = state_unserialize(c, buf, n);
	*why = "loaded";
	if (!ok) {
		*why = "refused by the core, rolled back";
		if (!state_unserialize(c, snap, sn)) {
			*why = "refused by the core, rollback refused too, game reset";
			if (c->reset) c->reset();
		}
	}
	free(snap);
	return ok;
}

/* Worst to best. NO: absent, damaged, or ruled out by its header. UNFIT: a
 * whole state of another version, of a size this one does not take. REFUSED:
 * the core said no. */
enum { LOAD_NO, LOAD_UNFIT, LOAD_REFUSED, LOAD_OK };

/* A state made with the other pad type: the game in it has already asked what
 * is in the port and would not ask again. Pull the pad out and put this
 * game's back, which pcsx_rearmed shows the game as half a second unplugged.
 * The core does this itself for a load in a running game, but not for one
 * before the first frame - the resume at launch. */
static void pad_fit(diatom_core *c, const struct state_header *h)
{
	if (!!h->dualshock == (c->controller_type == DIATOM_PAD_DUALSHOCK)) return;
	c->set_controller_port_device(0, RETRO_DEVICE_NONE);
	c->set_controller_port_device(0, c->controller_type);
}

/* A damaged state is worth nothing, and passed over without a word. Not native
 * PICO-8's: its player is told, and it is kept unless an older one is
 * (pdroid-0v3.10). */
static int state_damaged(diatom_core *c, const char *path, bool *tell)
{
#if defined(PLATFORM_ANDROID)
	struct retro_system_info si = {0};
	char kept[1100];

	c->get_system_info(&si);
	if (si.library_name && !strcmp(si.library_name, "PICO-8 (native)")) {
		*tell = true;
		if (snprintf(kept, sizeof kept, "%s.kept", path) < (int)sizeof kept && access(kept, F_OK) != 0) return LOAD_UNFIT;
	}
#else
	(void)c; (void)path; (void)tell;
#endif
	return LOAD_NO;
}

/* True too for one from before the sum. */
static bool state_whole(const struct state_header *h, const uint8_t *b, size_t n)
{
	uint8_t sum[4];

	if (h->summed != 1) return true;
	state_sum(*h, b, n, sum);
	return !memcmp(sum, h->sum, 4);
}

/* *tell: the player should hear that an older version's state did not load. */
static int state_load_file(diatom_core *c, const char *path, bool *tell)
{
	struct state_header h;
	struct retro_system_info si;
	uint8_t *buf, *z = NULL;
	FILE    *f;
	long     zn = 0;
	bool     ok, compat = false, window = false, foreign = false;
	char     marker[1100];

	f = fopen(path, "rb");
	if (!f) return LOAD_NO;                     /* absent is not an error */

	if (fread(&h, 1, sizeof h, f) != sizeof h ||
	    memcmp(h.magic, STATE_MAGIC, sizeof h.magic) != 0 ||
	    (h.version != STATE_VERSION && h.version != STATE_VERSION_RAW)) {
		logf_(DIATOM_LOG_WARN, "state: %s is not a Diatom state", path);
		fclose(f);
		return state_damaged(c, path, tell);
	}

	/* A state is only meaningful to the exact core that wrote it. Refusing is
	 * the whole point of the header: the caller falls back to starting the
	 * game normally, which is right, where handing a core a foreign state is
	 * undefined behavior. */
	c->get_system_info(&si);
	if (strcmp(h.core_name, si.library_name ? si.library_name : "?") != 0 ||
	    !version_twins(h.core_version,
	                   si.library_version ? si.library_version : "?")) {
		const char *nn = si.library_name ? si.library_name : "?";
		const char *nv = si.library_version ? si.library_version : "?";
		bool same = strcmp(h.core_name, nn) == 0;
		unsigned fl = core_flags(nn);

		if (c->serialize_size && c->serialize &&
		    ((same && !(fl & CORE_NEVER) &&
		      (!state_denied(nn, h.core_version) || pdds201_pair(h.core_name, h.core_version, nn, nv))) || (!same && state_alias(h.core_name, nn)))) {
			compat = true;
			window = !same || (fl & CORE_VARSIZE);
		} else {
			logf_(DIATOM_LOG_WARN, "state: %s was written by %s %s, this is %s %s",
			      path, h.core_name, h.core_version, nn, nv);
#if defined(PLATFORM_ANDROID)
			foreign = true;   /* read below, for a whole one is kept */
#else
			fclose(f);
			return LOAD_NO;
#endif
		}
	}
	if (compat) {
		/* Only here, so every other load pays nothing for the guard. */
		const char *nn = si.library_name ? si.library_name : "?";
		const char *nv = si.library_version ? si.library_version : "?";

		if (snprintf(marker, sizeof marker, "%s.loading", path) >= (int)sizeof marker) {
			fclose(f);
			return LOAD_NO;
		}
		if (access(marker, F_OK) == 0) {
			char aside[sizeof marker + 16];
			snprintf(aside, sizeof aside, "%s.unloadable", path);
			fclose(f);
			if (replace_file_sync(path, aside) != 0) unlink(path);
			unlink(marker);
			logf_(DIATOM_LOG_ERROR, "state: %s %s -> %s %s: the last try did not return; set aside (%s)",
			      h.core_name, h.core_version, nn, nv, aside);
			*tell = true;
			return LOAD_NO;
		}
	}
	buf = malloc(h.payload);
	if (!buf) { fclose(f); return LOAD_NO; }
	/* What follows the header: the LZ4 block, or the raw payload. */
	if (fseek(f, 0, SEEK_END) == 0) zn = ftell(f) - (long)sizeof h;
	if (h.version == STATE_VERSION) {
		if (zn > 0 && zn <= LZ4_MAX_INPUT_SIZE &&
		    fseek(f, (long)sizeof h, SEEK_SET) == 0 && (z = malloc((size_t)zn)) &&
		    fread(z, 1, (size_t)zn, f) == (size_t)zn && state_whole(&h, z, (size_t)zn) &&
		    h.payload <= (uint32_t)INT32_MAX &&
		    LZ4_decompress_safe((const char *)z, (char *)buf, (int)zn,
		                        (int)h.payload) == (int)h.payload)
			ok = true;
		else
			ok = false;
		free(z);
	} else
		ok = fseek(f, (long)sizeof h, SEEK_SET) == 0 &&
		     fread(buf, 1, h.payload, f) == h.payload && state_whole(&h, buf, h.payload);
	fclose(f);
	if (!ok) {
		logf_(DIATOM_LOG_WARN, "state: %s is truncated or damaged", path);
		free(buf);
		return state_damaged(c, path, tell);
	}

	if (foreign) {
		free(buf);
		return h.payload && (h.version == STATE_VERSION || zn == (long)h.payload) ? LOAD_UNFIT : LOAD_NO;
	}

	/* After the read, so only a whole state counts as one worth keeping. */
	if (compat && !state_compat_size_ok(h.payload, c->serialize_size(), window)) {
		bool whole = h.payload && (h.version == STATE_VERSION || zn == (long)h.payload);

		logf_(DIATOM_LOG_WARN, "state: %s %s -> %s %s: size %u does not fit (core %zu), not tried",
		      h.core_name, h.core_version, si.library_name ? si.library_name : "?",
		      si.library_version ? si.library_version : "?", (unsigned)h.payload,
		      c->serialize_size());
		free(buf);
		*tell = true;
		return whole ? LOAD_UNFIT : LOAD_NO;
	}

	if (compat) {
		/* The marker goes down before the core is touched at all, the
		 * snapshot included, and comes up only after the core has returned. */
		const char *why = "marker not writable, not tried";
		int fd = open(marker, O_WRONLY | O_CREAT | O_TRUNC, 0644);

		ok = false;
		if (fd >= 0) {
			close(fd);
			/* Only the PokeDaisy DS 2.0.1 state in the 1.7 core: checked, not changed. */
			if (pdds201_pair(h.core_name, h.core_version, si.library_name ? si.library_name : "?",
			                 si.library_version ? si.library_version : "?") &&
			    !pdds201_ok(buf, h.payload)) {
				why = "not the shape of a 2.0.1 DS state, not tried";
				unlink(marker);
				logf_(DIATOM_LOG_WARN, "state: %s %s -> %s %s: %s", h.core_name, h.core_version,
				      si.library_name, si.library_version, why);
				*tell = true;
				free(buf);
				return LOAD_NO;
			}
			/* Only the armGBA 1.6 state in arqGBA, once, on this copy. */
			if (!strcmp(h.core_name, "armGBA") && !strcmp(h.core_version, "1.6") &&
			    si.library_name && !strcmp(si.library_name, "arqGBA"))
				armgba16_fold_cycles(buf, h.payload);
			ok = state_compat_try(c, buf, h.payload, &why);
			unlink(marker);
		}
		logf_(ok ? DIATOM_LOG_INFO : DIATOM_LOG_WARN, "state: %s %s -> %s %s: %s",
		      h.core_name, h.core_version,
		      si.library_name ? si.library_name : "?",
		      si.library_version ? si.library_version : "?", why);
		if (!ok) *tell = true;
		free(buf);
		if (ok) { pad_fit(c, &h); diatom_cheevos_runtime_reset(); }
		return ok ? LOAD_OK : LOAD_REFUSED;
	}
	ok = g_live ? state_live_try(c, buf, h.payload) : state_unserialize(c, buf, h.payload);
	marker_clear(path);
	free(buf);
	logf_(DIATOM_LOG_INFO, "state: %s %s",
	      ok ? "restored" : "REFUSED by core:", path);

	/* Here rather than at the three call sites. A loaded state is a different
	 * point in the game's history, so half-finished achievement progress -
	 * hit counts, and the previous frame every delta is measured against -
	 * belongs to a timeline that no longer exists. Leaving it would credit
	 * progress nobody made, and a call site added later would inherit the
	 * fix instead of having to remember it. */
	if (ok) { pad_fit(c, &h); diatom_cheevos_runtime_reset(); }
	return ok ? LOAD_OK : LOAD_REFUSED;
}

#if defined(PLATFORM_ANDROID)
/* A state written by this core, by its name; any version. */
static bool state_own(diatom_core *c, const char *path)
{
	struct state_header h;
	struct retro_system_info si;
	FILE *f = fopen(path, "rb");
	bool  ok;

	if (!f) return false;
	ok = fread(&h, 1, sizeof h, f) == sizeof h && memcmp(h.magic, STATE_MAGIC, sizeof h.magic) == 0;
	fclose(f);
	c->get_system_info(&si);
	return ok && si.library_name && (!strcmp(h.core_name, si.library_name) || state_alias(h.core_name, si.library_name));
}
#endif

/* older: a resume, and the free slot it may use ("" for none). NULL: any other load. */
static bool state_load(diatom_core *c, const char *path, const char *older)
{
	char kept[1100];
	bool tell = false, quiet = false, stale = false, keep;
	int  r, k = LOAD_NO;

	if (!c->unserialize || !path) return false;
	diatom_state_wait();
	r = state_load_file(c, path, &tell);
	if (r != LOAD_OK && snprintf(kept, sizeof kept, "%s.kept", path) < (int)sizeof kept &&
	    access(kept, F_OK) == 0 && !(stale = older && (srm_newer(kept) || play_newer(path))) && (k = state_load_file(c, kept, &quiet)) == LOAD_OK) {
		kept_swap(path);
		logf_(DIATOM_LOG_INFO, "state: the kept one loaded, back as %s", path);
		r = LOAD_OK;
	}
	/* Worth keeping, and no worse than what is kept already: a state this core
	 * reads and only its BIOS rules out is not given up for one it cannot. */
	keep = r != LOAD_OK && r != LOAD_NO && r >= k;
	state_mem_back();
	refused_set(path, keep);
#if defined(PLATFORM_ANDROID)
	/* This core's own state waits there, passed over only because the game was
	 * saved since, on another core: to the free slot, before what is refused
	 * now takes its place (pdroid-e3k.32). With none free the newer one stays. */
	if (keep && stale && state_own(c, kept) && older_move(path, true, older))
		logf_(DIATOM_LOG_INFO, "state: the save is newer than %s, now %s", kept, older);
#else
	(void)stale;
#endif
	if (keep) diatom_proto_send("NOTICE\tcode=state_kept\tpath=%s", path);
	else if (r != LOAD_OK && tell) compat_notice(path);
	return r == LOAD_OK;
}

bool diatom_state_load(diatom_core *c, const char *path)
{
	return state_load(c, path, NULL);
}

bool diatom_state_load_live(diatom_core *c, const char *path)
{
	bool ok;

	g_live = true;
	ok = state_load(c, path, NULL);
	g_live = false;
	return ok;
}

bool diatom_state_resume(diatom_core *c, const char *path, const char *older)
{
	if (!path) return false;
	diatom_state_wait();
	if (!srm_newer(path) && !(play_newer(path) && access(path, F_OK) == 0)) return state_load(c, path, older);

	if (older_move(path, false, older)) {
		logf_(DIATOM_LOG_INFO, "state: the save is newer than %s, now %s", path, older);
		diatom_proto_send("NOTICE\tcode=save_newer\tpath=%s", older);
	} else {
		refused_set(path, true);
		logf_(DIATOM_LOG_INFO, "state: the save is newer than %s, not resumed", path);
		diatom_proto_send("NOTICE\tcode=save_newer_kept\tpath=%s", path);
	}
	return false;
}
