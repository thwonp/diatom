/* SPDX-License-Identifier: MIT */
/* A volume key just after a DAC took the sound from the speaker (TortOS
 * plorpos-lxzb.49): port/gkd.c's own lines, cut out by the Makefile, on a
 * made-up wpctl. The DAC comes at 20 and the launcher caps it at 6. */
#include <pthread.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GAIN_LEVELS 20
static int g_level = -1, g_spk = 17, g_dac = 20, g_peak, g_def = 30;
static int g_slow;              /* looks that still show the level before a set */
static int g_before = -1;
static pthread_mutex_t pw = PTHREAD_MUTEX_INITIALIZER;

uint64_t diatom_port_now_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static int diatom_volume_top(int count) { return count - 1; }
static void osd_show(int k, int l, int m) { (void)k; (void)l; (void)m; }

static FILE *fake_popen(const char *cmd, const char *mode)
{
	FILE *f = tmpfile();
	(void)mode;
	pthread_mutex_lock(&pw);
	if (strstr(cmd, "inspect")) fprintf(f, "id %d, type PipeWire:Interface:Node\n    x\n", g_def);
	else {
		int lv = strstr(cmd, "31") || (strstr(cmd, "@DEF") && g_def == 31) ? g_dac : g_spk;
		if (g_slow > 0 && g_before >= 0) { g_slow--; lv = g_before; }
		fprintf(f, "Volume: %.2f\n", lv / 20.0);
	}
	pthread_mutex_unlock(&pw);
	rewind(f);
	return f;
}
static int fake_spawn(pid_t *pid, const char *file, const void *a, const void *b, char *const argv[], char *const env[])
{
	(void)file; (void)a; (void)b; (void)env;
	*pid = 0;
	pthread_mutex_lock(&pw);
	int lv = atoi(argv[3]) / 5;
	bool dac = !strcmp(argv[2], "31") || (argv[2][0] == '@' && g_def == 31);
	g_before = dac ? g_dac : g_spk;
	*(dac ? &g_dac : &g_spk) = lv;
	if (dac && lv > g_peak) g_peak = lv;
	pthread_mutex_unlock(&pw);
	return 0;
}
#define popen fake_popen
#define pclose fclose
#define posix_spawnp fake_spawn
#define waitpid(p, s, f) ((void)(p), (void)(s))
#include "gkdvol.inc"

static int fails;
static void ck(bool ok, const char *what)
{
	printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) fails++;
}
static void wait_ms(int ms) { usleep(ms * 1000); }

int main(void)
{
	pthread_t t;

	pthread_create(&t, NULL, vol_worker, NULL);
	gain_ensure();
	wait_ms(1200);
	gain_nudge(+1); wait_ms(50);
	g_slow = 2;
	gain_nudge(+1); wait_ms(150);
	ck(g_spk == 19 && g_level == 19, "keys step the speaker, also when a set shows late");
	gain_nudge(-1); gain_nudge(-1); wait_ms(150);
	ck(g_spk == 17, "and down");

	/* The DAC has the sound, not capped yet; then capped; keys all along. */
	pthread_mutex_lock(&pw); g_def = 31; pthread_mutex_unlock(&pw);
	gain_nudge(+1); wait_ms(100);
	pthread_mutex_lock(&pw); g_dac = 6; pthread_mutex_unlock(&pw);
	g_peak = 0;
	for (int i = 0; i < 5; i++) { gain_nudge(+1); wait_ms(60); }
	ck(g_peak <= 6 && g_dac == 6, "a key right after a DAC came does not step from the speaker's level");
	wait_ms(1000);
	gain_nudge(+1); wait_ms(200);
	gain_nudge(+1); wait_ms(200);
	ck(g_dac >= 7 && g_dac <= 8 && g_peak <= 8, "a moment later it steps from the DAC's own");
	gain_nudge(-1); wait_ms(200);
	ck(g_spk == 17, "the speaker keeps its level");

	/* Out again: a step from the DAC's level only ever turns the speaker down. */
	pthread_mutex_lock(&pw); g_def = 30; pthread_mutex_unlock(&pw);
	gain_nudge(+1); wait_ms(200);
	ck(g_spk <= 17, "nothing gets louder when the DAC goes");

	/* A game starts, the launcher's level still that of a DAC pulled just before. */
	wait_ms(1100);
	for (int lv = 6; lv <= 17; lv += 11) {
		pthread_mutex_lock(&pw); g_spk = 6; pthread_mutex_unlock(&pw);
		pthread_mutex_lock(&g_vol_mu); g_vol_gen++; g_vol_got = g_vol_moved = -1; pthread_mutex_unlock(&g_vol_mu);
		g_level = lv;
		gain_apply();
		wait_ms(200);
		gain_ensure();
		ck(g_spk == 6 && g_level == 6, lv > 6 ? "a game's first level does not raise the output it finds" : "the launcher's own level is taken at a game's start");
	}
	gain_nudge(+1); wait_ms(200);
	ck(g_spk == 7, "and the keys work from there");
	return fails != 0;
}
