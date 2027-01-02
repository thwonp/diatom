/* Which output the Brick's and the H700's port open, and when: never a USB DAC
 * or headset that has not taken its level, and never "default" on the Brick,
 * which is a DAC when there is one (TortOS plorpos-lxzb.48). The ports' own
 * audio_open and audio_set, cut out by the Makefile, on a made-up SDL. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../port/outgate.h"

#define DAC "plughw:CARD=KA13,DEV=0"

typedef unsigned SDL_AudioDeviceID;
typedef struct { int freq, channels, samples, size; unsigned format; } SDL_AudioSpec;
#define AUDIO_S16SYS 0
#define SDL_INIT_AUDIO 0
#define SDL_memset memset
#define AUDIO_RATE 48000
#define DIATOM_LOG_INFO 0
#define DIATOM_LOG_WARN 1

static char g_on[128];              /* what was opened last: AUDIODEV, or "default" */
static int  g_opens;
static int SDL_WasInit(int f) { (void)f; return 1; }
static int SDL_InitSubSystem(int f) { (void)f; return 0; }
__attribute__((unused)) static const char *SDL_GetError(void) { return "test"; }
__attribute__((unused)) static int SDL_SetError(const char *e) { (void)e; return -1; }
__attribute__((unused)) static void SDL_CloseAudioDevice(SDL_AudioDeviceID id) { (void)id; g_on[0] = '\0'; }
static void SDL_PauseAudioDevice(SDL_AudioDeviceID id, int on) { (void)id; (void)on; }
static SDL_AudioDeviceID SDL_OpenAudioDevice(const char *n, int c, const SDL_AudioSpec *w, SDL_AudioSpec *h, int a)
{
	const char *dev = getenv("AUDIODEV");

	(void)n; (void)c; (void)a;
	*h = *w;
	snprintf(g_on, sizeof g_on, "%s", dev ? dev : "default");
	return (SDL_AudioDeviceID)++g_opens;
}
static void diatom_port_log(int l, const char *m) { (void)l; (void)m; }

static SDL_AudioDeviceID g_audio;
static int g_capped = -1;           /* the opens there were when the level was looked at */
static void gain_output(const char *pcm) { if (!pcm || !strstr(pcm, "CARD=")) g_capped = g_opens; }
#ifdef TEST_BRICK
static char g_audio_dev[128];
static bool g_released;             /* let go while no game plays */
static pthread_mutex_t g_rest_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_rest_cv = PTHREAD_COND_INITIALIZER;
static void scan_park(void) {}
void diatom_port_audio_get(char *out, size_t cap);
#endif
#include "outgate_port.inc"

static int fails;
static void ck(bool ok, const char *what)
{
	printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) fails++;
}

static void permit(const char *out, const char *node)
{
	struct stat st;
	FILE *f = fopen(OUTGATE_FILE, "w");

	if (!f || stat(node, &st) != 0) exit(1);
	fprintf(f, "%s\n%s %llu %lld\n", out, node, (unsigned long long)st.st_ino, (long long)st.st_mtime);
	fclose(f);
}

int main(int argc, char **argv)
{
	(void)argc;
	unlink(OUTGATE_FILE);
#ifdef TEST_BRICK
	char at[128];

	audio_open(NULL);
	ck(!strcmp(g_on, "Playback"), "Brick: starts on the codec by name");
	ck(!diatom_port_audio_set(DAC, at, sizeof at) && !strcmp(g_on, "Playback") && !at[0],
	   "a DAC without its level is refused: the codec, and it says so");
	permit(DAC, argv[0]);
	ck(diatom_port_audio_set(DAC, at, sizeof at) && !strcmp(g_on, DAC), "with it, opened");
	permit("bt_00_11_22_33_44_55", argv[0]);
	audio_open(NULL);
	ck(!strcmp(g_on, "Playback"), "a sink that died leaves the codec, not the default");
	g_audio = 0; g_released = true; g_audio_dev[0] = g_on[0] = '\0';
	ck(diatom_port_audio_set("Playback", at, sizeof at) && !strcmp(at, "Playback") && !g_on[0] && g_released,
	   "let go: the codec named again stays let go");
	permit(DAC, argv[0]);
	ck(diatom_port_audio_set(DAC, at, sizeof at) && !strcmp(g_on, DAC) && !g_released, "a DAC then is opened at once");
#else
	ck(!audio_open_id(DAC) && !g_opens, "H700: a DAC without its level is not opened");
	ck(audio_open_id("") && !strcmp(g_on, "default"), "the codec is");
	permit(DAC, argv[0]);
	ck(audio_open_id(DAC) && !strcmp(g_on, DAC), "and the DAC once it has it");
	permit("bt_00_11_22_33_44_55", argv[0]);
	ck(!audio_open_id(DAC), "another output's level is not the DAC's");
#endif
	g_capped = -1;
	audio_open(NULL);
	ck(g_capped == g_opens - 1, "the 3.5mm limit is looked at before the codec opens");
	unlink(OUTGATE_FILE);
	return fails != 0;
}
