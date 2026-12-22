/* SPDX-License-Identifier: MIT */
/* The Android port's sound, through AAudio: diatom_port_audio_*, _mic_*,
 * _mute_* and the (absent) levels.
 *
 * The frame loop only ever touches a lock-free ring. The stream is opened,
 * started, stopped and closed by a thread of its own, because each of those can
 * take tens of milliseconds and a headset can be pulled out at any moment:
 * AAudio then stops the stream for good and it must be closed (never from its
 * own callback) and opened again on the new route.
 *
 * Android mixes every app and owns the volume, so there is no codec to hand
 * over, no level to set and no device to name: SETAUDIO's string is only kept
 * and said back. */
#include <aaudio/AAudio.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "android_audio.h"
#include "diatom_port.h"

/* A power of two above the capacity: the ring's own size is not a limit
 * anyone sees. */
#define RING 4096u
static int16_t           g_ring[RING * 2];
static _Atomic uint32_t  g_w, g_r;          /* frames ever written, read */

static pthread_mutex_t   g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t    g_cv = PTHREAD_COND_INITIALIZER;
static bool              g_want;            /* guarded by g_mx: a game is sounding */
static bool              g_up;              /* the control thread exists */
static _Atomic bool      g_dead;            /* the route went; reopen */
static _Atomic bool      g_pulling;         /* the sink takes sound: START_CALLS callbacks since the open */
static _Atomic int       g_calls;
#define START_CALLS 6
static _Atomic bool      g_muted;
static _Atomic unsigned  g_short;           /* callbacks that found too little */
static unsigned          g_short_heard;     /* those that a later write followed: gaps, not a game's end */
static _Atomic unsigned  g_reopens;
static _Atomic int       g_burst, g_bufsize, g_xruns;
static char              g_name[128];
static bool              g_verbose;         /* say when a gap was */
static uint64_t          g_begun;

static void logf_(diatom_log_level lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(diatom_log_level lvl, const char *fmt, ...)
{
	char m[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(m, sizeof m, fmt, ap);
	va_end(ap);
	diatom_port_log(lvl, m);
}

/* On AAudio's real-time thread. */
static aaudio_data_callback_result_t on_data(AAudioStream *s, void *user, void *out, int32_t n)
{
	uint32_t r = atomic_load_explicit(&g_r, memory_order_relaxed);
	uint32_t have = atomic_load_explicit(&g_w, memory_order_acquire) - r;
	uint32_t take = have < (uint32_t)n ? have : (uint32_t)n, first;
	int16_t *o = out;

	(void)user;
	/* A new stream asks for its first buffers at once and then for nothing
	 * until the hardware is awake (a cold one took over a second on the Odin):
	 * those get silence, and only then does the queue count as drained. */
	if (atomic_load_explicit(&g_calls, memory_order_relaxed) < START_CALLS) {
		memset(o, 0, (size_t)n * 4);
		if (atomic_fetch_add(&g_calls, 1) + 1 == START_CALLS)
			atomic_store_explicit(&g_pulling, true, memory_order_release);
		return AAUDIO_CALLBACK_RESULT_CONTINUE;
	}
	first = RING - r % RING;
	if (first > take) first = take;
	if (atomic_load_explicit(&g_muted, memory_order_relaxed)) memset(o, 0, take * 4);
	else {
		memcpy(o, g_ring + (r % RING) * 2, first * 4);
		memcpy(o + first * 2, g_ring, (take - first) * 4);
	}
	memset(o + take * 2, 0, ((uint32_t)n - take) * 4);
	atomic_store_explicit(&g_r, r + take, memory_order_release);
	if (take < (uint32_t)n) atomic_fetch_add_explicit(&g_short, 1, memory_order_relaxed);

	/* Google's own tuning: a deeper device buffer after each xrun. */
	{
		int x = AAudioStream_getXRunCount(s);

		if (x > atomic_load_explicit(&g_xruns, memory_order_relaxed)) {
			int b = AAudioStream_setBufferSizeInFrames(s, AAudioStream_getBufferSizeInFrames(s) +
			                                              AAudioStream_getFramesPerBurst(s));
			if (b > 0) atomic_store_explicit(&g_bufsize, b, memory_order_relaxed);
			atomic_store_explicit(&g_xruns, x, memory_order_relaxed);
		}
	}
	return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void on_error(AAudioStream *s, void *user, aaudio_result_t err)
{
	(void)s; (void)user; (void)err;
	atomic_store(&g_dead, true);
	pthread_mutex_lock(&g_mx);
	pthread_cond_signal(&g_cv);
	pthread_mutex_unlock(&g_mx);
}

static AAudioStream *out_open(void)
{
	AAudioStreamBuilder *b = NULL;
	AAudioStream *s = NULL;
	aaudio_result_t e;

	if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return NULL;
	AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
	AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
	AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
	AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
	AAudioStreamBuilder_setChannelCount(b, 2);
	AAudioStreamBuilder_setSampleRate(b, ANDROID_AUDIO_RATE);   /* AAudio converts */
	AAudioStreamBuilder_setDataCallback(b, on_data, NULL);
	AAudioStreamBuilder_setErrorCallback(b, on_error, NULL);
	e = AAudioStreamBuilder_openStream(b, &s);
	AAudioStreamBuilder_delete(b);
	if (e != AAUDIO_OK) {
		logf_(DIATOM_LOG_WARN, "audio: no stream: %s", AAudio_convertResultToText(e));
		return NULL;
	}
	g_burst = AAudioStream_getFramesPerBurst(s);
	g_bufsize = AAudioStream_setBufferSizeInFrames(s, g_burst * 2);
	g_xruns = 0;
	atomic_store(&g_calls, 0);
	logf_(DIATOM_LOG_INFO, "audio: opened device %d at %d Hz, burst %d, buffer %d of %d%s",
	      AAudioStream_getDeviceId(s), AAudioStream_getSampleRate(s), g_burst, g_bufsize,
	      AAudioStream_getBufferCapacityInFrames(s),
	      AAudioStream_getPerformanceMode(s) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ? ", low latency" : "");
	return s;
}

/* Owns the stream. Closed, not paused, when no game sounds: an open one keeps
 * the audio hardware up. */
static void *control(void *arg)
{
	AAudioStream *s = NULL;

	(void)arg;
	pthread_setname_np(pthread_self(), "diatom-audio");
	pthread_mutex_lock(&g_mx);
	for (;;) {
		bool want = g_want;

		if (s && (!want || atomic_load(&g_dead))) {
			bool died = atomic_exchange(&g_dead, false);

			pthread_mutex_unlock(&g_mx);
			AAudioStream_requestStop(s);
			AAudioStream_close(s);
			s = NULL;
			atomic_store(&g_pulling, false);
			if (died) {
				atomic_fetch_add(&g_reopens, 1);
				logf_(DIATOM_LOG_WARN, "audio: the route changed; opening the new one");
			}
			pthread_mutex_lock(&g_mx);
			continue;
		}
		if (!s && want) {
			atomic_store(&g_dead, false);
			pthread_mutex_unlock(&g_mx);
			s = out_open();
			if (s && AAudioStream_requestStart(s) != AAUDIO_OK) { AAudioStream_close(s); s = NULL; }
			pthread_mutex_lock(&g_mx);
			if (!s) {                       /* none just now: again in a second */
				struct timespec t;

				clock_gettime(CLOCK_REALTIME, &t);
				t.tv_sec++;
				pthread_cond_timedwait(&g_cv, &g_mx, &t);
			}
			continue;
		}
		pthread_cond_wait(&g_cv, &g_mx);
	}
	return NULL;
}

static void want(bool on)
{
	pthread_mutex_lock(&g_mx);
	if (g_want != on) {
		g_want = on;
		pthread_cond_signal(&g_cv);
	}
	pthread_mutex_unlock(&g_mx);
}

void android_audio_init(void)
{
	pthread_t t;

	g_up = pthread_create(&t, NULL, control, NULL) == 0;
	if (g_up) pthread_detach(t);
}

size_t diatom_port_audio_queued(void)
{
	return atomic_load_explicit(&g_w, memory_order_relaxed) -
	       atomic_load_explicit(&g_r, memory_order_acquire);
}

/* Never blocks. Until the sink pulls - it opens on the first write, and again
 * after a route change - the queue holds half its capacity, the level rate
 * control aims at, and what comes after goes nowhere but is taken: reported as
 * refused, the host would wait for a sink that is not there yet. */
size_t diatom_port_audio_write(const int16_t *frames, size_t n)
{
	uint32_t w = atomic_load_explicit(&g_w, memory_order_relaxed), first, limit;
	size_t q, room, take;
	bool pulling;

	if (!frames || !n) return 0;
	if (!g_want) want(true);
	pulling = atomic_load_explicit(&g_pulling, memory_order_acquire);
	{
		unsigned sh = atomic_load_explicit(&g_short, memory_order_relaxed);

		if (g_verbose && sh != g_short_heard)
			printf("diatom: audio gap: %u callback(s), %.1f s into the game\n", sh - g_short_heard,
			       (diatom_port_now_us() - g_begun) / 1e6);
		g_short_heard = sh;
	}
	limit = pulling ? ANDROID_AUDIO_CAPACITY : ANDROID_AUDIO_CAPACITY / 2;
	q = diatom_port_audio_queued();
	room = q < limit ? limit - q : 0;
	take = n < room ? n : room;
	first = RING - w % RING;
	if (first > take) first = (uint32_t)take;
	memcpy(g_ring + (w % RING) * 2, frames, first * 4);
	memcpy(g_ring, frames + first * 2, (take - first) * 4);
	atomic_store_explicit(&g_w, w + (uint32_t)take, memory_order_release);
	return pulling ? take : n;
}

bool diatom_port_audio_set(const char *name, char *actual, size_t cap)
{
	snprintf(g_name, sizeof g_name, "%s", name ? name : "");
	diatom_port_audio_get(actual, cap);
	return true;
}

void diatom_port_audio_get(char *out, size_t cap)
{
	if (out && cap) snprintf(out, cap, "%s", g_name);
}

void diatom_port_mute_set(bool on) { atomic_store(&g_muted, on); }
bool diatom_port_mute_get(void)    { return atomic_load(&g_muted); }

/* The launcher moves Android's media volume and the window's brightness. */
void diatom_port_level_invalidate(void) {}
bool diatom_port_level_get(diatom_level_kind k, int *i, int *c) { (void)k; (void)i; (void)c; return false; }
bool diatom_port_level_set(diatom_level_kind k, int i, int c)   { (void)k; (void)i; (void)c; return false; }
int  diatom_port_take_skip(void) { return 0; }

void android_audio_game_begin(bool verbose)
{
	g_verbose = verbose;
	g_begun = diatom_port_now_us();
	/* The last game's tail. Safe with no stream pulling, which there is not
	 * between games: g_r is the callback's otherwise. */
	if (!atomic_load(&g_pulling)) atomic_store(&g_r, atomic_load(&g_w));
	atomic_store(&g_short, 0);
	g_short_heard = 0;
	atomic_store(&g_reopens, 0);
}

void android_audio_game_end(void)
{
	printf("diatom: aaudio: %u short callback(s), %d device xrun(s), %u reopen(s), burst %d, buffer %d\n",
	       g_short_heard, atomic_load(&g_xruns), atomic_load(&g_reopens),
	       atomic_load(&g_burst), atomic_load(&g_bufsize));
}

/* ---- the microphone (ADR-0047) ----
 * Opened at the first read while a core has it on, on a thread of its own, as
 * on the Rotate: most DS games turn it on and never listen. Without the
 * RECORD_AUDIO permission the open fails and the core hears silence. */
#define MIC_RING 16384u
static pthread_mutex_t   g_mic_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t    g_mic_cv = PTHREAD_COND_INITIALIZER;
static bool              g_mic_up, g_mic_want, g_mic_on;
static unsigned          g_mic_rate;
static int16_t           g_mic_ring[MIC_RING];
static size_t            g_mic_r, g_mic_n;

static void *mic_main(void *arg)
{
	(void)arg;
	pthread_setname_np(pthread_self(), "diatom-mic");
	pthread_mutex_lock(&g_mic_mx);
	for (;;) {
		AAudioStreamBuilder *b = NULL;
		AAudioStream *s = NULL;
		aaudio_result_t e;
		unsigned rate;

		while (!g_mic_want) pthread_cond_wait(&g_mic_cv, &g_mic_mx);
		rate = g_mic_rate;
		g_mic_r = g_mic_n = 0;
		pthread_mutex_unlock(&g_mic_mx);

		e = AAudio_createStreamBuilder(&b);
		if (e == AAUDIO_OK) {
			AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
			AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
			AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
			AAudioStreamBuilder_setChannelCount(b, 1);
			AAudioStreamBuilder_setSampleRate(b, (int32_t)rate);
			e = AAudioStreamBuilder_openStream(b, &s);
			AAudioStreamBuilder_delete(b);
			if (e == AAUDIO_OK) e = AAudioStream_requestStart(s);
		}
		logf_(e == AAUDIO_OK ? DIATOM_LOG_INFO : DIATOM_LOG_WARN, "mic: %u Hz: %s", rate, AAudio_convertResultToText(e));

		pthread_mutex_lock(&g_mic_mx);
		while (g_mic_want) {
			int16_t buf[256];
			int32_t n = 0, i;

			pthread_mutex_unlock(&g_mic_mx);
			if (e == AAUDIO_OK) {
				n = AAudioStream_read(s, buf, 256, 50000000);
				if (n < 0) e = n;
			} else {
				/* No mic: rest until the core lets go, and do not hammer. */
				struct timespec t = { 0, 100000000 };
				nanosleep(&t, NULL);
			}
			pthread_mutex_lock(&g_mic_mx);
			for (i = 0; i < n; i++) {   /* the last ~100 ms, never a backlog */
				g_mic_ring[(g_mic_r + g_mic_n) % MIC_RING] = buf[i];
				if (g_mic_n < rate / 10 && g_mic_n < MIC_RING - 1) g_mic_n++;
				else g_mic_r = (g_mic_r + 1) % MIC_RING;
			}
		}
		pthread_mutex_unlock(&g_mic_mx);
		if (s) { AAudioStream_requestStop(s); AAudioStream_close(s); }
		pthread_mutex_lock(&g_mic_mx);
	}
	return NULL;
}

static void mic_want(bool on)
{
	pthread_mutex_lock(&g_mic_mx);
	if (on && !g_mic_up) {
		pthread_t t;

		g_mic_up = pthread_create(&t, NULL, mic_main, NULL) == 0;
		if (g_mic_up) pthread_detach(t);
	}
	g_mic_want = on && g_mic_up;
	pthread_cond_signal(&g_mic_cv);
	pthread_mutex_unlock(&g_mic_mx);
}

bool diatom_port_mic_open(unsigned rate)
{
	g_mic_rate = rate ? rate : ANDROID_AUDIO_RATE;
	g_mic_on = false;
	return true;
}
void diatom_port_mic_close(void)   { g_mic_on = false; mic_want(false); }
void diatom_port_mic_run(bool on)  { g_mic_on = on; if (!on) mic_want(false); }

size_t diatom_port_mic_read(int16_t *mono, size_t max)
{
	size_t got = 0;

	if (!g_mic_on || !mono || !max) return 0;
	if (!g_mic_want) mic_want(true);
	pthread_mutex_lock(&g_mic_mx);
	while (got < max && g_mic_n) {
		mono[got++] = g_mic_ring[g_mic_r];
		g_mic_r = (g_mic_r + 1) % MIC_RING;
		g_mic_n--;
	}
	pthread_mutex_unlock(&g_mic_mx);
	return got;
}

void android_audio_pause(void)
{
	want(false);
	mic_want(false);
	/* The queue stays: a resume goes on where the sound stopped. A new game
	 * empties it (android_audio_game_begin). */
}
