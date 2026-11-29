/* SPDX-License-Identifier: MIT */
/* hwcore: a GLES libretro core for diatom's HW render (plorpos-0spp.1). It
 * draws a picture whose orientation can be read off a screenshot - the
 * whole frame dark grey, a red square top-left, a blue square bottom-right,
 * a green bar sweeping left to right once a second - with nothing but
 * scissored clears, so it needs no shader and works on any GLES 2 or 3.
 * 320x240 at 60 fps, bottom-left origin (GL's own, as most GL cores use).
 * Frames drawn are counted to stderr every 300. No content needed. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/libretro.h"

#define W 320
#define H 240
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_SCISSOR_TEST     0x0C11
#define GL_FRAMEBUFFER      0x8D40

static retro_environment_t env;
static retro_video_refresh_t video;
static struct retro_hw_render_callback hw;
static unsigned frame;
static void (*p_BindFramebuffer)(unsigned, unsigned);
static void (*p_Viewport)(int, int, int, int);
static void (*p_Scissor)(int, int, int, int);
static void (*p_Enable)(unsigned);
static void (*p_Disable)(unsigned);
static void (*p_ClearColor)(float, float, float, float);
static void (*p_Clear)(unsigned);

static void context_reset(void)
{
#define L(n) p_##n = (void *)hw.get_proc_address("gl" #n)
	L(BindFramebuffer); L(Viewport); L(Scissor); L(Enable); L(Disable); L(ClearColor); L(Clear);
#undef L
	fprintf(stderr, "hwcore: context_reset, fbo %u\n", (unsigned)hw.get_current_framebuffer());
}
static void context_destroy(void) { fprintf(stderr, "hwcore: context_destroy after %u frames\n", frame); }

/* (x, y) from the top-left, as a screenshot reads; GL's scissor is bottom-left. */
static void box(int x, int y, int w, int h, float r, float g, float b)
{
	p_Scissor(x, H - y - h, w, h);
	p_ClearColor(r, g, b, 1);
	p_Clear(GL_COLOR_BUFFER_BIT);
}

void retro_set_environment(retro_environment_t cb) { env = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
void retro_init(void) { }
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_get_system_info(struct retro_system_info *i)
{
	memset(i, 0, sizeof *i);
	i->library_name = "hwcore";
	i->library_version = "1";
	i->valid_extensions = "hw|bin|txt";
}
void retro_get_system_av_info(struct retro_system_av_info *a)
{
	memset(a, 0, sizeof *a);
	a->geometry.base_width = a->geometry.max_width = W;
	a->geometry.base_height = a->geometry.max_height = H;
	a->geometry.aspect_ratio = 4.0f / 3.0f;
	a->timing.fps = 60;
	a->timing.sample_rate = 48000;
}
void retro_set_controller_port_device(unsigned p, unsigned d) { (void)p; (void)d; }
void retro_reset(void) { frame = 0; }
bool retro_load_game(const struct retro_game_info *g)
{
	bool no_game = true;

	(void)g;
	env(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
	memset(&hw, 0, sizeof hw);
	hw.context_type = RETRO_HW_CONTEXT_OPENGLES3;
	hw.version_major = 3;
	hw.context_reset = context_reset;
	hw.context_destroy = context_destroy;
	hw.bottom_left_origin = true;
	if (!env(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		fprintf(stderr, "hwcore: SET_HW_RENDER refused\n");
		return false;
	}
	return true;
}
bool retro_load_game_special(unsigned t, const struct retro_game_info *g, size_t n) { (void)t; (void)g; (void)n; return false; }
void retro_unload_game(void) { }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void retro_run(void)
{
	int bar = (int)(frame % 60) * (W - 16) / 59;

	p_BindFramebuffer(GL_FRAMEBUFFER, (unsigned)hw.get_current_framebuffer());
	p_Viewport(0, 0, W, H);
	p_Enable(GL_SCISSOR_TEST);
	box(0, 0, W, H, 0.2f, 0.2f, 0.2f);
	box(8, 8, 48, 48, 1, 0, 0);               /* red, top-left */
	box(W - 56, H - 56, 48, 48, 0, 0, 1);     /* blue, bottom-right */
	box(bar, H / 2 - 8, 16, 16, 0, 1, 0);      /* green, sweeping */
	p_Disable(GL_SCISSOR_TEST);
	video(RETRO_HW_FRAME_BUFFER_VALID, W, H, 0);
	if (++frame % 300 == 0) fprintf(stderr, "hwcore: %u frames\n", frame);
}
size_t retro_serialize_size(void) { return sizeof frame; }
bool retro_serialize(void *d, size_t n) { if (n < sizeof frame) return false; memcpy(d, &frame, sizeof frame); return true; }
bool retro_unserialize(const void *d, size_t n) { if (n < sizeof frame) return false; memcpy(&frame, d, sizeof frame); return true; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
