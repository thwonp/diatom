/* SPDX-License-Identifier: MIT */
/* Cross-version state loading (src/save.c, STATE_COMPAT): against a fake core
 * that records what it was handed. Covers the header decision (same version,
 * refused mismatch, allowlisted mismatch), the size window, rollback after a
 * refused load, the toast line, and the `.loading` marker's whole life - set
 * during the attempt, gone after it, and acted on at the next start when the
 * attempt never returned (a forked child dies inside unserialize). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
	g_cheevo_resets = 0; g_proto[0] = 0;
	unlink(g_state); unlink(g_unload);
	snprintf(g_marker_path, sizeof g_marker_path, "%s.loading", g_state);
	unlink(g_marker_path);
}
static bool mem_is(uint8_t v) { for (int i = 0; i < SZ; i++) if (g_mem[i] != v) return false; return true; }
static bool exists(const char *p) { return access(p, F_OK) == 0; }

int main(void)
{
	snprintf(g_dir, sizeof g_dir, "/tmp/diatom-statecompat-%d", (int)getpid());
	mkdir(g_dir, 0755);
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
	CHECK(g_unserializes == 0 && mem_is(0x11) && !g_proto[0], "refused: core untouched, no notice");
	fresh(); g_name = "arqGBA"; g_ver = "2.4"; put_state("armGBA", "1.6", SZ, 0x22); g_name = "PokeDaisy";
	g_name = "armGBA"; g_ver = "1.6"; put_state("arqGBA", "2.4", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0, "alias is one way: arqGBA state in armGBA refused");
	fresh(); g_name = "PPSSPP"; g_ver = "1.20"; put_state("PPSSPP", "1.19", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && !g_proto[0], "opted-out core (PPSSPP): refused as today");
	fresh(); put_state("PokeDaisy", "0.4-one-screen", SZ, 0x22);
	CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && !g_proto[0] && !exists(g_marker_path),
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
		CHECK(!diatom_state_load(&g_core, g_state) && g_unserializes == 0 && !g_proto[0],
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
	CHECK(!strncmp(g_proto, "NOTICE\tcode=state_compat_failed\tpath=", 36), "toast line sent: %s", g_proto);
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

	/* 9. rollback refused too: the game is reset rather than left broken. */
	fresh(); put_state("PokeDaisy", "0.3", SZ, 0x99); g_accept = false; g_size = SZ;
	g_core.unserialize = c_unser_never;
	CHECK(!diatom_state_load(&g_core, g_state) && g_resets == 1, "rollback refused: core reset, no crash");
	CHECK(!exists(g_marker_path), "marker still cleared");
	g_core.unserialize = c_unser;

	{ char cmd[400]; snprintf(cmd, sizeof cmd, "rm -rf %s", g_dir); if (system(cmd)) {} }
	if (failures) { printf("statecompat: %d FAILED\n", failures); return 1; }
	printf("statecompat: ok\n");
	return 0;
}
