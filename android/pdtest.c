/* SPDX-License-Identifier: MIT */
/* diatom's Android port without the app: a program for /data/local/tmp.
 *   DIATOM_OFFSCREEN=1280x720 ./pdtest <diatom's own arguments>
 * No window (the pbuffer is the screen) and a pad nobody presses, unless
 * something writes ./input.shm. SIGUSR2 is the app going to the background. Exits with main's result when it returns. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "pd_diatom.h"

static void ended(void *user, bool fresh) { (void)user; _exit(fresh ? 6 : 0); }
static void rumble(void *user, uint16_t s) { (void)user; fprintf(stderr, "rumble %u\n", s); }

static void background(int sig) { (void)sig; pd_diatom_background(true); }

int main(int argc, char **argv)
{
	pd_diatom_config c = { .argc = argc, .argv = (const char *const *)argv, .input_shm = "./input.shm",
	                       .tmp = ".", .userdata = ".", .cb = { .rumble = rumble, .ended = ended } };

	signal(SIGUSR2, background);
	if (!pd_diatom_start(&c)) return 1;
	for (;;) pause();
}
