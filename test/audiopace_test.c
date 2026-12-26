/* SPDX-License-Identifier: MIT */
/* Rate control (src/audio.c) after PPSSPP's frame skip, where the sound queue is the clock and stands full (TortOS
 * plorpos-5usn): what it learned there must not outlast it. On simulated time, with a sink that drains at exactly its rate. */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>

static double now_us, silence_us, drained_to;
static double queue;

static int sim_sleep(const struct timespec *t, struct timespec *left) { (void)left; now_us += t->tv_sec * 1e6 + t->tv_nsec / 1e3; return 0; }
#define nanosleep sim_sleep
#include "../src/audio.c"

#define RATE     44100
#define CAPACITY 4096
#define FRAME_US (1e6 / 59.94)

static void drain(void)
{
	const double want = (now_us - drained_to) * 0.048;

	if (want > queue) silence_us += (want - queue) / 0.048;
	queue = fmax(0, queue - want);
	drained_to = now_us;
}
size_t diatom_port_audio_queued(void) { drain(); return (size_t)queue; }
size_t diatom_port_audio_write(const int16_t *f, size_t n)
{
	(void)f;
	drain();
	if (n > (size_t)(CAPACITY - queue)) n = (size_t)(CAPACITY - queue);
	queue += (double)n;
	return n;
}

/* `secs` of calls of `n` frames that take `cost` us each, paced as main.c paces them; returns the game's speed. */
static double play(double secs, int n, double cost)
{
	static int16_t sound[RATE / 10 * 2];
	const double t0 = now_us;
	double due = now_us, made = 0;
	static double part;

	while (now_us < t0 + secs * 1e6) {
		size_t k;

		now_us += cost;
		part += n * RATE * FRAME_US / 1e6;
		k = (size_t)part;
		part -= (double)k;
		diatom_audio_push(sound, k);
		diatom_audio_set_paces(n > 1);
		diatom_audio_sync();
		made += n * FRAME_US;
		due += n * FRAME_US * (n > 1 ? 0.99 : 1);
		if (due > now_us) now_us = due;
		else due = fmax(due, now_us - 4 * FRAME_US);
	}
	return made / (now_us - t0);
}

int main(void)
{
	int failures = 0;

	for (int wide = 0; wide < 2; wide++) {
		double speed, was;

		diatom_audio_set_reach(wide);
		diatom_audio_configure(RATE, 48000, CAPACITY);
		now_us = drained_to = queue = 0;
		diatom_audio_prime();
#define CHECK(c, ...) do { printf((c) ? "  ok   " : "  FAIL "); printf("%s reach: ", wide ? "wide" : "plain"); printf(__VA_ARGS__); printf("\n"); if (!(c)) failures++; } while (0)
		was = silence_us;
		speed = play(180, 2, 8000);
		CHECK(silence_us == was && fabs(speed - 1) < 0.001, "3 min at two frames a call: %.2f %% speed, %.0f ms silent", speed * 100, (silence_us - was) / 1000);
		was = silence_us;
		speed = play(60, 1, 8000);
		CHECK(silence_us == was && fabs(speed - 1) < 0.001, "then a frame a call: %.2f %% speed, %.0f ms silent", speed * 100, (silence_us - was) / 1000);
		(void)play(600, 2, 45000);   /* too heavy: three quarters of full speed, the queue low */
		(void)play(60, 2, 8000);
		speed = play(20, 2, 8000);
		CHECK(fabs(speed - 1) < 0.001, "10 min too slow, then a minute light: %.2f %% speed", speed * 100);
	}
	printf(failures ? "FAILED\n" : "all ok\n");
	return failures != 0;
}
