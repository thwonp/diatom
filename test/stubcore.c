/* SPDX-License-Identifier: MIT */
/* A libretro core that is not an emulator.
 *
 * Exists so Diatom can be developed and tested with no third-party binary
 * present. It implements the API and draws a test pattern, which is enough to
 * exercise every path the frontend has: dlopen and symbol binding, the
 * environment callback, the copy-then-present video path, integer scaling,
 * resampling, input, and pacing.
 *
 * It deliberately reproduces the awkward cases the env-inventory spike measured
 * in real cores, because those are exactly what a happy-path stub would hide:
 *
 *   - 59.7275 fps, not 60      : no console runs at 60, so pacing must not assume it
 *   - 32040 Hz sample rate     : forces the resampler to actually resample
 *   - SET_GEOMETRY mid-run     : 3 of 6 measured cores change geometry while running
 *   - RGB565                   : what all six chose when offered a choice
 *
 * It can also be told to die, which is the only way to test the crash side of
 * the protocol - `EXIT reason=crash` versus `ERROR code=crash`. That belongs
 * here rather than in Diatom: a frontend with a --crash flag would be test code
 * living in the shipped binary, and the whole point is that Diatom learns about
 * the crash the same way it will in the field, from a signal it did not raise.
 *
 *   STUBCORE_CRASH=segv[@N]   null dereference, at frame N (default 60)
 *   STUBCORE_CRASH=stack[@N]  unbounded recursion - needs the altstack
 *   STUBCORE_CRASH=abort[@N]  abort(), so SIGABRT
 *   STUBCORE_CRASH=fpe[@N]    integer divide by zero - a NO-OP on ARM, which
 *                             does not trap it; kept because it does trap on
 *                             x86 and the difference is worth being able to see
 *   STUBCORE_CRASH=exit[@N]   exit(1), which raises no signal at all
 *   STUBCORE_CRASH=load       die inside retro_load_game, before RUNNING
 *
 * STUBCORE_SAVEDIR_PROBE=1 makes retro_load_game write an empty
 * stubcore.probe into the dir GET_SAVE_DIRECTORY names, so a test can see
 * which save dir a game was given without the stub having a battery. The
 * devices put in port 0 go to stubcore.pad there, one a line.
 *
 * STUBCORE_SRAM=1 gives it a battery: 64 bytes of SAVE_RAM that, like a real
 * core's, outlive the game, and whose first byte goes up by one at frame 30 of
 * every game - a save, as far as the frontend can tell.
 *
 * STUBCORE_MIC=1 opens the frontend's microphone at 48 kHz and reads it every
 * frame, and at unload logs how many samples came and how loud (TortOS
 * plorpos-3yv.75): a mic consumer that, unlike a DS game, always listens.
 *
 * STUBCORE_NAME=X calls itself X, STUBCORE_BUSY_MS=N spends N ms on each call, and STUBCORE_CALL=N covers N frames in a
 * call, one picture and the sound of all - PPSSPP with its frame skip on (TortOS plorpos-0spp.63); =uneven: a frame a
 * call, its sound in none of two calls and double in the next two, as Daxter; =still: twenty calls of six frames, a
 * screen that does not change, then two a call; =option: as its ppsspp_frameskip says, held
 * to full speed when that is on, as PPSSPP holds itself.
 *
 * STUBCORE_FRAMES=FILE writes the frame number to FILE as each frame begins.
 *
 * STUBCORE_PROGRESS=MS says its progress (SET_MESSAGE_EXT) for the first 20 calls of a game, MS each and no picture or
 * sound, as arqN64 does while it makes a game's shaders (TortOS plorpos-0spp.72).
 *
 * STUBCORE_NOSTATE=1 has no states, as native PICO-8, and STUBCORE_END=FILE ends the game by itself (SHUTDOWN) while FILE
 * is there (TortOS plorpos-prsg.3).
 *
 * STUBCORE_BOX=FILE says what is in FILE, a digit, for its text box, and appends each key to FILE.keys.
 *
 * STUBCORE_CHEATLOG=FILE appends each cheat call, load, reset and unload to FILE.
 *
 * STUBCORE_RAM=FILE writes sysram[16..31] to FILE as each frame begins, and has a
 * state load and a reset put zeros there, as if from before any cheat. With
 * STUBCORE_MAP=1 too, those 16 bytes are declared as a memory map: the last 8
 * first, then the first 8.
 *
 * STUBCORE_DS=1 draws a DS's frame, 256x384, that neither moves nor changes its size; =dupe: no new one after 30.
 *
 * STUBCORE_ASPECT=1.1111 is the shape it asks for, in place of 4:3.
 *
 * STUBCORE_LATE=1 takes "the frontend is late" as DSperate does, until told otherwise, and says at the end how many
 * calls in a row were told so. Every 40th call takes 60 ms, so that a frontend locked to its panel has a frame to catch up.
 *
 * It also exposes a small, entirely predictable block of system RAM, so the
 * achievement path has bytes to watch without an emulator. See sysram below.
 *
 * Test fixture. Not part of Diatom's runtime.
 */
#include <unistd.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <time.h>

#include "libretro.h"

#define BASE_W 256
#define BASE_H 224
#define WIDE_W 512          /* the "hires" mode, as SNES and PC Engine do */
#define MAX_W  512
#define MAX_H  448
#define FPS    59.7275
#define RATE   32040.0
/* 32040/59.7275 = 536.44, so 1024 is ample headroom. */
#define AUDIO_MAX_FRAMES 1024

static retro_environment_t   env;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_cb;
static retro_input_poll_t    poll_cb;
static retro_input_state_t   input_cb;

static uint16_t fb[MAX_W * MAX_H];
static int      cur_w = BASE_W, cur_h = BASE_H;
static unsigned frame;
static int      box_x = 96, box_y = 80;
static double   phase;
static double   audio_accum;

/* Two discs, as an .m3u of two would be (plorpos-gkd.47). Negotiated the
 * way pcsx_rearmed does it: EXT when the frontend answers version 1 or more,
 * v0 otherwise. Every game starts on the first. */
#define STUB_DISCS 2
static unsigned disc_index;
static bool     disc_ejected;

static bool stub_set_eject(bool e)   { disc_ejected = e; return true; }
static bool stub_get_eject(void)     { return disc_ejected; }
static unsigned stub_get_index(void) { return disc_index; }
static unsigned stub_get_num(void)   { return STUB_DISCS; }
static bool stub_set_index(unsigned i)
{
	if (!disc_ejected || i >= STUB_DISCS) return false;   /* tray first */
	disc_index = i;
	return true;
}
static bool stub_replace(unsigned i, const struct retro_game_info *g)
{ (void)i; (void)g; return false; }
static bool stub_add(void) { return false; }
static bool stub_label(unsigned i, char *s, size_t n)
{
	snprintf(s, n, "Stub Disc %u", i + 1);
	return true;
}

static void box_key(bool down, unsigned code, uint32_t ch, uint16_t mods)
{
	char path[512];
	FILE *f;

	(void)mods;
	snprintf(path, sizeof path, "%s.keys", getenv("STUBCORE_BOX"));
	if (down && (f = fopen(path, "a"))) { fprintf(f, "%u:%u ", code, (unsigned)ch); fclose(f); }
}

unsigned retro_text_box(void);
unsigned retro_text_box(void)
{
	FILE *f = getenv("STUBCORE_BOX") ? fopen(getenv("STUBCORE_BOX"), "r") : NULL;
	int c = f ? fgetc(f) : '1';

	if (f) fclose(f);
	return c == '0' || c == '2' ? (unsigned)(c - '0') : 1;
}

void retro_set_environment(retro_environment_t cb)
{
	bool no_game = true;
	unsigned ver = 0;
	env = cb;
	if (getenv("STUBCORE_CALL") && !strcmp(getenv("STUBCORE_CALL"), "option")) {
		static const struct retro_variable v[] = { { "ppsspp_frameskip", "Frameskip; disabled|1|2" }, { NULL, NULL } };
		cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)v);
	}
	/* PPSSPP's cheats option, while this file is there: read as it reads it, at load and after "updated". */
	if (getenv("STUBCORE_PSP") && !access(getenv("STUBCORE_PSP"), F_OK)) {
		static const struct retro_variable v[] = { { "ppsspp_cheats", "Cheats; disabled|enabled" }, { NULL, NULL } };
		cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)v);
	}
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
	if (getenv("STUBCORE_BOX")) cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &(struct retro_keyboard_callback){ box_key });
	if (cb(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &ver) && ver >= 1) {
		static struct retro_disk_control_ext_callback ext = {
			stub_set_eject, stub_get_eject, stub_get_index, stub_set_index,
			stub_get_num, stub_replace, stub_add, NULL, NULL,
			stub_label };
		cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &ext);
	} else {
		static struct retro_disk_control_callback v0 = {
			stub_set_eject, stub_get_eject, stub_get_index, stub_set_index,
			stub_get_num, stub_replace, stub_add };
		cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &v0);
	}
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb)   { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb)       { poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb)     { input_cb = cb; }

void retro_init(void) { frame = 0; }
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
	memset(info, 0, sizeof *info);
	info->library_name     = getenv("STUBCORE_NAME") ? getenv("STUBCORE_NAME") : "diatom-stub";
	info->library_version  = "1";
	info->valid_extensions = "stub";
	info->need_fullpath    = false;
	info->block_extract    = true;
}

static float aspect(void)
{
	const char *a = getenv("STUBCORE_ASPECT");
	return a ? (float)atof(a) : 4.0f / 3.0f;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
	memset(info, 0, sizeof *info);
	info->geometry.base_width   = cur_w;
	info->geometry.base_height  = cur_h;
	info->geometry.max_width    = MAX_W;
	info->geometry.max_height   = MAX_H;
	info->geometry.aspect_ratio = aspect();
	info->timing.fps            = FPS;
	info->timing.sample_rate    = RATE;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
	/* STUBCORE_SAVEDIR_PROBE: every device put in port 0, a line each, in stubcore.pad. */
	const char *dir = NULL;
	char path[1024];
	FILE *f;

	if (port || !getenv("STUBCORE_SAVEDIR_PROBE") || !env(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) || !dir) return;
	snprintf(path, sizeof path, "%s/stubcore.pad", dir);
	if ((f = fopen(path, "a"))) { fprintf(f, "%u\n", device); fclose(f); }
}

/* Deliberate faults. `volatile` throughout and no inlining, because -O2 is
 * entitled to assume undefined behavior never happens: an unguarded null store
 * can be deleted outright, and a self-call with no side effect can be turned
 * into a loop that never grows the stack. Both were observed while writing
 * this - the segv mode compiled to nothing at all. */
static volatile int *const null_ptr = (volatile int *)0;

/* Somewhere for a frame address to go, so the frame cannot be discarded. */
static volatile char *frame_sink;

__attribute__((noinline)) static int recurse(volatile int depth)
{
	volatile char eat[512];
	int r;

	eat[0] = (char)depth;
	/* The bound is for the compiler, not for correctness: without it this is
	 * provably infinite and -Winfinite-recursion fires, and a build that warns
	 * on purpose is a build whose warnings get ignored. 2^30 frames of 512
	 * bytes is half a terabyte of stack, so the guard never runs. */
	if (depth > (1 << 30)) return eat[0];

	r = recurse(depth + 1);
	/* Touching the frame AFTER the call is what makes this recursion. `volatile`
	 * and `noinline` are not enough on their own: aarch64-linux-gnu-gcc at -O2
	 * turned the obvious version into `add sp, sp, #0x210; b recurse` - a
	 * sibling call that pops its frame before branching, so the stack never
	 * grew and the fixture quietly tested nothing. It still crashed on macOS,
	 * which is how the disagreement surfaced. Taking the frame's address here
	 * means the frame must outlive the call, and a tail call becomes illegal. */
	frame_sink = &eat[0];
	return r + eat[0];
}

static void die(const char *how)
{
	if (!strcmp(how, "segv"))  { *null_ptr = 1; }
	if (!strcmp(how, "stack")) { recurse(0); }
	if (!strcmp(how, "abort")) { abort(); }
	if (!strcmp(how, "exit"))  { exit(1); }
	if (!strcmp(how, "fpe"))   { volatile int z = 0; volatile int r = 1 / z; (void)r; }
}

/* `mode` is the word before any '@', `at` the frame after it. */
static char     crash_mode[16];
static unsigned crash_at = 60;

static void crash_configure(void)
{
	const char *e = getenv("STUBCORE_CRASH");
	const char *at;
	size_t n;

	if (!e || !*e) return;
	at = strchr(e, '@');
	n  = at ? (size_t)(at - e) : strlen(e);
	if (n >= sizeof crash_mode) n = sizeof crash_mode - 1;
	memcpy(crash_mode, e, n);
	crash_mode[n] = '\0';
	if (at) crash_at = (unsigned)strtoul(at + 1, NULL, 10);
}

/* Deliberately partial and deliberately not in enum order: real cores describe
 * only the buttons a game uses, so a frontend that assumed a full array or an
 * ordered one would pass here and fail on hardware. */
static const struct retro_input_descriptor descriptors[] = {
	{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,     "Fire" },
	{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,     "Jump" },
	{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Pause" },
	{ 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,     "P2 Fire" },
	{ 0 }
};

static struct retro_microphone_interface mic_if;
static retro_microphone_t *mic;
static unsigned long long mic_n;
static int mic_peak;
static double mic_sq;

static void late_status(bool active, unsigned occupancy, bool underrun);
static uint8_t sysram[256];

static void ram_declare(void)
{
	static struct retro_memory_descriptor d[3];
	static struct retro_memory_map map = { d, 3 };

	if (!env || !getenv("STUBCORE_MAP")) return;
	d[0].ptr = sysram;                                    /* not the game's RAM */
	d[0].len = 16;
	d[1].flags = d[2].flags = RETRO_MEMDESC_SYSTEM_RAM;
	d[1].ptr = d[2].ptr = sysram;
	d[1].offset = 24;
	d[2].offset = 16;
	d[1].len = d[2].len = 8;
	env(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

static void ram_dump(void)
{
	const char *path = getenv("STUBCORE_RAM");
	char tmp[1024];
	FILE *f;
	int i;

	if (!path) return;
	snprintf(tmp, sizeof tmp, "%s.new", path);
	if (!(f = fopen(tmp, "w"))) return;
	for (i = 16; i < 32; i++) fprintf(f, "%02x", sysram[i]);
	fclose(f);
	rename(tmp, path);
}

static void ram_old(void) { if (getenv("STUBCORE_RAM")) memset(sysram + 16, 0, 16); }

static void psp_read(void);
static int progress_done;   /* STUBCORE_PROGRESS: back to 0 with each game */

bool retro_load_game(const struct retro_game_info *game)
{
	enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
	/* Content is optional here; one named refuse* is refused. */
	if (game && game->path && strstr(game->path, "/refuse")) return false;
	crash_configure();
	if (getenv("STUBCORE_LATE")) {
		struct retro_audio_buffer_status_callback cb = { late_status };
		env(RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK, &cb);
	}
	if (getenv("STUBCORE_DS")) cur_h = 384;
	/* A new game starts at frame zero. The core is resident across games
	 * (ADR-0006), so without this the counter carries over and every fixture
	 * built on it - the geometry toggle, the crash frame, sysram - means
	 * something different on the second game than on the first. */
	frame = 0;
	progress_done = 0;
	disc_index = 0;
	disc_ejected = false;
	ram_old();
	ram_declare();
	/* Offered by every real core and discarded by Diatom until ADR-0020. The
	 * port-1 entry is here so the "port 0 only" filter has something to
	 * exclude rather than being untested. */
	if (env) env(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void *)descriptors);
	/* Before RUNNING has gone out, so the frontend owes the launcher an ERROR
	 * and must keep its hands off the display. */
	if (!strcmp(crash_mode, "load")) *null_ptr = 1;
	if (getenv("STUBCORE_SAVEDIR_PROBE")) {
		const char *dir = NULL;
		char path[1024];
		FILE *f;

		if (env && env(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir) {
			snprintf(path, sizeof path, "%s/stubcore.probe", dir);
			if ((f = fopen(path, "w"))) fclose(f);
		}
	}
	if (getenv("STUBCORE_MIC") && env) {
		retro_microphone_params_t p = { 48000 };

		memset(&mic_if, 0, sizeof mic_if);
		mic_if.interface_version = RETRO_MICROPHONE_INTERFACE_VERSION;
		mic_n = 0; mic_peak = 0; mic_sq = 0;
		if (env(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE, &mic_if) &&
		    (mic = mic_if.open_mic(&p)) && !mic_if.set_mic_state(mic, true)) {
			mic_if.close_mic(mic);
			mic = NULL;
		}
	}
	psp_read();
	return env && env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
}
bool retro_load_game_special(unsigned t, const struct retro_game_info *i, size_t n)
{ (void)t; (void)i; (void)n; return false; }
static void mic_frame(void)
{
	int16_t buf[2048];
	int n, i;

	if (!mic) return;
	n = mic_if.read_mic(mic, buf, sizeof buf / sizeof buf[0]);
	for (i = 0; i < n; i++) {
		int v = buf[i] < 0 ? -buf[i] : buf[i];
		if (v > mic_peak) mic_peak = v;
		mic_sq += (double)buf[i] * buf[i];
	}
	if (n > 0) mic_n += (unsigned long long)n;
}

static bool late_now;
static unsigned late_calls, late_all, late_row, late_worst;
static void late_status(bool active, unsigned occupancy, bool underrun)
{ (void)occupancy; late_now = active && underrun; }
static void late_frame(void)
{
	if (!getenv("STUBCORE_LATE")) return;
	late_calls++;
	late_row = late_now ? late_row + 1 : 0;
	late_all += late_now;
	if (late_row > late_worst) late_worst = late_row;
	if (late_calls % 40 == 0) { struct timespec ts = { 0, 60000000L }; nanosleep(&ts, NULL); }
}

/* STUBCORE_CHEATLOG=FILE: every call that matters to a cheat, in order. */
static void cheat_log(const char *fmt, ...)
{
	const char *path = getenv("STUBCORE_CHEATLOG");
	FILE *f = path ? fopen(path, "a") : NULL;
	va_list ap;

	if (!f) return;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fclose(f);
}

void retro_unload_game(void)
{
	if (getenv("STUBCORE_LATE"))
		fprintf(stderr, "stubcore: told late in %u of %u calls, %u in a row\n", late_all, late_calls, late_worst);
	cheat_log("UNLOAD\n");
	if (!mic) return;
	fprintf(stderr, "stubcore: mic %llu samples, peak %d, rms %.0f\n",
	        mic_n, mic_peak, mic_n ? sqrt(mic_sq / (double)mic_n) : 0.0);
	mic_if.close_mic(mic);
	mic = NULL;
}
/* What it reads goes in STUBCORE_CHEATLOG. */
static void psp_read(void)
{
	struct retro_variable v = { "ppsspp_cheats", NULL };

	if (env && env(RETRO_ENVIRONMENT_GET_VARIABLE, &v) && v.value) cheat_log("option %s\n", v.value);
}
unsigned retro_get_region(void) { return RETRO_REGION_PAL; }

size_t retro_serialize_size(void) { return getenv("STUBCORE_NOSTATE") ? 0 : sizeof frame; }
bool retro_serialize(void *d, size_t n)
{ if (getenv("STUBCORE_NOSTATE") || n < sizeof frame) return false; memcpy(d, &frame, sizeof frame); return true; }
bool retro_unserialize(const void *d, size_t n)
{ cheat_log("LOAD\n"); ram_old(); if (n < sizeof frame) return false; memcpy(&frame, d, sizeof frame); return true; }

/* A block of "system RAM", so the achievement path (ADR-0025, ADR-0026) has
 * something real to read. Deliberately predictable: an achievement condition
 * is a statement about specific bytes, and a fixture whose bytes move
 * unpredictably proves nothing when one fires.
 *
 *   [0]  the frame number, low byte
 *   [1]  counts up to 10 and stays there
 *   [2]  counts DOWN 10 to 0, so a delta condition has something to compare
 *        against - `0xH0002<d0xH0002` with `0xH0001=10` is true on exactly
 *        one frame, frame 10
 *   [3]  the LEFT button, 1 or 0, so a condition can be driven by hand
 *
 * Only SYSTEM_RAM. Exposing SAVE_RAM would make the frontend start writing
 * .srm files for a core that has nothing to save. */
static void sysram_tick(void)
{
	sysram[0] = (uint8_t)(frame & 0xff);
	sysram[1] = (uint8_t)(frame < 10 ? frame : 10);
	sysram[2] = (uint8_t)(frame < 10 ? 10 - frame : 0);
	sysram[3] = (uint8_t)(input_cb(0, RETRO_DEVICE_JOYPAD, 0,
	                               RETRO_DEVICE_ID_JOYPAD_LEFT) ? 1 : 0);
}

static uint8_t sram[64];

void *retro_get_memory_data(unsigned id)
{
	if (id == RETRO_MEMORY_SAVE_RAM)
		return getenv("STUBCORE_SRAM") ? sram : NULL;
	return id == RETRO_MEMORY_SYSTEM_RAM ? sysram : NULL;
}

size_t retro_get_memory_size(unsigned id)
{
	if (id == RETRO_MEMORY_SAVE_RAM)
		return getenv("STUBCORE_SRAM") ? sizeof sram : 0;
	return id == RETRO_MEMORY_SYSTEM_RAM ? sizeof sysram : 0;
}
void retro_reset(void) { frame = 0; ram_old(); cheat_log("RESET\n"); }
static unsigned cheats_bad;   /* codes that start with "bad" fail, with "bad loop" for running too long */
static unsigned cheats_long;
void retro_cheat_reset(void) { cheat_log("clear\n"); cheats_bad = cheats_long = 0; }
void retro_cheat_set(unsigned i, bool e, const char *c)
{ cheat_log("%u %d %s\n", i, e, c); if (i < 32 && !strncmp(c, "bad", 3)) cheats_bad |= 1u << i;
  if (i < 32 && !strncmp(c, "bad loop", 8)) cheats_long |= 1u << i; }
int retro_cheat_failed(unsigned i) { return i > 31 ? 0 : cheats_long >> i & 1 ? 2 : cheats_bad >> i & 1; }

static uint16_t rgb565(int r, int g, int b)
{
	return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

static bool progress_step(void)
{
	const char *ms = getenv("STUBCORE_PROGRESS");
	struct retro_message_ext m = { "Compiling: ", 1000, 2, RETRO_LOG_INFO, RETRO_MESSAGE_TARGET_OSD,
	                               RETRO_MESSAGE_TYPE_PROGRESS, 0 };

	if (!ms || progress_done >= 20) return false;
	nanosleep(&(struct timespec){ 0, atoi(ms) * 1000000L }, NULL);
	m.progress = (int8_t)(++progress_done * 5);
	env(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &m);
	video_cb(NULL, BASE_W, BASE_H, 0);
	return true;
}

void retro_run(void)
{
	int x, y, xs;
	const char *ds;
	int16_t audio[AUDIO_MAX_FRAMES * 2];
	size_t n, i;
	int16_t held;

	late_frame();
	if (progress_step()) return;
	mic_frame();
	if (getenv("STUBCORE_FRAMES")) {
		FILE *f = fopen(getenv("STUBCORE_FRAMES"), "w");

		if (f) { fprintf(f, "%u\n", (unsigned)frame); fclose(f); }
	}
	ram_dump();
	if (getenv("STUBCORE_END") && !access(getenv("STUBCORE_END"), F_OK)) env(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
	if (getenv("STUBCORE_PSP")) {
		bool updated = false;

		if (env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) psp_read();
	}
	/* Die from inside retro_run, on a frame late enough that RUNNING has long
	 * gone out and the frontend is in its steady loop. Doing it on frame 0
	 * would land during the warmup and prove less. */
	if (crash_mode[0] && frame == crash_at) die(crash_mode);

	/* STUBCORE_SPAM=log|printf|same: a core that writes every frame - a WARN
	 * through libretro's log, 64 KB of its own printf, or 300 identical
	 * WARNs - for the log caps
	 * (plorpos-3yv.81). */
	{
		static int spam = -1;
		if (spam < 0) {
			const char *e = getenv("STUBCORE_SPAM");
			spam = !e ? 0 : !strcmp(e, "log") ? 1 : !strcmp(e, "printf") ? 2
			     : !strcmp(e, "same") ? 3 : 0;
		}
		if (spam == 1) {
			struct retro_log_callback lc;
			if (env(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &lc))
				lc.log(RETRO_LOG_WARN, "stub: spam frame %u\n", frame);
		} else if (spam == 3) {
			struct retro_log_callback lc;
			if (env(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &lc))
				for (int k = 0; k < 300; k++)
					lc.log(RETRO_LOG_WARN, "stub: the same line\n");
		} else if (spam == 2) {
			static char line[64 * 1024];
			if (!line[0]) { memset(line, 'x', sizeof line - 2); line[sizeof line - 2] = '\n'; }
			fputs(line, stdout);
		}
	}

	/* One frame's worth of audio, with the fraction carried.
	 *
	 * 32040/59.7275 is 536.44 frames per video frame. An earlier version of this
	 * clamped to 512 to fit a smaller buffer, which under-produced by 4.6% -
	 * nine times what rate control can correct - and starved the frontend's audio
	 * queue. The frontend was behaving correctly on a starved input; the fixture
	 * was lying. A test core that produces the wrong amount of audio tests
	 * nothing useful. */
	audio_accum += RATE / FPS;
	n = (size_t)audio_accum;
	audio_accum -= (double)n;
	if (n > AUDIO_MAX_FRAMES) n = AUDIO_MAX_FRAMES;   /* cannot happen; guard anyway */

	poll_cb();
	sysram_tick();
	if (frame == 30) sram[0]++;

	/* A box you can drive, so input is verifiable by looking at it. */
	held = input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT);
	if (held) box_x -= 2;
	if (input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT)) box_x += 2;
	if (input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP))    box_y -= 2;
	if (input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN))  box_y += 2;

	/* Toggle between base and hires every 5 seconds, the way a real core does
	 * when a game opens a menu. This is the path 3 of 6 measured cores take and
	 * the one most likely to be broken by an implementation that computes the
	 * destination rect once at load. */
	if (frame && frame % 300 == 0 && !getenv("STUBCORE_DS")) {
		struct retro_game_geometry g;
		cur_w = (cur_w == BASE_W) ? WIDE_W : BASE_W;
		memset(&g, 0, sizeof g);
		g.base_width   = cur_w;
		g.base_height  = cur_h;
		g.max_width    = MAX_W;
		g.max_height   = MAX_H;
		g.aspect_ratio = aspect();
		env(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
	}

	/* Draw in DISPLAY units, not source pixels.
	 *
	 * Hires pixels are physically half-width, so real content in a 512-wide mode
	 * uses 512-wide coordinates and looks the same size as it did at 256 - just
	 * with finer detail. A fixture that draws a 32-source-pixel box in both
	 * modes renders correctly and demonstrates nothing, because the box really
	 * is half as wide in hires. Scaling x by this factor is what makes the
	 * comparison honest. */
	ds = getenv("STUBCORE_DS");
	xs = cur_w / BASE_W;                 /* 1 at base, 2 at hires */

	if (box_x < 0) box_x = 0;
	if (box_y < 0) box_y = 0;
	if (box_x > BASE_W - 32) box_x = BASE_W - 32;
	if (box_y > cur_h - 32) box_y = cur_h - 32;

	for (y = 0; y < cur_h; y++) {
		for (x = 0; x < cur_w; x++) {
			int v = ((x / xs + (ds ? 0 : frame)) / 16 + (y / 16)) & 1;
			fb[y * cur_w + x] = v ? rgb565(24, 24, 32) : rgb565(48, 52, 64);
		}
	}

	/* Detail that only resolves in hires: vertical lines one SOURCE pixel wide.
	 * At base these are 3 screen pixels apart, at hires 1.5 - which is the whole
	 * point of the mode, and the thing a correct implementation should show. */
	for (y = 24; y < 72 && y < cur_h; y++)
		for (x = 24 * xs; x < 120 * xs && x < cur_w; x += 2)
			fb[y * cur_w + x] = rgb565(200, 200, 210);
	/* Single-pixel border, so integer scaling is checkable by eye: at 3x each
	 * edge should be exactly three screen pixels, with no smearing. */
	for (x = 0; x < cur_w; x++) {
		fb[x] = rgb565(255, 255, 255);
		fb[(cur_h - 1) * cur_w + x] = rgb565(255, 255, 255);
	}
	for (y = 0; y < cur_h; y++) {
		fb[y * cur_w] = rgb565(255, 255, 255);
		fb[y * cur_w + cur_w - 1] = rgb565(255, 255, 255);
	}
	for (y = box_y; y < box_y + 32 && y < cur_h; y++)
		for (x = box_x * xs; x < (box_x + 32) * xs && x < cur_w; x++)
			fb[y * cur_w + x] = rgb565(220, 90, 40);

	video_cb(ds && !strcmp(ds, "dupe") && frame > 30 ? NULL : fb, (unsigned)cur_w, (unsigned)cur_h, (size_t)cur_w * sizeof(uint16_t));

	for (i = 0; i < n; i++) {
		int16_t s = (int16_t)(sin(phase) * 2200.0);
		audio[i * 2] = audio[i * 2 + 1] = s;
		phase += 2.0 * M_PI * 440.0 / RATE;
		if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;
	}
	{
		const char *busy = getenv("STUBCORE_BUSY_MS"), *call = getenv("STUBCORE_CALL");
		static unsigned calls;

		if (busy) {
			struct timespec ts = { atoi(busy) / 1000, atoi(busy) % 1000 * 1000000L };
			nanosleep(&ts, NULL);
		}
		int k = !call ? 1 : !strcmp(call, "uneven") ? (int)(calls++ & 2) : !strcmp(call, "still") ? (calls++ < 20 ? 6 : 2) : atoi(call);

		if (call && !strcmp(call, "option")) {
			struct retro_variable v = { "ppsspp_frameskip", NULL };

			k = 1 + (env(RETRO_ENVIRONMENT_GET_VARIABLE, &v) && v.value ? atoi(v.value) : 0);
			if (k > 1) {
				struct timespec ts = { 0, (long)(k * 1e9 / 59.7275) };
				nanosleep(&ts, NULL);
			}
		}
		for (; k > 0; k--) audio_cb(audio, n);
	}

	frame++;
}
