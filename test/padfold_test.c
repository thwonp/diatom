/* SPDX-License-Identifier: MIT */
/* The stick and the d-pad as a core reads them (ADR-0039, ADR-0050): the real
 * env.c, asked through the callback it gives a core, over a port that is two
 * variables. */
#include <stdio.h>
#include <string.h>

#include "cheevos.h"
#include "diatom.h"
#include "dpadstick.h"

static int failures;
#define CHECK(cond, what) do { \
	if (!(cond)) { printf("  FAIL %s\n", what); failures++; } \
} while (0)

/* ---- the port ------------------------------------------------------------- */
static uint32_t g_pad;
static int16_t  g_stick[4];
uint32_t diatom_port_input_state(void) { return g_pad; }
bool diatom_port_sticks(int16_t *lx, int16_t *ly, int16_t *rx, int16_t *ry)
{ *lx = g_stick[0]; *ly = g_stick[1]; *rx = g_stick[2]; *ry = g_stick[3]; return true; }

/* What else env.c links against. */
void diatom_port_input_poll(void) { }
void diatom_port_log(diatom_log_level l, const char *m) { (void)l; (void)m; }
bool diatom_port_pointer(int16_t *x, int16_t *y) { (void)x; (void)y; return false; }
bool diatom_port_mic_open(unsigned rate) { (void)rate; return false; }
void diatom_port_mic_close(void) { }
void diatom_port_mic_run(bool on) { (void)on; }
size_t diatom_port_mic_read(int16_t *m, size_t n) { (void)m; (void)n; return 0; }
void diatom_proto_send(const char *fmt, ...) { (void)fmt; }
void diatom_cheevos_note_map(const void *m) { (void)m; }
void diatom_pokes_note_map(const void *m) { (void)m; }
void diatom_cheevos_note_support(bool s) { (void)s; }
void diatom_on_video(const void *d, unsigned w, unsigned h, size_t p) { (void)d; (void)w; (void)h; (void)p; }
void diatom_on_audio_batch_store(const int16_t *d, size_t n) { (void)d; (void)n; }
void diatom_on_progress(int p) { (void)p; }

/* ---- a core that only keeps the callback ---------------------------------- */
static retro_input_state_t g_in;
static void c_env(retro_environment_t cb) { (void)cb; }
static void c_video(retro_video_refresh_t cb) { (void)cb; }
static void c_sample(retro_audio_sample_t cb) { (void)cb; }
static void c_batch(retro_audio_sample_batch_t cb) { (void)cb; }
static void c_poll(retro_input_poll_t cb) { (void)cb; }
static void c_state(retro_input_state_t cb) { g_in = cb; }

static int joy(unsigned id) { return g_in(0, RETRO_DEVICE_JOYPAD, 0, id); }
static int axis(unsigned stick, unsigned id) { return g_in(0, RETRO_DEVICE_ANALOG, stick, id); }

int main(void)
{
	static diatom_core core = {
		.set_environment = c_env, .set_video_refresh = c_video, .set_audio_sample = c_sample,
		.set_audio_sample_batch = c_batch, .set_input_poll = c_poll, .set_input_state = c_state,
	};
	static diatom_policy policy;
	static diatom_port_caps caps;

	diatom_env_bind(&core, &policy, &caps);
	diatom_input_reset_map();

	/* The left stick held left, the right one up. */
	g_pad = DIATOM_BIT(DIATOM_BTN_SLEFT) | DIATOM_BIT(DIATOM_BTN_A);
	g_stick[0] = -30000; g_stick[3] = -20000;

	core.controller_type = RETRO_DEVICE_JOYPAD;
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 1, "plain pad: the stick is the d-pad");
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) == -30000, "and still an axis for a core that asks");

	core.controller_type = DIATOM_PAD_DUALSHOCK;
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 0, "DualShock: the stick is not the d-pad");
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_A) == 1, "the buttons are untouched");
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) == -30000, "the left stick is an axis");
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y) == -20000, "and so is the right");
	g_pad = DIATOM_BIT(DIATOM_BTN_LEFT);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 1, "the d-pad itself still is one");

	/* The stick clicks. main.c's hotkey_chord puts a held modifier and a bound
	 * trigger in the mask alike, so the mask is what stands for both here. */
	g_pad = DIATOM_BIT(DIATOM_BTN_L3) | DIATOM_BIT(DIATOM_BTN_R3);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_L3) == 1 && joy(RETRO_DEVICE_ID_JOYPAD_R3) == 1, "DualShock: the stick clicks are L3 and R3");
	diatom_env_suppress(DIATOM_BIT(DIATOM_BTN_L3));
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_L3) == 0 && joy(RETRO_DEVICE_ID_JOYPAD_R3) == 1, "L3 as the held modifier is not the game's");
	diatom_env_suppress(DIATOM_BIT(DIATOM_BTN_R3));
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_L3) == 1 && joy(RETRO_DEVICE_ID_JOYPAD_R3) == 0, "nor is R3 with a hotkey on it");
	diatom_env_suppress(0);
	g_pad = DIATOM_BIT(DIATOM_BTN_FN1) | DIATOM_BIT(DIATOM_BTN_FN2);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_L3) == 0 && joy(RETRO_DEVICE_ID_JOYPAD_R3) == 0, "a Brick's front keys are not stick clicks");
	core.controller_type = RETRO_DEVICE_JOYPAD;
	g_pad = DIATOM_BIT(DIATOM_BTN_L3) | DIATOM_BIT(DIATOM_BTN_R3);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_L3) == 0 && joy(RETRO_DEVICE_ID_JOYPAD_R3) == 0, "plain pad: no stick clicks");
	CHECK(!diatom_input_set_map("l3:a") && !diatom_input_set_map("a:l3"), "and never in a button map");
	core.controller_type = DIATOM_PAD_DUALSHOCK;
	g_pad = DIATOM_BIT(DIATOM_BTN_LEFT);

	/* D-pad as Stick, as main.c drives it: the d-pad hidden, its directions the stick's. */
	dps_toggle();
	dps_dirs(DPS_LEFT);
	diatom_env_suppress(0xFu << DIATOM_BTN_UP);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 0 &&
	      axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) < -32000, "D-pad as Stick works with it");
	dps_reset();
	diatom_env_suppress(0);

	/* The next game, back on the plain pad. */
	core.controller_type = RETRO_DEVICE_JOYPAD;
	g_pad = DIATOM_BIT(DIATOM_BTN_SLEFT);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 1, "and the stick is the d-pad again for the next game");

	/* pad=analog (TortOS plorpos-6m3j): N64, Dreamcast, PSP on the plain pad. */
	diatom_env_analog(true);
	g_stick[0] = -30000;
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 0, "analog: the stick is not the d-pad");
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) == -30000, "it is the stick");
	g_pad = DIATOM_BIT(DIATOM_BTN_LEFT);
	g_stick[0] = 0;
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 1, "analog: the d-pad is the d-pad");
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) == 0, "and not the stick");
	dps_toggle();
	g_stick[0] = -30000;
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) == -30000, "D-pad as Stick on: a real stick still works");
	dps_dirs(DPS_RIGHT);
	CHECK(axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) > 32000, "the d-pad held wins");
	dps_reset();
	diatom_env_analog(false);
	g_pad = DIATOM_BIT(DIATOM_BTN_SLEFT);
	CHECK(joy(RETRO_DEVICE_ID_JOYPAD_LEFT) == 1, "and the next game's stick is the d-pad again");

	printf(failures ? "padfold: %d FAILED\n" : "padfold: all pass\n", failures);
	return failures != 0;
}
