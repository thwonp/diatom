/* SPDX-License-Identifier: MIT */
/* Android port (plorp): diatom as a library inside an app's :game process.
 *
 *   - The app owns the window. Its Surface arrives over Binder on some other
 *     thread and can go at any moment (a menu, the screen off, another app), so
 *     the GL context lives on a pbuffer of its own and the window is only
 *     borrowed: made current at a present, let go at every present_stop. A
 *     surface that is not current here can be dropped from any thread at once;
 *     one that is, by the frame loop within a frame (surface_clear waits).
 *   - Drawing is gkd_gl.c's, as on the GKD: shader chains, DS splits, the
 *     overlay, HW-render cores.
 *   - SurfaceFlinger latches a buffer per refresh. For a core whose rate is
 *     near a whole fraction of the panel's (60 on 60 Hz, 60 on 120 Hz) the loop
 *     is locked to the panel's clock, read from AChoreographer; any other core
 *     keeps its own clock.
 *   - The pad is a page of shared memory the app's main process writes
 *     (pd_shm.h). Sound is port/android_audio.c.
 *
 * main.c is compiled with main renamed to diatom_main; pd_diatom_start (at the
 * end) runs it on a thread. */
#define _GNU_SOURCE   /* cpu_set_t */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/choreographer.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_window.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "android_audio.h"
#include "android_host.h"
#include "diatom_port.h"
#include "finger.h"
#include "gkd_gl.h"
#include "pd_diatom.h"
#include "pd_shm.h"

int diatom_main(int argc, char **argv);

/* ---------- log and clock ------------------------------------------------- */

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

void diatom_port_log(diatom_log_level lvl, const char *msg)
{
	static const char *const tag[] = { "debug", "info", "warn", "error" };

	fprintf(stderr, "[%s] %s\n", tag[lvl], msg);
	if (lvl >= DIATOM_LOG_WARN)
		__android_log_write(lvl == DIATOM_LOG_WARN ? ANDROID_LOG_WARN : ANDROID_LOG_ERROR, "diatom", msg);
}

static uint64_t now_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);   /* AChoreographer's clock too */
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint64_t diatom_port_now_us(void) { return now_ns() / 1000; }

/* ---------- the panel's clock --------------------------------------------- */

/* A thread whose looper receives AChoreographer's callbacks while a game
 * presents. Each carries the time of the refresh it belongs to; from those come
 * the period and the phase, and the frame loop sleeps to the clock they make
 * rather than waiting to be woken by them. */
static pthread_mutex_t g_vs_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_vs_cv = PTHREAD_COND_INITIALIZER;
static bool   g_vs_run, g_vs_up;
static double g_vs_period;       /* ns; 0 until measured */
static double g_vs_ref;          /* a refresh */
static int64_t g_vs_last;
static int    g_vs_n, g_vs_odd;

static void vs_tick(int64_t t)
{
	pthread_mutex_lock(&g_vs_mx);
	if (g_vs_last && t > g_vs_last) {
		double dt = (double)(t - g_vs_last);

		if (g_vs_period <= 0) {
			if (dt > 3e6 && dt < 50e6) { g_vs_period = dt; g_vs_n = 0; }
		} else {
			double n = round(dt / g_vs_period);

			if (n >= 1 && n <= 8 && fabs(dt - n * g_vs_period) < g_vs_period * 0.08) {
				double w = g_vs_n < 100 ? 1.0 / (g_vs_n + 2) : 0.01;

				g_vs_period += (dt / n - g_vs_period) * w;
				g_vs_n++;
				g_vs_odd = 0;
			} else if (++g_vs_odd > 6) {   /* another refresh rate */
				g_vs_period = 0;
				g_vs_odd = 0;
			}
		}
	}
	g_vs_last = t;
	g_vs_ref = (double)t;
	pthread_mutex_unlock(&g_vs_mx);
}

static void vs_frame(int64_t t, void *user)
{
	bool run;

	vs_tick(t);
	pthread_mutex_lock(&g_vs_mx);
	run = g_vs_run;
	pthread_mutex_unlock(&g_vs_mx);
	if (run) AChoreographer_postFrameCallback64(AChoreographer_getInstance(), vs_frame, user);
	else     *(bool *)user = false;
}

static void *vs_main(void *arg)
{
	(void)arg;
	pthread_setname_np(pthread_self(), "diatom-vsync");
	setpriority(PRIO_PROCESS, (id_t)gettid(), -8);
	ALooper_prepare(0);
	for (;;) {
		bool posted = true;

		pthread_mutex_lock(&g_vs_mx);
		while (!g_vs_run) pthread_cond_wait(&g_vs_cv, &g_vs_mx);
		g_vs_last = 0;
		pthread_mutex_unlock(&g_vs_mx);
		AChoreographer_postFrameCallback64(AChoreographer_getInstance(), vs_frame, &posted);
		while (posted) ALooper_pollOnce(-1, NULL, NULL, NULL);
	}
	return NULL;
}

static void vs_run(bool on)
{
	if (g_vs_run == on) return;
	pthread_mutex_lock(&g_vs_mx);
	if (on && !g_vs_up) {
		pthread_t t;

		g_vs_up = pthread_create(&t, NULL, vs_main, NULL) == 0;
		if (g_vs_up) pthread_detach(t);
	}
	g_vs_run = on;
	pthread_cond_signal(&g_vs_cv);
	pthread_mutex_unlock(&g_vs_mx);
}

/* ---------- EGL and the borrowed window ----------------------------------- */

static EGLDisplay  g_dpy = EGL_NO_DISPLAY;
static EGLConfig   g_cfg;
static EGLContext  g_ctx = EGL_NO_CONTEXT;
static EGLSurface  g_pb  = EGL_NO_SURFACE;
static int         g_offscreen;            /* DIATOM_OFFSCREEN: the pbuffer is the screen (tests) */

/* Guarded by g_win_mx. g_bound: g_es is current on diatom's thread. */
static pthread_mutex_t g_win_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_win_cv = PTHREAD_COND_INITIALIZER;
static ANativeWindow  *g_next;             /* arrived, not yet drawn to */
static ANativeWindow  *g_win;              /* g_es's */
static EGLSurface      g_es = EGL_NO_SURFACE;
static bool            g_bound, g_drop;
static int             g_new_w, g_new_h;   /* the size last announced */

static int                g_sw = 1280, g_sh = 720;
static diatom_port_caps  *g_caps;
static bool               g_resized;
static double             g_fps;           /* the game's, 0 between games */

static int32_t (*p_setFrameRate)(ANativeWindow *, float, int8_t);   /* API 30 */

/* Under g_win_mx, with g_es not current anywhere. */
static void win_free(void)
{
	if (g_es != EGL_NO_SURFACE) eglDestroySurface(g_dpy, g_es);
	if (g_win) ANativeWindow_release(g_win);
	g_es = EGL_NO_SURFACE;
	g_win = NULL;
	g_drop = false;
	pthread_cond_broadcast(&g_win_cv);
}

static unsigned g_gq_w, g_gq_r;            /* frames whose times on the glass are asked for */

/* Diatom's thread, under g_win_mx. */
static void win_unbind(void)
{
	if (!g_bound) return;
	g_gq_w = 0;                        /* asked for anew: another surface may get the same handle */
	eglMakeCurrent(g_dpy, g_pb, g_pb, g_ctx);
	g_bound = false;
	pthread_cond_broadcast(&g_win_cv);
}

static void win_rate(void)
{
	/* 0 = compatibility default: the system may pick a multiple. */
	if (p_setFrameRate && g_win) p_setFrameRate(g_win, (float)g_fps, 0);
}

/* One buffer more for the window, for a game with a frame of lead: the driver
 * takes three, and with all of them on their way to the glass the next present
 * waited for one to come back (Ocarina on the One35: 741 of 3570 over 5 ms).
 * The NDK has no call for it, so this is the window's own table, whose layout
 * every GPU driver is built against (system/window.h); checked by its magic. */
struct win_abi {
	int magic, version;
	void *reserved[4];
	void (*inc)(void *), (*dec)(void *);
	uint32_t flags;
	int min_interval, max_interval;
	float xdpi, ydpi;
	intptr_t oem[4];
	int (*set_interval)(ANativeWindow *, int);
	void *old1, *old2, *old3;
	int (*query)(const ANativeWindow *, int, int *);
	int (*perform)(ANativeWindow *, int, ...);
};
static bool g_more, g_more_done;           /* wanted; done for this window */
static bool g_keep;                        /* the window shows every frame, see lead_on */
static bool g_away, g_forced;              /* the app is not in front; win_unblock was here. Under g_win_mx */

static const struct win_abi *win_table(void)
{
	const struct win_abi *a = (const struct win_abi *)g_win;

	return a && a->magic == 0x5f776e64 /* _wnd */ && a->query && a->perform && a->set_interval ? a : NULL;
}

static void win_more(void)
{
	const struct win_abi *a = win_table();
	int held = 0, rc;

	g_more_done = true;
	if (!a) return;
	if (a->query(g_win, 3 /* MIN_UNDEQUEUED_BUFFERS */, &held) != 0 || held < 1 || held > 8) return;
	rc = a->perform(g_win, 4 /* SET_BUFFER_COUNT */, (size_t)held + 4);
	logf_(DIATOM_LOG_INFO, "display: %d buffers, %d of them the screen's: %s", held + 4, held, rc ? "refused" : "ok");
}

/* Whether the window shows every frame, before a present; diatom's thread. Never
 * without a way back out: such a swap waits for the screen to take a picture, for
 * as long as that lasts, and with it the pause and its save. */
static void win_keep(bool want)
{
	pthread_mutex_lock(&g_win_mx);
	want = want && !g_away && !g_drop && win_table();
	if (g_forced) { eglSwapInterval(g_dpy, 0); g_keep = g_forced = false; }   /* the driver still has the old one */
	if (g_keep != want) eglSwapInterval(g_dpy, g_keep = want);
	pthread_mutex_unlock(&g_win_mx);
}

/* The way out, from any thread, under g_win_mx: at interval 0 the window's queue
 * drops a picture rather than wait, and a swap already waiting goes on. */
static void win_unblock(void)
{
	const struct win_abi *a = win_table();

	if (a) { a->set_interval(g_win, 0); g_forced = true; }
}

/* The window current, if there is one; diatom's thread. */
static bool win_bind(void)
{
	bool fresh = false, ok;

	if (g_offscreen) return true;
	pthread_mutex_lock(&g_win_mx);
	if (g_drop || g_next) { win_unbind(); win_free(); }
	if (g_next) {
		g_win = g_next;
		g_next = NULL;
		g_es = eglCreateWindowSurface(g_dpy, g_cfg, g_win, NULL);
		if (g_es == EGL_NO_SURFACE) {
			logf_(DIATOM_LOG_WARN, "display: no EGL surface: 0x%x", eglGetError());
			win_free();
		}
		fresh = true;
		g_more_done = false;
	}
	if (g_es != EGL_NO_SURFACE && !g_bound) {
		if (eglMakeCurrent(g_dpy, g_es, g_es, g_ctx)) {
			g_bound = true;
			/* The newest frame wins; the pacing is ours (vsync_wait). */
			eglSwapInterval(g_dpy, 0);
			g_keep = false;
		} else {
			logf_(DIATOM_LOG_WARN, "display: window not current: 0x%x", eglGetError());
			win_free();
			eglMakeCurrent(g_dpy, g_pb, g_pb, g_ctx);
		}
	}
	ok = g_bound;
	if (ok && fresh) win_rate();
	pthread_mutex_unlock(&g_win_mx);
	if (ok && fresh) {
		EGLint w = 0, h = 0;

		eglQuerySurface(g_dpy, g_es, EGL_WIDTH, &w);
		eglQuerySurface(g_dpy, g_es, EGL_HEIGHT, &h);
		if (w > 1 && h > 1 && (w != g_sw || h != g_sh)) { g_sw = w; g_sh = h; g_resized = true; }
		logf_(DIATOM_LOG_INFO, "display: window %dx%d", w, h);
	}
	return ok;
}

static void glass_before_swap(void);
static void glass_after_swap(void);

/* What was drawn, on glass. A window that died under us is dropped here; the
 * app sends another. */
static void swap(void)
{
	if (g_offscreen || !g_bound) return;
	glass_before_swap();
	if (eglSwapBuffers(g_dpy, g_es)) { glass_after_swap(); return; }
	logf_(DIATOM_LOG_WARN, "display: swap failed: 0x%x", eglGetError());
	pthread_mutex_lock(&g_win_mx);
	win_unbind();
	win_free();
	pthread_mutex_unlock(&g_win_mx);
}

static bool config_pick(void)
{
	static const EGLint want[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_NONE
	};
	EGLConfig c[128];
	EGLint n = 0, i;

	if (!eglChooseConfig(g_dpy, want, c, 128, &n) || n < 1) return false;
	g_cfg = c[0];
	/* No alpha: a surface with one can composite see-through. No depth: the
	 * cores bring their own. */
	for (i = 0; i < n; i++) {
		EGLint a = 0, d = 0, r = 0, s = 0;

		eglGetConfigAttrib(g_dpy, c[i], EGL_ALPHA_SIZE, &a);
		eglGetConfigAttrib(g_dpy, c[i], EGL_DEPTH_SIZE, &d);
		eglGetConfigAttrib(g_dpy, c[i], EGL_RED_SIZE, &r);
		eglGetConfigAttrib(g_dpy, c[i], EGL_SAMPLES, &s);
		if (a == 0 && d == 0 && r == 8 && s == 0) { g_cfg = c[i]; break; }
	}
	return true;
}

static bool egl_up(void)
{
	const char *off = getenv("DIATOM_OFFSCREEN");
	EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	int minor;

	if (off && sscanf(off, "%dx%d", &g_sw, &g_sh) == 2) {
		g_offscreen = 1;
		pb[1] = g_sw;
		pb[3] = g_sh;
	}
	g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, NULL, NULL) ||
	    !eglBindAPI(EGL_OPENGL_ES_API) || !config_pick()) return false;
	for (minor = 2; minor >= 0 && g_ctx == EGL_NO_CONTEXT; minor--) {
		const EGLint a[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE };

		g_ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, a);
	}
	if (g_ctx == EGL_NO_CONTEXT) return false;
	g_pb = eglCreatePbufferSurface(g_dpy, g_cfg, pb);
	if (g_pb == EGL_NO_SURFACE || !eglMakeCurrent(g_dpy, g_pb, g_pb, g_ctx)) return false;
	return gkdgl_init();
}

bool diatom_port_init(diatom_port_caps *out)
{
	if (!egl_up()) {
		logf_(DIATOM_LOG_ERROR, "display: no GLES 3 context: 0x%x", eglGetError());
		return false;
	}
	p_setFrameRate = (int32_t (*)(ANativeWindow *, float, int8_t))dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
	pthread_mutex_lock(&g_win_mx);
	if (!g_offscreen && g_new_w > 0) { g_sw = g_new_w; g_sh = g_new_h; }
	pthread_mutex_unlock(&g_win_mx);
	logf_(DIATOM_LOG_INFO, "display: %s, %s, surface %dx%d", (const char *)glGetString(GL_RENDERER),
	      (const char *)glGetString(GL_VERSION), g_sw, g_sh);
	android_audio_init();

	g_caps = out;
	out->surface_w           = g_sw;
	out->surface_h           = g_sh;
	out->audio_rate          = ANDROID_AUDIO_RATE;
	out->audio_buffer_frames = ANDROID_AUDIO_CAPACITY;
	out->present_blocks      = false;
	out->mic                 = true;
	out->split               = true;
	return true;
}

void diatom_port_shutdown(void)
{
	android_audio_pause();
	vs_run(false);
	pthread_mutex_lock(&g_win_mx);
	win_unbind();
	win_free();
	pthread_mutex_unlock(&g_win_mx);
	gkdgl_shutdown();
	eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(g_dpy, g_ctx);
	eglDestroySurface(g_dpy, g_pb);
	g_ctx = EGL_NO_CONTEXT;
	g_pb = EGL_NO_SURFACE;
}

/* The panel lock's state; see "pacing" below. */
static int      g_lock_k;                  /* refreshes per frame while locked, else 0 */
static double   g_due;                     /* ns: the refresh the last wait ended on */
static unsigned g_lk_frames, g_lk_miss, g_lk_off, g_lk_backoff = 600;
static unsigned g_n_locked, g_n_slip, g_n_free;
static double   g_delay;                   /* ns after the refresh a frame starts: phase_* below */
static double   g_ph_min, g_ph_typ;        /* least wait this window; the last window's */
static double   g_ph_slack;                /* the wait aimed at */
static double   g_ph_left;                 /* the least wait a frame was left out for, till it is short again */
static bool     g_glass;                   /* the log says what the panel showed */
static unsigned g_ph_n, g_ph_skip, g_ph_hold, g_ph_back, g_ph_strikes, g_ph_since, g_n_missed, g_n_drained;
static unsigned g_gl_n, g_gl_late, g_gl_prev, g_gl_leads, g_gl_end;   /* late pictures, see glass_note */
static bool     g_leave_out;               /* the next locked present is not made */
/* One frame of lead, for a core whose frames now and then take longer than a
 * refresh (N64 on the One35: 12-20 ms): see vsync_wait. */
static bool     g_ahead;
static bool     g_lost_much;               /* the lead alone lost pictures in this game, see lost_note */
static unsigned g_lost_n, g_lost_at, g_n_keep;
static double   g_win_t0;                  /* when this window of 120 began */
static double   g_pres_ns, g_pres_sum;     /* the last present's time; all of the locked ones' */
static unsigned g_pres_long;               /* presents over 5 ms: waiting for a free buffer */
static bool     g_no_lead;                 /* a file `diatom.nolead` in TMPDIR: to compare */
static double   g_woke;                    /* when the last wait ended: a frame's work counts from here */
static unsigned g_ahead_quiet, g_long_win, g_long_prev, g_n_ahead, g_work[5];

/* ---------- presenting ---------------------------------------------------- */

static diatom_rect g_last_dst;
static bool        g_last_linear;
static bool        g_split;
static diatom_rect g_split_top, g_split_bot;
static int         g_ov_w, g_ov_h;
static uint64_t    g_ov_until;
static void        draw_cursor(void);

bool diatom_port_shader_set(const diatom_shader_pass *p, int n, bool final_linear, char *err, size_t cap)
{
	return gkdgl_set_chain(p, n, final_linear, err, cap);
}

/* Sized by the caps, which it was made for: after a new window g_sw and g_sh are
 * ahead of them until main.c takes the resize, and a SETBEZEL may come between. */
void diatom_port_bezel(const uint32_t *xrgb) { gkdgl_bezel(xrgb, g_caps->surface_w, g_caps->surface_h); }

void diatom_port_overlay(const uint8_t *bgra, int w, int h, unsigned ms)
{
	gkdgl_overlay_set(NULL, 0, 0);
	g_ov_until = 0;
	if (!bgra || ms == 0 || w <= 0 || h <= 0) return;
	if (w > g_sw || h > g_sh) {
		diatom_port_log(DIATOM_LOG_WARN, "overlay larger than the window; ignored");
		return;
	}
	gkdgl_overlay_set(bgra, w, h);
	g_ov_w = w;
	g_ov_h = h;
	g_ov_until = diatom_port_now_us() + (uint64_t)ms * 1000ull;
}

bool diatom_port_ds_overlay(diatom_rect big, diatom_rect small, bool top_big)
{
	(void)big; (void)small; (void)top_big;
	return false;
}

void diatom_port_split(bool on, diatom_rect top, diatom_rect bot)
{
	g_split = on;
	g_split_top = top;
	g_split_bot = bot;
}

static void draw_frame(void)
{
	if (g_split) gkdgl_draw_split(g_sw, g_sh, g_split_top, g_split_bot, g_last_linear);
	else         gkdgl_draw(g_sw, g_sh, g_last_dst, g_last_linear);
}

void diatom_port_present(const void *src, int w, int h, size_t pitch,
                         diatom_pixfmt fmt, diatom_rect dst, diatom_filter filter)
{
	double t0 = (double)now_ns();

	if (!g_vs_run) vs_run(true);
	/* Uploaded with no window too: a repeat after it is back shows this. */
	if (src && src != DIATOM_HW_FRAME && w > 0 && h > 0) gkdgl_upload(src, w, h, pitch, fmt);
	g_last_dst = dst;
	g_last_linear = filter == DIATOM_FILTER_SHARP;
	if (!win_bind()) return;
	if (g_more && !g_more_done) win_more();
	win_keep(g_ahead && g_lock_k && g_lost_much);
	if (g_leave_out && g_lock_k) { g_leave_out = false; return; }
	draw_frame();
	draw_cursor();
	if (g_ov_until && diatom_port_now_us() < g_ov_until)
		gkdgl_overlay_draw(g_sw, g_sh, (diatom_rect){ (g_sw - g_ov_w) / 2, g_sh - g_ov_h - g_sh / 24, g_ov_w, g_ov_h });
	swap();
	g_pres_ns = (double)now_ns() - t0;
}

/* The window is let go at every pause and exit: from here the app may take it
 * without asking. KEEP leaves the last frame on it, for the launcher's menu to
 * cover; BLANK leaves black, so the next game does not begin on this one's. */
void diatom_port_present_stop(diatom_park park)
{
	android_audio_pause();
	vs_run(false);
	if (park == DIATOM_PARK_BLANK && win_bind() && !g_offscreen) {
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		swap();
	}
	pthread_mutex_lock(&g_win_mx);
	win_unbind();
	pthread_mutex_unlock(&g_win_mx);
}

bool diatom_port_grab(uint8_t **rgb, int *w_out, int *h_out)
{
	size_t i, n = (size_t)g_sw * (size_t)g_sh;
	uint8_t *px;

	if (!win_bind() || !(px = malloc(n * 4))) return false;
	draw_frame();                     /* a swap leaves the back buffer undefined */
	if (!gkdgl_read(g_sw, g_sh, px)) { free(px); return false; }
	for (i = 0; i < n; i++) {
		px[i * 3 + 0] = px[i * 4 + 0];
		px[i * 3 + 1] = px[i * 4 + 1];
		px[i * 3 + 2] = px[i * 4 + 2];
	}
	*rgb = px; *w_out = g_sw; *h_out = g_sh;
	return true;
}

/* ---- HW render: an FBO in the context above, which no window change touches */
static unsigned g_hw_fbo;
static bool     g_hw_on;

bool      diatom_port_hw_supported(void) { return g_ctx != EGL_NO_CONTEXT; }
void     *diatom_port_hw_proc(const char *name) { return (void *)eglGetProcAddress(name); }
uintptr_t diatom_port_hw_fbo(void) { return g_hw_fbo; }

void diatom_port_hw_down(void)
{
	if (!g_hw_on) return;
	gkdgl_hw_down();
	g_hw_fbo = 0;
	g_hw_on = false;
}

bool diatom_port_hw_up(int w, int h, bool depth, bool stencil)
{
	if (g_hw_on) diatom_port_hw_down();
	g_hw_on = gkdgl_hw_up(w, h, depth, stencil, &g_hw_fbo);
	logf_(g_hw_on ? DIATOM_LOG_INFO : DIATOM_LOG_WARN, "hw: GLES FBO %dx%d%s%s, %s", w, h,
	      depth ? " depth" : "", stencil ? " stencil" : "", g_hw_on ? "complete" : "INCOMPLETE");
	return g_hw_on;
}

void diatom_port_hw_frame(int w, int h, bool bottom_left)
{
	if (g_hw_on) gkdgl_from_fbo(g_hw_fbo, w, h, bottom_left);
}

bool diatom_port_hw_read(uint8_t *rgba, int w, int h) { return g_hw_on && gkdgl_read_frame(w, h, rgba); }

bool diatom_android_hw_black(int w, int h) { return g_hw_on && gkdgl_frame_black(w, h); }

/* ---------- pacing -------------------------------------------------------- */

/* The loop keeps the panel's clock when the core's rate is within this of a
 * whole fraction of it: every frame is then up for the same number of
 * refreshes. The resampler makes up the difference and can reach 1.5 %. */
#define LOCK_REACH 0.012

/* The lead begins, at one refresh a frame only: at two a queued picture is shown
 * at the next refresh, not at the one it is due on, so nothing is kept in reserve. */
static void lead_on(void)
{
	if (g_lock_k != 1) return;
	g_ahead = g_more = true;
	g_ahead_quiet = 0;
	g_delay = 0;
	g_ph_n = 0;
	g_ph_skip = 30;
	g_ph_left = 0;
}

static void lead_off(void)
{
	g_ahead = false;
	g_gl_end = g_n_locked;
	g_long_prev = g_ph_n = 0;
	g_ph_skip = 30;
	g_ph_left = 0;
}

static void vs_get(double *period, double *ref)
{
	pthread_mutex_lock(&g_vs_mx);
	*period = g_vs_n >= 8 ? g_vs_period : 0;
	*ref = g_vs_ref;
	pthread_mutex_unlock(&g_vs_mx);
}

bool diatom_port_vsync_lock(bool want)
{
	static int off = -1;
	double p, ref, k;

	if (off < 0) { const char *e = getenv("DIATOM_VSYNC"); off = e && *e == '0'; }
	if (g_lk_off) { g_lk_off--; want = false; }
	g_lock_k = 0;
	if (want && !off && g_bound && g_fps > 0) {
		vs_get(&p, &ref);
		if (p > 0) {
			k = round(1e9 / p / g_fps);
			if (k >= 1 && fabs(1e9 / p / (k * g_fps) - 1) <= LOCK_REACH) g_lock_k = (int)k;
		}
	}
	if (g_lock_k > 1 && g_ahead) { lead_off(); g_gl_leads = 0; }   /* the panel went to another rate */
	if (!g_lock_k) { g_due = 0; g_lk_frames = g_lk_miss = 0; g_n_free++; }
	return g_lock_k > 0;
}

double diatom_port_panel_hz(void)
{
	double p, ref;

	if (!g_lock_k) return 0;
	vs_get(&p, &ref);
	return p > 0 ? 1e9 / p / g_lock_k : 0;
}

/* A frame's work, from the last wait's end to this one's start; its present
 * apart, which waits when every buffer is on its way to the glass. Two windows of
 * 120 frames running with 2 or more over a refresh long: the loop goes one frame
 * ahead, which puts one more buffer in the queue, and a long frame eats into
 * that instead of repeating a picture. It costs a refresh of latency, so only
 * such games get it, and 30 s without a long frame end it. A window so bad that
 * the lock would stand down gives the lead at once (vsync_wait). */
static void work_note(double work, double present, double period)
{
	bool lng = work + present > period;

	g_work[work < 0.7 * period ? 0 : work <= period ? 1 : work <= 1.2 * period ? 2 : work <= 1.5 * period ? 3 : 4]++;
	if (lng) { g_long_win++; g_ahead_quiet = 0; }
	else if (work + present < 0.9 * period) g_ahead_quiet++;
	if (g_ahead) {
		g_n_ahead++;
		g_n_keep += g_keep;
		if (g_ahead_quiet > 1800 && g_gl_leads < 2) lead_off();
	} else if (!g_no_lead && g_long_win >= 2 && g_long_prev >= 2) lead_on();
}

/* Sleep to the refresh this frame is due on, k after the last one's; with a
 * frame of lead, to one frame before that. Late, the
 * clock starts again at the refresh just gone, which main.c sees and repays with
 * a second core run. A lock that slips more than 1 frame in 12 is worse than no
 * lock: it stands down for 10 s, then twice that. */
void diatom_port_vsync_wait(void)
{
	double p, ref, now, due;

	if (!g_lock_k) return;
	vs_get(&p, &ref);
	if (p <= 0) return;
	ref += g_delay;
	now = (double)now_ns();
	if (g_due != 0) work_note(now - g_woke - g_pres_ns, g_pres_ns, g_lock_k * p);
	g_pres_sum += g_pres_ns;
	if (g_pres_ns > 5e6) g_pres_long++;
	g_pres_ns = 0;
	if (g_due == 0 && g_ph_skip < 30) g_ph_skip = 30;   /* the lock begins: a start, a resume, after fast-forward */
	due = g_due + g_lock_k * p;
	due = ref + round((due - ref) / p) * p;     /* onto the panel's grid */
	if (g_due == 0 || due > now + ((g_ahead ? 2 : 1) * g_lock_k + 1) * p) due = ref + ceil((now - ref) / p) * p + (g_ahead ? g_lock_k * p : 0);
	if (due <= now) {
		g_n_slip++;
		g_lk_miss++;
		if (g_glass) printf("diatom: slip at frame %u: %.1f ms late\n", g_n_locked, (now - due) / 1e6);
		due = ref + floor((now - ref) / p) * p;
	} else {
		double to = due - (g_ahead ? g_lock_k * p : 0);
		struct timespec t = { (time_t)(to / 1e9), (long)fmod(to, 1e9) };

		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR) { }
	}
	g_due = due;
	g_woke = (double)now_ns();
	g_n_locked++;
	if (g_lk_frames == 0) g_win_t0 = now;
	if (++g_lk_frames >= 120) {
		if (g_lk_miss > 10 && !g_ahead && !g_no_lead && g_lock_k == 1) {
			/* Before giving the lock up, the lead: it takes hold at the next
			 * wait, which then does not sleep. */
			lead_on();
		} else if (g_ahead ? now - g_win_t0 > 1.03 * 120 * g_lock_k * p : g_lk_miss > 10) {
			/* With the lead a late frame is often covered: then only a game
			 * that is slow on average is better off unlocked. */
			g_lk_off = g_lk_backoff;
			if (g_lk_backoff < 18000) g_lk_backoff *= 2;
		} else g_lk_backoff = 600;
		g_lk_frames = g_lk_miss = 0;
		g_long_prev = g_long_win;
		g_long_win = 0;
	}
}

/* ---- when frames reach the glass ----
 *
 * EGL says, a few frames later, when SurfaceFlinger latched each one and when
 * it was shown. Two uses:
 *
 * Latency. SurfaceFlinger latches at a fixed point of each refresh and wants
 * the buffer well before the refresh that shows it (28.6 ms on the One35). A
 * frame begun right at the refresh may be done just after one such point and
 * lie waiting for the next. So the locked loop begins each frame g_delay after
 * the refresh, moved until the frame that waits least waits g_ph_slack. One
 * that misses its point makes that margin 2 ms wider for this game and nothing
 * moves the start later again for 10 s, then 20 s. A game that keeps missing
 * (N64, a PlayStation disc loading) starts at the refresh until a minute has
 * gone without a miss.
 *
 * A miss has a second cost. The late buffer is shown one refresh later, and so
 * is every one after it: the queue stays one deeper, a whole refresh of latency
 * nobody sees going. A wait of more than a refresh says so, and one frame not
 * presented takes it back.
 *
 * Counting. With a file `diatom.glass` in TMPDIR as a game starts, the summary
 * says how many frames were shown and for how long. */
#define PHASE_SLACK 6.0e6      /* 4 was missed about once in 1000 frames on both handhelds */
#define PHASE_SLACK_MAX 10.0e6
#define PHASE_STEP  3.0e6
#define PHASE_WIN   30
#define PHASE_GIVE_UP 3
static EGLBoolean (*p_nextFrameId)(EGLDisplay, EGLSurface, EGLuint64KHR *);
static EGLBoolean (*p_timestamps)(EGLDisplay, EGLSurface, EGLuint64KHR, EGLint, const EGLint *, EGLnsecsANDROID *);
#define GLASS_Q 32
static struct { EGLuint64KHR id; uint64_t polled, swapped; bool locked; } g_gq[GLASS_Q];
static bool     g_ts;
static uint64_t g_polled_ns;
static int64_t  g_g_last;
static unsigned g_g_shown, g_g_lost, g_g_up[6];
static double   g_g_poll_ms, g_g_swap_ms;

static void glass_begin(void)
{
	const char *ext = eglQueryString(g_dpy, EGL_EXTENSIONS), *off = getenv("DIATOM_PHASE");
	char path[512];

	snprintf(path, sizeof path, "%s/diatom.glass", getenv("TMPDIR") ? getenv("TMPDIR") : "/data/local/tmp");
	p_nextFrameId = (EGLBoolean (*)(EGLDisplay, EGLSurface, EGLuint64KHR *))eglGetProcAddress("eglGetNextFrameIdANDROID");
	p_timestamps  = (EGLBoolean (*)(EGLDisplay, EGLSurface, EGLuint64KHR, EGLint, const EGLint *, EGLnsecsANDROID *))
	                eglGetProcAddress("eglGetFrameTimestampsANDROID");
	g_ts = ext && strstr(ext, "EGL_ANDROID_get_frame_timestamps") && p_nextFrameId && p_timestamps && !(off && *off == '0');
	g_glass = g_ts && access(path, F_OK) == 0;
	snprintf(path, sizeof path, "%s/diatom.nolead", getenv("TMPDIR") ? getenv("TMPDIR") : "/data/local/tmp");
	g_no_lead = access(path, F_OK) == 0;
	g_gq_w = g_gq_r = 0;
	g_g_last = 0;
	g_g_shown = g_g_lost = 0;
	g_g_poll_ms = g_g_swap_ms = 0;
	memset(g_g_up, 0, sizeof g_g_up);
	g_delay = 0;
	g_ph_typ = 0;
	g_ph_slack = PHASE_SLACK;
	g_ph_left = 0;
	g_ph_n = g_n_missed = g_n_drained = g_ph_strikes = g_ph_since = 0;
	g_leave_out = g_ahead = g_more = g_lost_much = false;
	g_lost_n = g_lost_at = g_n_keep = 0;
	g_gl_n = g_gl_late = g_gl_prev = g_gl_leads = 0;
	g_ahead_quiet = g_long_win = g_long_prev = g_n_ahead = 0;
	memset(g_work, 0, sizeof g_work);
	g_pres_ns = g_pres_sum = 0;
	g_pres_long = 0;
	g_ph_skip = 60;                    /* a game's first second proves nothing */
	g_ph_hold = 0;
	g_ph_back = 600;
}

/* The start moved by `ns`, around the refresh: 1 ms before one is most of a
 * period after the last. */
static void phase_move(double ns, double p)
{
	g_delay = fmod(g_delay + ns + p, p);
	g_ph_n = 0;
	g_ph_typ = 0;
	g_ph_skip = 8;                     /* frames already on their way say the old phase */
}

/* One locked frame's wait between its swap and its latch; < 0: never shown. */
static void phase_note(double wait, double p)
{
	const char *what = NULL;

	if (g_ph_skip) { g_ph_skip--; return; }
	if (g_ahead) {
		/* One frame of the wait is meant. At swap interval 0 a frame that comes while another still waits replaces
		 * it: after each late one the next pair cost a picture and the lead with it (Ocarina on the Vita, 3 a second). So
		 * once some are lost the window shows every frame (lost_note). One that came late then leaves the queue a
		 * frame deeper: taken back once a second has gone without a short wait. */
		g_ph_typ = 0;
		if (wait < 0) return;
		if (!g_ph_n++ || wait < g_ph_min) g_ph_min = wait;
		if (g_ph_n < 60) return;
		g_ph_n = 0;
		if (g_ph_min <= ((g_lock_k ? g_lock_k : 1) + 1) * p + 0.5e6) g_ph_left = 0;
		else if (!(g_ph_left > 0 && fabs(g_ph_min - g_ph_left) < 0.5 * p)) {
			g_ph_left = g_ph_min;
			g_leave_out = true;
			g_n_drained++;
			g_ph_skip = 8;
		}
		return;
	}
	if (g_ph_hold) g_ph_hold--;
	if (++g_ph_since > 3600) g_ph_strikes = 0;
	if (wait < 0 || (g_ph_typ > 0 && wait > g_ph_typ + 0.6 * p)) {
		g_n_missed++;
		g_ph_strikes++;
		g_ph_since = 0;
		if (g_glass)
			printf("diatom: latch missed at frame %u: waited %.1f ms, usually %.1f; start was %.1f, margin %.0f ms\n",
			       g_n_locked, wait / 1e6, g_ph_typ / 1e6, g_delay / 1e6, g_ph_slack / 1e6);
		g_ph_slack = fmin(g_ph_slack + 2.0e6, PHASE_SLACK_MAX);
		g_ph_hold = g_ph_back;
		if (g_ph_back < 18000) g_ph_back *= 2;
		phase_move(g_ph_strikes >= PHASE_GIVE_UP ? -g_delay : -PHASE_STEP, p);
		return;
	}
	if (!g_ph_n++ || wait < g_ph_min) g_ph_min = wait;
	if (g_ph_n < PHASE_WIN) return;
	g_ph_n = 0;
	g_ph_typ = g_ph_min;
	if (g_ph_min <= p + 0.5e6) g_ph_left = 0;
	/* Over a refresh: the queue is one frame too deep, and leaving one out makes it short. Or the frame is ready just
	 * after a latch and waits for the next: then leaving one out changed nothing, and starting later is the cure
	 * (Game Boy games on the One35 left one out every 0.65 s). */
	if (g_ph_min > p + 0.5e6 && !(g_ph_left > 0 && fabs(g_ph_min - g_ph_left) < 0.5 * p)) {
		what = "one frame left out";
		g_ph_left = g_ph_min;
		g_leave_out = true;
		g_n_drained++;
		g_ph_typ = 0;
		g_ph_skip = 8;
	} else if (!g_ph_hold && g_ph_strikes < PHASE_GIVE_UP && g_ph_min > g_ph_slack + 1.0e6) {
		what = "start later";
		if (g_ph_left > 0) g_ph_left -= fmin(g_ph_min - g_ph_slack, PHASE_STEP);   /* the same wait, less this */
		phase_move(fmin(g_ph_min - g_ph_slack, PHASE_STEP), p);
	}
	if (what && g_glass)
		printf("diatom: phase at frame %u: least wait %.1f ms, %s (%.1f)\n", g_n_locked, g_ph_min / 1e6, what, g_delay / 1e6);
}

/* A picture was never shown (EGL then knows no times for it). 12 within 20 s of
 * the lead, and the window shows every frame for the rest of this game's leads:
 * swap interval 1. Ocarina on the Vita loses 60 in that time and gains by it; on
 * the One35 it loses 5, and paid 1 ms for nothing. Without frame timestamps nothing comes here, and it stays 0:
 * nobody would see the queue get deeper. */
static void lost_note(void)
{
	if (!g_ahead || g_ph_skip || g_g_lost > g_g_shown) return;
	if (g_n_locked - g_lost_at > 1200) { g_lost_at = g_n_locked; g_lost_n = 0; }
	if (++g_lost_n >= 12) g_lost_much = true;
}

/* A locked picture was `n` refreshes on the glass. Two windows of 300 running
 * with 3 or more up too long give the lead as well: work_note sees the CPU only,
 * and in Ocarina on the Vita it is the GPU that is late (110 to 170 pictures a
 * minute held, 13 with the lead on throughout). It ends the same way, but wanted again
 * within a minute it stays, for work_note cannot see that it is still needed. */
static void glass_note(int n)
{
	if (g_ahead || g_no_lead || g_lock_k != 1) { g_gl_n = g_gl_late = g_gl_prev = 0; return; }
	if (n > g_lock_k) g_gl_late++;
	if (++g_gl_n < 300) return;
	if (g_gl_late >= 3 && g_gl_prev >= 3) {
		g_gl_leads = g_gl_leads && g_n_locked - g_gl_end < 3600 ? 2 : 1;
		lead_on();
	}
	g_gl_prev = g_gl_late;
	g_gl_n = g_gl_late = 0;
}

static void glass_before_swap(void)
{
	static EGLSurface on;

	if (!g_ts) return;
	if (on != g_es || g_gq_w == 0) {
		on = g_es;
		eglSurfaceAttrib(g_dpy, g_es, EGL_TIMESTAMPS_ANDROID, EGL_TRUE);
		g_gq_w = g_gq_r = 0;
		g_g_last = 0;
	}
	if (!p_nextFrameId(g_dpy, g_es, &g_gq[g_gq_w % GLASS_Q].id)) return;
	g_gq[g_gq_w % GLASS_Q].polled = g_polled_ns;
	g_gq[g_gq_w % GLASS_Q].swapped = now_ns();
	g_gq[g_gq_w % GLASS_Q].locked = g_lock_k > 0;
	g_gq_w++;
}

static void glass_after_swap(void)
{
	static const EGLint name[] = { EGL_COMPOSITION_LATCH_TIME_ANDROID, EGL_DISPLAY_PRESENT_TIME_ANDROID };
	double p, ref;

	if (!g_ts) return;
	vs_get(&p, &ref);
	while (g_gq_w - g_gq_r > 6) {
		EGLnsecsANDROID t[2] = { 0, 0 };
		unsigned i = g_gq_r % GLASS_Q;
		EGLBoolean ok = p_timestamps(g_dpy, g_es, g_gq[i].id, 2, name, t);

		if (ok && (t[0] == EGL_TIMESTAMP_PENDING_ANDROID || t[1] == EGL_TIMESTAMP_PENDING_ANDROID) &&
		    g_gq_w - g_gq_r < GLASS_Q - 2) break;
		g_gq_r++;
		if (g_gq[i].locked && p > 0 && ok)
			phase_note(t[0] > 0 && t[1] > 0 ? (double)(t[0] - (int64_t)g_gq[i].swapped) : -1, p);
		if (!ok || t[1] <= 0) { g_g_lost++; if (g_gq[i].locked) lost_note(); continue; }
		g_g_shown++;
		g_g_poll_ms += (double)(t[1] - (int64_t)g_gq[i].polled) / 1e6;
		g_g_swap_ms += (double)(t[1] - (int64_t)g_gq[i].swapped) / 1e6;
		if (g_g_last && p > 0) {
			int n = (int)round((double)(t[1] - g_g_last) / p);

			g_g_up[n < 0 ? 0 : n > 5 ? 5 : n]++;
			if (g_gq[i].locked && g_lock_k) glass_note(n);
		}
		g_g_last = t[1];
	}
}

/* Once as a game starts, and with 0 as it ends. */
void diatom_port_content_fps(double fps)
{
	if (fps > 0) {
		g_n_locked = g_n_slip = g_n_free = 0;
		g_lk_off = g_lk_frames = g_lk_miss = 0;
		g_lk_backoff = 600;
		glass_begin();
		android_audio_game_begin(g_glass);
	} else if (g_fps > 0) {
		double p, ref;

		vs_get(&p, &ref);
		printf("diatom: panel %.3f Hz: %u frame(s) locked, %u slipped, %u free; start %.1f ms after the refresh, "
		       "%u latch(es) missed, %u left out\n", p > 0 ? 1e9 / p : 0.0, g_n_locked, g_n_slip, g_n_free,
		       g_delay / 1e6, g_n_missed, g_n_drained);
		printf("diatom: work under 70%%/to 100%%/to 120%%/to 150%%/over of a refresh: %u/%u/%u/%u/%u; %u frame(s) with one of lead; "
		       "present avg %.1f ms, %u over 5; %u with every picture shown\n",
		       g_work[0], g_work[1], g_work[2], g_work[3], g_work[4], g_n_ahead, g_n_locked ? g_pres_sum / g_n_locked / 1e6 : 0.0, g_pres_long, g_n_keep);
		if (g_glass && g_g_shown)
			printf("diatom: glass: %u shown, %u never shown, up for 0/1/2/3/4/5+ refreshes %u/%u/%u/%u/%u/%u, "
			       "poll to glass %.1f ms, swap to glass %.1f ms\n", g_g_shown, g_g_lost,
			       g_g_up[0], g_g_up[1], g_g_up[2], g_g_up[3], g_g_up[4], g_g_up[5],
			       g_g_poll_ms / g_g_shown, g_g_swap_ms / g_g_shown);
		android_audio_game_end();
	}
	g_fps = fps > 0 ? fps : 0;
	pthread_mutex_lock(&g_win_mx);
	win_rate();
	pthread_mutex_unlock(&g_win_mx);
}

/* ---------- input --------------------------------------------------------- */

static char              g_shm_path[512];
static struct pd_input  *g_page;
static uint32_t          g_buttons;
static int16_t           g_ax[4];          /* lx ly rx ry */
static bool              g_touch, g_touch_core, g_stylus;
static float             g_tx, g_ty;       /* the finger, surface px */
static bool              g_ds;             /* a DS picture that is no split, and its bottom screen */
static diatom_rect       g_ds_bot, g_ds_cover;

#define STICK_ON 16384                         /* half travel, as on the other ports */

/* Start held, then Select: Menu, for a pad without a key for it. Both are
 * hidden from the game until both are up. Start alone therefore waits START_HOLD
 * for the Select that may follow, or the game would see it first (a dialog moved
 * on, a pause); let go sooner, it is a press of START_TAP then. With Select or
 * Menu already down it is no chord and does not wait. */
#define START_HOLD 150000
#define START_TAP   50000
static uint32_t menu_chord(uint32_t b)
{
	const uint32_t st = DIATOM_BIT(DIATOM_BTN_START), se = DIATOM_BIT(DIATOM_BTN_SELECT);
	static uint32_t was;
	static bool chord, wait;
	static uint64_t since, tap;            /* Start went down; the late press ends */
	uint64_t now = diatom_port_now_us();
	uint32_t down = b & ~was;

	if ((was & st) && !(was & se) && (b & st) && (b & se)) chord = true;
	if (!(b & (st | se))) chord = false;
	if ((down & st) && !(b & (se | DIATOM_BIT(DIATOM_BTN_MENU)))) { wait = true; since = now; }
	was = b;
	if (chord) {
		wait = false;
		tap = 0;
		return (b & ~(st | se)) | (b & se ? DIATOM_BIT(DIATOM_BTN_MENU) : 0);
	}
	if (wait && !(b & st)) { wait = false; tap = now + START_TAP; }
	if (wait && now - since >= START_HOLD) wait = false;
	if (wait) return b & ~st;
	return now < tap ? b | st : b;
}

/* The stylus without a finger, as on the GKD (port/gkd.c, TortOS plorpos-46o.4):
 * in a DS layout a stick moves a cross over the bottom screen and the stylus
 * hotkey presses it. The right one: the left stays the game's d-pad. */
#define CURSOR_DEAD    2900
#define CURSOR_CROSS_S 0.8f
#define CURSOR_HIDE_S  2.0f
static float    g_cx = -1, g_cy, g_cur_idle = CURSOR_HIDE_S;
static uint64_t g_cur_us;

void diatom_port_stylus(bool down) { g_stylus = down; }

static float stick_speed(int v)
{
	float n = (float)(abs(v) - CURSOR_DEAD) / (32767 - CURSOR_DEAD);

	if (n <= 0) return 0;
	if (n > 1) n = 1;
	return v < 0 ? -n * n : n * n;
}

static void cursor_tick(void)
{
	const diatom_rect b = g_split_bot;
	uint64_t now = diatom_port_now_us();
	float dt = g_cur_us ? (now - g_cur_us) / 1e6f : 0, v;

	g_cur_us = now;
	if (!g_split || b.w <= 0 || b.h <= 0) { g_cx = -1; return; }
	if (g_cx < b.x || g_cx > b.x + b.w - 1 || g_cy < b.y || g_cy > b.y + b.h - 1) {
		g_cx = b.x + b.w / 2.0f;
		g_cy = b.y + b.h / 2.0f;
	}
	if (dt > 0.05f) dt = 0.05f;
	g_cur_idle = stick_speed(g_ax[2]) || stick_speed(g_ax[3]) || g_stylus ? 0 : g_cur_idle + dt;
	if (g_touch) g_cur_idle = CURSOR_HIDE_S;
	v = b.w / CURSOR_CROSS_S;
	g_cx = fminf(fmaxf(g_cx + stick_speed(g_ax[2]) * v * dt, b.x), b.x + b.w - 1);
	g_cy = fminf(fmaxf(g_cy + stick_speed(g_ax[3]) * v * dt, b.y), b.y + b.h - 1);
}

static void draw_cursor(void)
{
	int arm = g_split_bot.w / 36, th = arm / 4 + 1, cx = (int)g_cx, cy = (int)g_cy, e = 2;
	uint8_t c = g_stylus ? 0 : 255;

	if (!g_split || g_cx < 0 || arm < 4 || g_cur_idle >= CURSOR_HIDE_S) return;
	gkdgl_fill(g_sw, g_sh, (diatom_rect){ cx - arm - e, cy - th / 2 - e, 2 * arm + 2 * e, th + 2 * e }, 0, 0, 0, 200);
	gkdgl_fill(g_sw, g_sh, (diatom_rect){ cx - th / 2 - e, cy - arm - e, th + 2 * e, 2 * arm + 2 * e }, 0, 0, 0, 200);
	gkdgl_fill(g_sw, g_sh, (diatom_rect){ cx - arm, cy - th / 2, 2 * arm, th }, 255, 255, c, 255);
	gkdgl_fill(g_sw, g_sh, (diatom_rect){ cx - th / 2, cy - arm, th, 2 * arm }, 255, 255, c, 255);
}

void diatom_port_input_poll(void)
{
	static bool focus;
	static uint32_t stale;
	uint32_t b = 0, p = 0;

	g_polled_ns = now_ns();
	if (!g_page && g_shm_path[0]) g_page = pd_input_open(g_shm_path, false);
	memset(g_ax, 0, sizeof g_ax);
	if (!g_page || g_page->magic != PD_INPUT_MAGIC || !atomic_load(&g_page->focus)) focus = false;
	else {
		b = atomic_load(&g_page->buttons);
		/* The pad comes over from the launcher: what was pressed there, and
		 * what is still down from it, is not the game's. main.c does the same
		 * at a start and a resume, but focus may follow a few frames later. */
		if (!focus) { atomic_store(&g_page->pressed, 0); stale = b; focus = true; }
		b |= atomic_exchange(&g_page->pressed, 0);
		stale &= b;
		b &= ~stale;
		g_ax[0] = atomic_load(&g_page->lx);
		g_ax[1] = atomic_load(&g_page->ly);
		g_ax[2] = atomic_load(&g_page->rx);
		g_ax[3] = atomic_load(&g_page->ry);
		p = atomic_load(&g_page->pointer);
	}
	g_touch = p >> 31;
	if (g_touch) {
		g_tx = (float)(p >> 16 & 0x7fff) / 0x7fff * g_sw;
		g_ty = (float)(p & 0x7fff) / 0x7fff * g_sh;
	}
	cursor_tick();

	b = menu_chord(b);
	if (g_ax[1] <= -STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_SUP);
	if (g_ax[1] >=  STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_SDOWN);
	if (g_ax[0] <= -STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_SLEFT);
	if (g_ax[0] >=  STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_SRIGHT);
	if (!g_split) {                   /* a DS's right stick is the cursor's */
		if (g_ax[3] <= -STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_RSUP);
		if (g_ax[3] >=  STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_RSDOWN);
		if (g_ax[2] <= -STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_RSLEFT);
		if (g_ax[2] >=  STICK_ON) b |= DIATOM_BIT(DIATOM_BTN_RSRIGHT);
	}
	g_buttons = b;
}

uint32_t diatom_port_input_state(void)   { return g_buttons; }
bool     diatom_port_take_switcher(void) { return false; }   /* main.c times the hold */

bool diatom_port_sticks(int16_t *lx, int16_t *ly, int16_t *rx, int16_t *ry)
{
	*lx = g_ax[0]; *ly = g_ax[1]; *rx = g_ax[2]; *ry = g_ax[3];
	return true;
}

bool diatom_port_finger(void) { return g_touch; }
static bool g_pokedaisy;   /* one of its cores, the DS one too */
void diatom_port_core_name(const char *name) { g_pokedaisy = name && !strncmp(name, "PokeDaisy", 9); }
void diatom_port_touch_core(bool on) { g_touch_core = on; }

/* PokeDaisy's are second copies of arqGBA and DSperate, whose recompilers each take
 * the process's fault handler: PokeDaisy DS and then DSperate passed a fault
 * back and forth for ever. The next game gets a new process, as after a GPU core. */
bool diatom_android_fresh_after(void) { return g_pokedaisy; }

void diatom_port_ds_touch(bool ds, diatom_rect bottom, diatom_rect cover)
{
	g_ds = ds;
	g_ds_bot = bottom;
	g_ds_cover = cover;
}

/* The finger over the DS's bottom screen, else the cross of a split; over the
 * whole picture for a core that wants that (PokeDaisy, native PICO-8). */
bool diatom_port_pointer(int16_t *x, int16_t *y)
{
	const diatom_rect none = { 0, 0, 0, 0 }, t = g_split_top, b = g_split_bot;
	const finger f = { .down = true, .px = g_touch ? g_tx : g_cx, .py = g_touch ? g_ty : g_cy };

	/* The small screen drawn over the big one's corner is not the big one. */
	if (g_split) return finger_over(&f, b, true, g_touch && t.w < b.w ? t : none, x, y) && (g_touch || g_stylus);
	if (!g_touch) return false;
	if (g_ds) return finger_over(&f, g_ds_bot, true, g_ds_cover, x, y);
	return g_touch_core && finger_over(&f, g_last_dst, false, none, x, y);
}

/* ---------- the app's side (pd_diatom.h) ---------------------------------- */

static pd_diatom_config  g_conf;
static _Atomic bool      g_started, g_background, g_unfocused;
static _Atomic int       g_wake = -1;

bool diatom_port_has_rumble(void) { return g_conf.cb.rumble != NULL; }

void diatom_port_rumble(uint16_t strength)
{
	static uint16_t was;

	if (!g_conf.cb.rumble || strength == was) return;
	was = strength;
	g_conf.cb.rumble(g_conf.cb.user, strength);
}

/* Asked at every turn of the frame loop: the place to give up a window the
 * app wants back even when nothing is presented. */
bool diatom_port_should_quit(void)
{
	if (g_drop) {
		pthread_mutex_lock(&g_win_mx);
		if (g_drop) { win_unbind(); win_free(); }
		pthread_mutex_unlock(&g_win_mx);
	}
	return false;
}

void diatom_android_wake_fd(int fd) { atomic_store(&g_wake, fd); }
bool diatom_android_take_background(void) { return atomic_exchange(&g_background, false); }

bool diatom_android_unfocused(void) { return atomic_load(&g_unfocused); }

bool diatom_android_take_resize(void)
{
	bool v = g_resized;

	if (v && g_caps) { g_caps->surface_w = g_sw; g_caps->surface_h = g_sh; }
	g_resized = false;
	return v;
}

void pd_diatom_surface_set(ANativeWindow *win, int w, int h)
{
	if (!win) { pd_diatom_surface_clear(); return; }
	pthread_mutex_lock(&g_win_mx);
	/* Always taken as new: the same window at another size needs its EGL
	 * surface made again as much as another window does. */
	ANativeWindow_acquire(win);
	if (g_next) ANativeWindow_release(g_next);
	g_next = win;
	g_new_w = w;
	g_new_h = h;
	pthread_mutex_unlock(&g_win_mx);
}

void pd_diatom_surface_clear(void)
{
	struct timespec t;

	pthread_mutex_lock(&g_win_mx);
	if (g_next) { ANativeWindow_release(g_next); g_next = NULL; }
	if (g_bound) {
		g_drop = true;
		win_unblock();
		clock_gettime(CLOCK_REALTIME, &t);
		t.tv_sec++;
		while (g_drop && g_bound)
			if (pthread_cond_timedwait(&g_win_cv, &g_win_mx, &t) != 0) break;
	}
	/* Paused or between games: current nowhere, so it goes here and now. */
	if (!g_bound) win_free();
	pthread_mutex_unlock(&g_win_mx);
}

static void wake(void)
{
	int fd = atomic_load(&g_wake);

	if (fd >= 0) {
		ssize_t rc = write(fd, "", 1);
		(void)rc;
	}
}

void pd_diatom_focus(bool focus)
{
	atomic_store(&g_unfocused, !focus);
	if (!focus) wake();      /* a game paused in the menu waits in poll */
}

void pd_diatom_background(bool background)
{
	/* First: the loop, let out of a swap, must read it before its next one. The window's queue is still full
	 * then, and at interval 0 that swap would fail, which gives the window up. */
	atomic_store(&g_background, background);
	pthread_mutex_lock(&g_win_mx);
	g_away = background;
	if (background) win_unblock();
	pthread_mutex_unlock(&g_win_mx);
	if (background) wake();
}

/* Diatom's thread on the faster CPUs: all but the slowest kind. A light core
 * idles most of each frame, so the scheduler parks it on a small CPU at a low
 * clock and the odd heavier frame is late. Threads a core makes inherit it. A
 * file `diatom.nopin` in TMPDIR leaves it out, to compare. */
static void fast_cpus(void)
{
	long f[32] = { 0 }, lo = 0, hi = 0;
	char path[512];
	cpu_set_t set;
	int i, n = 0;

	snprintf(path, sizeof path, "%s/diatom.nopin", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
	if (access(path, F_OK) == 0) return;
	CPU_ZERO(&set);
	for (i = 0; i < 32; i++) {
		FILE *c;

		snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
		if (!(c = fopen(path, "r"))) continue;
		if (fscanf(c, "%ld", &f[i]) != 1) f[i] = 0;
		fclose(c);
		if (f[i] && (!lo || f[i] < lo)) lo = f[i];
		if (f[i] > hi) hi = f[i];
	}
	if (hi == lo) return;
	for (i = 0; i < 32; i++) if (f[i] > lo) { CPU_SET(i, &set); n++; }
	if (sched_setaffinity(0, sizeof set, &set) == 0)
		logf_(DIATOM_LOG_INFO, "cpu: on the %d faster of the CPUs", n);
}

static void *run_main(void *arg)
{
	int rc;

	(void)arg;
	pthread_setname_np(pthread_self(), "diatom");
	setpriority(PRIO_PROCESS, (id_t)gettid(), -8);   /* as Android's display threads */
	fast_cpus();
	rc = diatom_main(g_conf.argc, (char **)(uintptr_t)g_conf.argv);
	logf_(DIATOM_LOG_INFO, "main returned %d", rc);
	fflush(stdout);
	if (g_conf.cb.ended) g_conf.cb.ended(g_conf.cb.user, rc != 0);
	return NULL;
}

bool pd_diatom_start(const pd_diatom_config *cfg)
{
	pthread_attr_t at;
	pthread_t t;
	char **argv;
	bool ok;
	int i;

	if (atomic_exchange(&g_started, true)) return false;
	g_conf = *cfg;
	argv = calloc((size_t)cfg->argc + 1, sizeof *argv);
	if (!argv) return false;
	for (i = 0; i < cfg->argc; i++) argv[i] = strdup(cfg->argv[i]);
	g_conf.argv = (const char *const *)argv;
	if (cfg->input_shm) snprintf(g_shm_path, sizeof g_shm_path, "%s", cfg->input_shm);
	if (cfg->tmp) {
		/* ROMs an earlier process unpacked there (src/core.c) go. */
		DIR *d = opendir(cfg->tmp);
		struct dirent *e;

		setenv("TMPDIR", cfg->tmp, 1);
		while (d && (e = readdir(d)))
			if (!strncmp(e->d_name, "diatom-", 7)) unlinkat(dirfd(d), e->d_name, 0);
		if (d) closedir(d);
	}
	if (cfg->userdata) {
		setenv("USERDATA_PATH", cfg->userdata, 1);
		setenv("HOME", cfg->userdata, 1);
	}
	if (cfg->log) {
		int fd = open(cfg->log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);

		if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
	}
	pthread_attr_init(&at);
	/* What a main thread has; bionic's default of 1 MB is less than some
	 * cores put on theirs. */
	pthread_attr_setstacksize(&at, 8u << 20);
	pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	ok = pthread_create(&t, &at, run_main, NULL) == 0;
	pthread_attr_destroy(&at);
	return ok;
}
