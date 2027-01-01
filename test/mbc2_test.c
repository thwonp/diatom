/* SPDX-License-Identifier: MIT */
/* An MBC2 cartridge's save passes between the four Game Boy cores, each with its own layout, and no
 * other save is changed (save.c and core.c, TortOS plorpos-8ans). The cores here are only their save memory. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cheevos.h"
#include "diatom.h"

/* What the two files want from the rest of Diatom. */
void diatom_cheats_drop(diatom_core *c) { (void)c; }
void diatom_pokes_reset(void) { }
void diatom_port_log(diatom_log_level l, const char *m) { (void)l; (void)m; }
uint64_t diatom_port_now_us(void) { return 0; }
void diatom_proto_send(const char *fmt, ...) { (void)fmt; }
void diatom_cheevos_runtime_reset(void) {}
void diatom_cheevos_reset(void) {}
size_t diatom_cheevos_resolve(diatom_core *c) { (void)c; return 0; }
void diatom_env_pixfmt_begin(void) {}
void diatom_env_pixfmt_settle(diatom_core *c) { (void)c; }
bool diatom_env_hw_start(diatom_core *c) { (void)c; return true; }
void diatom_env_hw_stop(void) {}

enum { GAMBATTE, MGBA, ARQGBA, POKEDAISY, CORES };
static const size_t SIZE[CORES] = {8192, 256, 512, 256};

static uint8_t     g_mem[1 << 17];
static size_t      g_size;
static diatom_core g_core;
static char        g_dir[256], g_srm[300], g_kept[320];

static void  *m_data(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? g_mem : NULL; }
static size_t m_size(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? g_size : 0; }
static void   m_info(struct retro_system_info *i) { i->library_name = "test"; }
static bool   m_load(const struct retro_game_info *g) { return g->data != NULL; }
static void   m_void(void) {}

/* The cartridge as the game sees it. */
static uint8_t game_read(int core, unsigned a)
{
	if (SIZE[core] == 256) return 0xF0 | (g_mem[a >> 1] >> (a & 1) * 4 & 0x0F);
	return core == ARQGBA ? g_mem[a] | 0xF0 : g_mem[a];
}

static void game_write(int core, unsigned a, uint8_t v)
{
	if (SIZE[core] == 256) {
		g_mem[a >> 1] &= 0xF0 >> (a & 1) * 4;
		g_mem[a >> 1] |= (v & 0x0F) << (a & 1) * 4;
	} else {
		g_mem[a] = core == ARQGBA ? v & 0x0F : v;
	}
}

static size_t slurp(const char *path, uint8_t *b, size_t n)
{
	FILE *f = fopen(path, "rb");

	if (!f) return 0;
	n = fread(b, 1, n, f);
	fclose(f);
	return n;
}

static void spit(const char *path, const void *b, size_t n)
{
	FILE *f = fopen(path, "wb");

	assert(f && fwrite(b, 1, n, f) == n && !fclose(f));
}

static void put_le(uint8_t *p, unsigned v, int n) { while (n--) { *p++ = (uint8_t)v; v >>= 8; } }

/* A 32 KB Game Boy ROM of that type, plain or as the one entry of a zip. */
static void rom(const char *path, uint8_t type, bool logo, bool zip)
{
	static uint8_t r[32768], z[32768 + 200];
	uint8_t *p = z;

	memset(r, 0, sizeof r);
	if (logo) memcpy(r + 0x104, "\xCE\xED\x66\x66", 4);
	r[0x147] = type;
	if (!zip) { spit(path, r, sizeof r); return; }
	memset(z, 0, sizeof z);
	memcpy(p, "PK\3\4", 4); put_le(p + 18, sizeof r, 4); put_le(p + 22, sizeof r, 4); put_le(p + 26, 4, 2);
	memcpy(p + 30, "g.gb", 4); memcpy(p + 34, r, sizeof r);
	p += 34 + sizeof r;
	memcpy(p, "PK\1\2", 4); put_le(p + 20, sizeof r, 4); put_le(p + 24, sizeof r, 4); put_le(p + 28, 4, 2);
	memcpy(p + 46, "g.gb", 4);
	p += 50;
	memcpy(p, "PK\5\6", 4); put_le(p + 8, 1, 2); put_le(p + 10, 1, 2); put_le(p + 12, 50, 4);
	put_le(p + 16, 34 + sizeof r, 4);
	spit(path, z, (size_t)(p + 22 - z));
}

static void start(const char *path, size_t size)
{
	g_size = size;
	memset(g_mem, 0xFF, sizeof g_mem);
	assert(diatom_core_start(&g_core, path, -1));
	assert(diatom_save_init(&g_core, g_dir, path));
}

static void stop(void)
{
	diatom_save_shutdown();
	diatom_core_stop(&g_core);
}

/* The game finds the save it made on core a when it runs on b, saves there, and is back on a. */
static void pair(const char *path, int a, int b)
{
	static uint8_t was[8192], is[8192];
	uint8_t want[512];
	size_t  n;
	int     i, turn;

	unlink(g_srm);
	unlink(g_kept);
	start(path, SIZE[a]);
	for (i = 0; i < 512; i++) game_write(a, i, want[i] = rand() & 0x0F);
	stop();
	n = slurp(g_srm, was, sizeof was);
	assert(n == SIZE[a]);

	/* Looked at only: the file stays as it is. */
	start(path, SIZE[b]);
	for (i = 0; i < 512; i++) assert((game_read(b, i) & 0x0F) == want[i]);
	stop();
	assert(slurp(g_srm, is, sizeof is) == n && !memcmp(was, is, n) && access(g_kept, F_OK) != 0);

	for (turn = 0; turn < 4; turn++) {
		const int c = turn & 1 ? a : b;

		start(path, SIZE[c]);
		for (i = 0; i < 512; i++) assert((game_read(c, i) & 0x0F) == want[i]);
		for (i = turn; i < 512; i += 7) game_write(c, i, want[i] = (want[i] + 1) & 0x0F);
		if (turn < 2) diatom_save_now(); /* by the writer thread, and by the shutdown */
		stop();
		assert(slurp(g_srm, is, sizeof is) == SIZE[c]);
	}
	/* The first file is still there, if another layout went over it. */
	if ((SIZE[a] == 256) != (SIZE[b] == 256))
		assert(slurp(g_kept, is, sizeof is) == n && !memcmp(was, is, n));
}

/* Any other cartridge or size: the core gets the bytes of the file, and the file is not touched. */
static void same(const char *path, size_t file, size_t core)
{
	static uint8_t was[1 << 17], is[1 << 17];
	const size_t   n = file < core ? file : core;
	size_t         i;

	for (i = 0; i < file; i++) was[i] = (uint8_t)rand();
	spit(g_srm, was, file);
	unlink(g_kept);
	start(path, core);
	assert(!memcmp(g_mem, was, n));
	for (i = n; i < core; i++) assert(g_mem[i] == 0xFF);
	stop();
	assert(slurp(g_srm, is, sizeof is) == file && !memcmp(was, is, file) && access(g_kept, F_OK) != 0);

	start(path, core);
	g_mem[3] ^= 1;
	stop();
	was[3] ^= 1;
	assert(slurp(g_srm, is, sizeof is) == core && !memcmp(was, is, n));
	/* A longer file is kept whole: what this core does not have is still the game's. */
	was[3] ^= 1;
	if (file > core) assert(slurp(g_kept, is, sizeof is) == file && !memcmp(was, is, file));
	else             assert(access(g_kept, F_OK) != 0);
}

int main(void)
{
	static const size_t sizes[][2] = {{256, 512}, {256, 8192}, {512, 256}, {8192, 256}, {8192, 8192}, {131072, 32768}};
	static const size_t odd[] = {1, 255, 257, 300, 511, 513, 1024, 2048, 8191, 8193, 8240};
	const char *tmp = getenv("TMPDIR");
	char   gb[300], zip[300];
	size_t i;
	int    a, b, t;

	snprintf(g_dir, sizeof g_dir, "%s/diatom-mbc2.XXXXXX", tmp ? tmp : "/tmp");
	assert(mkdtemp(g_dir));
	snprintf(g_srm, sizeof g_srm, "%s/g.srm", g_dir);
	snprintf(g_kept, sizeof g_kept, "%s.kept", g_srm);
	snprintf(gb, sizeof gb, "%s/g.gb", g_dir);
	snprintf(zip, sizeof zip, "%s/g.zip", g_dir);
	g_core = (diatom_core){.initialized = true, .get_memory_data = m_data, .get_memory_size = m_size,
	                       .get_system_info = m_info, .load_game = m_load, .unload_game = m_void};

	for (t = 5; t <= 6; t++) {
		rom(gb, t, true, false);
		rom(zip, t, true, true);
		for (a = 0; a < CORES; a++)
			for (b = 0; b < CORES; b++) pair(gb, a, b);
		pair(zip, MGBA, GAMBATTE);
		pair(zip, ARQGBA, POKEDAISY);
		for (i = 0; i < sizeof odd / sizeof *odd; i++)
			for (a = 0; a < CORES; a++) same(gb, odd[i], SIZE[a]);
	}
	for (t = 0; t < 256; t++) {
		if (t == 5 || t == 6 || (t > 0x22 && t < 0xFC)) continue; /* the types there are, and those between */
		rom(gb, t, true, false);
		for (i = 0; i < sizeof sizes / sizeof *sizes; i++) same(gb, sizes[i][0], sizes[i][1]);
	}
	/* Another system's ROM with that byte in it, and one shorter than a header. */
	rom(gb, 6, false, false);
	same(gb, 256, 8192);
	same(gb, 8192, 256);
	spit(gb, "tiny", 4);
	same(gb, 256, 8192);

	/* The first original stays: a second conversion does not replace it. */
	rom(gb, 6, true, false);
	unlink(g_srm);
	spit(g_kept, "first", 5);
	start(gb, 8192); game_write(GAMBATTE, 0, 1); stop();
	start(gb, 256);  game_write(MGBA, 0, 2);     stop();
	assert(slurp(g_kept, g_mem, sizeof g_mem) == 5 && !memcmp(g_mem, "first", 5));

	unlink(gb); unlink(zip); unlink(g_srm); unlink(g_kept);
	rmdir(g_dir);
	puts("mbc2: ok");
	return 0;
}
